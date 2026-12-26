"""主机发现与极域终端识别（ClassKit 原创实现）。

识别方式：向目标端口发一个空命令体的 DMOC 探测包。学生端
CCommandPacketHandler 解析通过后会先回 TRMC 应答，再触发空事件，
因此收到 TRMC 即可确认是极域终端，且不会产生任何实际动作。
"""

import ipaddress
import socket
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed

import protocol

DEFAULT_PORTS = (4705, 4706, 4988, 7000)
_NO_WINDOW = 0x08000000 if sys.platform == "win32" else 0


def local_network():
    """默认路由网卡的 (IPv4, 前缀长度, 备注)"""
    ps = (
        "$r = Get-NetRoute -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue | "
        "Sort-Object RouteMetric,ifMetric | Select-Object -First 1; "
        "if ($r) { $a = Get-NetIPAddress -AddressFamily IPv4 -InterfaceIndex $r.ifIndex "
        "-ErrorAction SilentlyContinue | Select-Object -First 1; "
        "if ($a) { \"$($a.IPAddress)/$($a.PrefixLength)\" } }"
    )
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True,
                             timeout=15, creationflags=_NO_WINDOW).stdout.decode(errors="ignore").strip()
        if "/" in out:
            ip, plen = out.split("/", 1)
            return ip.strip(), int(plen), None
    except Exception:
        pass
    try:
        return socket.gethostbyname(socket.gethostname()), 24, "未取到掩码，按 /24 处理"
    except Exception:
        return None, None, "无法获取本机 IP"


def local_ips():
    """本机所有 IPv4（含 127.0.0.1），用于标记"本机不执行"。

    纯 socket 实现，不依赖 PowerShell，毫秒级返回。
    """
    ips = {"127.0.0.1"}
    try:
        _, _, addrs = socket.gethostbyname_ex(socket.gethostname())
        ips.update(addrs)
    except Exception:
        pass
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("8.8.8.8", 80))       # 不实际发包，只让内核选出口地址
            ips.add(s.getsockname()[0])
        finally:
            s.close()
    except Exception:
        pass
    return ips


def parse_spec(spec, limit=1024):
    """网段写法 -> 主机列表"""
    spec = (spec or "").strip()
    if not spec:
        return [], "网段为空"
    if "/" not in spec:
        if spec.count(".") == 2:
            spec += ".0/24"
        elif spec.count(".") == 3:
            spec += "/24"
        else:
            return [], "网段格式不正确"
    try:
        net = ipaddress.ip_network(spec, strict=False)
    except Exception:
        return [], "网段格式不正确"
    hosts = [str(h) for h in net.hosts()]
    if len(hosts) > limit:
        net24 = ipaddress.ip_network("%s/24" % spec.split("/")[0], strict=False)
        return [str(h) for h in net24.hosts()], "网段过大，已收窄为本机 /24"
    return hosts, None


def ping(ip, timeout_ms=300):
    """返回 (是否存活, 延迟ms)"""
    try:
        out = subprocess.run(["ping", "-n", "1", "-w", str(timeout_ms), ip],
                             capture_output=True, timeout=3, creationflags=_NO_WINDOW
                             ).stdout.decode(errors="ignore")
    except Exception:
        return False, None
    if "TTL=" not in out.upper():
        return False, None
    rtt = None
    for token in out.replace("=", "=").split():
        if token.startswith("时间=") or token.startswith("time="):
            try:
                rtt = int(token.split("=")[1].replace("ms", "").replace("毫秒", ""))
            except Exception:
                pass
    return True, rtt


def resolve_name(ip):
    """DNS 反查，失败走 NetBIOS"""
    try:
        return socket.gethostbyaddr(ip)[0]
    except Exception:
        pass
    try:
        out = subprocess.run(["nbtstat", "-A", ip], capture_output=True, timeout=8,
                             creationflags=_NO_WINDOW).stdout.decode(errors="ignore")
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] == "<00>" and parts[2].upper() == "UNIQUE":
                return parts[0]
    except Exception:
        pass
    return ""


def probe(ip, port, timeout=0.35):
    """探测某个端口是否为极域终端，返回 dict 或 None"""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(timeout)
    try:
        sock.sendto(protocol.build_probe(ip), (ip, port))
        while True:
            data, _ = sock.recvfrom(2048)
            info = protocol.parse_reply(data)
            if info:
                info["port"] = port
                return info
    except Exception:
        return None
    finally:
        sock.close()


def find_terminal(ip, ports, timeout=0.35):
    """依次探测候选端口，返回 port / client_id"""
    for port in ports:
        info = probe(ip, port, timeout)
        if info:
            return port, info["client_id"]
    return None, None


def scan(hosts, ports, on_host=None, on_status=None, stop=None, workers=128):
    """先并发 ping，再对存活主机并发识别。结果通过 on_host 实时回调。

    on_host(ip, name, port, client_id, rtt)
    """
    def halted():
        return bool(stop and stop())

    total = len(hosts)
    if on_status:
        on_status("正在探测 %d 个地址..." % total)

    alive = []
    done = 0
    with ThreadPoolExecutor(max_workers=workers) as pool:
        jobs = {pool.submit(ping, h): h for h in hosts}
        for job in as_completed(jobs):
            if halted():
                pool.shutdown(wait=False, cancel_futures=True)
                return
            ip = jobs[job]
            done += 1
            ok, rtt = False, None
            try:
                ok, rtt = job.result()
            except Exception:
                pass
            if ok:
                alive.append((ip, rtt))
            if on_status and done % 16 == 0:
                on_status("已探测 %d/%d，存活 %d" % (done, total, len(alive)))

    if halted():
        return
    if on_status:
        on_status("存活 %d 台，正在识别极域终端..." % len(alive))

    def work(ip, rtt):
        name = resolve_name(ip)
        port, cid = find_terminal(ip, ports)
        return ip, name, port, cid, rtt

    with ThreadPoolExecutor(max_workers=min(64, max(8, len(alive)))) as pool:
        jobs = [pool.submit(work, ip, rtt) for ip, rtt in alive]
        for job in as_completed(jobs):
            if halted():
                pool.shutdown(wait=False, cancel_futures=True)
                return
            try:
                result = job.result()
            except Exception:
                continue
            if on_host:
                on_host(*result)

    if on_status:
        on_status("扫描完成：存活 %d 台" % len(alive))


def send(packet, ip, port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.sendto(packet, (ip, port))
        return True
    except Exception:
        return False
    finally:
        sock.close()
