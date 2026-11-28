"""主机发现（ClassKit 开源版）。

扫描方式：并发 ping 判断存活，再反查主机名（DNS / NetBIOS）。
不包含任何极域协议探测，只做局域网主机发现。
"""

import ipaddress
import socket
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed

# 极域学生端默认监听端口（可在界面右侧修改）
DEFAULT_PORT = 4705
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
    """本机所有 IPv4（含 127.0.0.1），用于标记"本机不执行"。"""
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


def scan(hosts, on_host=None, on_status=None, stop=None, workers=128):
    """先并发 ping，再对存活主机并发解析主机名。结果通过 on_host 实时回调。

    on_host(ip, name, rtt)；name 可能为空字符串。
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
        on_status("存活 %d 台，正在解析主机名..." % len(alive))

    def work(ip, rtt):
        return ip, resolve_name(ip), rtt

    workers2 = min(64, max(8, len(alive)))
    with ThreadPoolExecutor(max_workers=workers2) as pool:
        jobs = [pool.submit(work, ip, rtt) for ip, rtt in alive]
        for job in as_completed(jobs):
            if halted():
                pool.shutdown(wait=False, cancel_futures=True)
                return
            try:
                ip, name, rtt = job.result()
            except Exception:
                continue
            if on_host:
                on_host(ip, name, rtt)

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
