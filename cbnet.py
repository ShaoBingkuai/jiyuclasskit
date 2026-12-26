"""cbnet.py —— ClassKit 受控端 TCP 服务（ClassBuddy Agent 连接中枢）。

协议：TCP JSON 行（UTF-8），端口 47500。详见
f:/make/Windows/ClassBuddy/shared/cbproto.h 与总体实施计划 §七。

本模块只负责网络与注册表维护，事件经队列交给 UI 线程处理：
    events.put((kind, payload))
    kind: log / hello / offline / hook_state / bye / exec_result / exec_chunk / notify / gb_state

课堂交流已移除，消息下发后续由独立网站实现。
"""

import json
import queue
import socket
import threading
import time

DEFAULT_PORT = 47500
DEFAULT_TOKEN = "classkit"
HB_TIMEOUT = 15.0      # 超过 15 秒无心跳判离线
REAP_INTERVAL = 5.0    # 离线清理周期


class Agent:
    """受控机档案"""

    def __init__(self, agent_id, ip, hostname, user, caps, hook_ok, conn):
        self.agent_id = agent_id
        self.ip = ip
        self.hostname = hostname
        self.user = user
        self.caps = caps
        self.hook_ok = hook_ok
        self.conn = conn
        self.last_hb = time.time()

    def snapshot(self):
        return {k: getattr(self, k) for k in
                ("agent_id", "ip", "hostname", "user", "caps", "hook_ok")}


class _Conn:
    """一条 TCP 连接（含发送锁）"""

    __slots__ = ("sock", "lock")

    def __init__(self, sock):
        self.sock = sock
        self.lock = threading.Lock()

    def send(self, obj):
        try:
            data = (json.dumps(obj, ensure_ascii=False) + "\n").encode("utf-8")
        except Exception:
            return False
        with self.lock:
            try:
                self.sock.sendall(data)
                return True
            except OSError:
                return False

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


class CBServer:
    def __init__(self, port=DEFAULT_PORT, token=DEFAULT_TOKEN):
        self.port = port
        self.token = token
        self.events = queue.Queue()
        self._agents = {}          # agent_id -> Agent
        self._by_ip = {}           # ip -> agent_id
        self._lock = threading.RLock()
        self._stop = threading.Event()
        self._sock = None
        self.bound_port = None

    # ---------------- 生命周期 ----------------
    def start(self):
        """绑定并启动。失败时经事件上报并返回 False（不影响极域 UDP 功能）。"""
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("0.0.0.0", self.port))
            s.listen(64)
        except OSError as e:
            s.close()
            self.events.put(("log", ("受控端服务启动失败（端口 %d）：%s" % (self.port, e), "error")))
            return False
        s.settimeout(1.0)
        self._sock = s
        self.bound_port = self.port
        self._spawn(self._accept_loop)
        self._spawn(self._reaper)
        self.events.put(("log", ("受控端服务已监听 0.0.0.0:%d" % self.port, "success")))
        return True

    def stop(self):
        self._stop.set()
        if self._sock:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        with self._lock:
            for a in list(self._agents.values()):
                a.conn.close()

    def _spawn(self, fn):
        t = threading.Thread(target=fn, daemon=True)
        t.start()

    # ---------------- 连接处理 ----------------
    def _accept_loop(self):
        while not self._stop.is_set():
            try:
                sock, addr = self._sock.accept()
            except OSError:
                continue
            sock.settimeout(0.8)
            self._spawn(lambda: self._serve(sock, addr[0]))

    def _serve(self, sock, ip):
        conn = _Conn(sock)
        agent = None
        buf = b""
        bye = False
        try:
            while not self._stop.is_set():
                try:
                    data = sock.recv(65536)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not data:
                    break
                buf += data
                if len(buf) > 4 * 1024 * 1024:
                    buf = b""
                    continue
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.strip()
                    if not line:
                        continue
                    try:
                        msg = json.loads(line.decode("utf-8", "ignore"))
                    except ValueError:
                        continue
                    t = msg.get("type")
                    if t == "hello" and agent is None:
                        if msg.get("token") != self.token:
                            self.events.put(("log", ("%s 注册失败：口令不匹配" % ip, "error")))
                            conn.send({"type": "error", "code": 1,
                                       "msg": "class_token 校验失败"})
                            return
                        agent = self._register(msg, ip, conn)
                        if agent is None:
                            self.events.put(("log", ("%s 注册失败：agent_id 为空" % ip, "error")))
                            return
                    elif t == "hb" and agent:
                        agent.last_hb = time.time()
                        conn.send({"type": "pong"})
                    elif t == "exec_result" and agent:
                        self.events.put(("exec_result", {
                            "agent_id": agent.agent_id, "ip": ip,
                            "hostname": agent.hostname,
                            "seq": msg.get("seq"), "exit": msg.get("exit"),
                            "streamed": bool(msg.get("streamed")),
                            "out": str(msg.get("out", ""))[:65536],
                            "err": str(msg.get("err", ""))[:65536]}))
                    elif t == "exec_chunk" and agent:
                        self.events.put(("exec_chunk", {
                            "agent_id": agent.agent_id, "ip": ip,
                            "hostname": agent.hostname,
                            "seq": msg.get("seq"),
                            "stream": str(msg.get("stream", "out")),
                            "cp": msg.get("cp"),
                            "data": str(msg.get("data", ""))}))
                    elif t == "notify" and agent:
                        self.events.put(("notify", {
                            "agent_id": agent.agent_id,
                            "hostname": agent.hostname,
                            "text": str(msg.get("text", ""))[:1000]}))
                    elif t == "gb_state" and agent:
                        self.events.put(("gb_state", {
                            "agent_id": agent.agent_id, "ip": ip,
                            "hostname": agent.hostname,
                            "fullscreen": msg.get("fullscreen"),
                            "lock": msg.get("lock"),
                            "found": msg.get("found"),
                            "hook_ready": msg.get("hook_ready")}))
                    elif t == "hook_state" and agent:
                        injected = bool(msg.get("injected"))
                        agent.hook_ok = injected
                        self.events.put(("hook_state", {
                            "agent_id": agent.agent_id, "ip": ip,
                            "hostname": agent.hostname,
                            "injected": injected,
                            "enabled": msg.get("enabled"),
                            "hook_ready": msg.get("hook_ready"),
                            "pid": msg.get("pid")}))
                    elif t == "agent_bye" and agent:
                        reason = str(msg.get("reason", ""))
                        self.events.put(("bye", {
                            "agent_id": agent.agent_id, "ip": ip,
                            "hostname": agent.hostname, "reason": reason}))
                        bye = True
                        break
                    else:
                        self.events.put(("log", (
                            "%s 未知消息：%s" % (ip, str(t)[:40]), "debug")))
                if bye:
                    break
        finally:
            if agent is not None:
                self._drop(agent, ip)

    def _register(self, msg, ip, conn):
        agent_id = str(msg.get("agent_id") or "").strip()
        if not agent_id:
            return None
        with self._lock:
            old = self._agents.get(agent_id)
            if old is not None:          # 同 id 重连：顶掉旧连接
                old.conn.close()
            a = Agent(agent_id, ip,
                      str(msg.get("hostname", "")), str(msg.get("user", "")),
                      str(msg.get("caps", "")), bool(msg.get("hook_ok")), conn)
            self._agents[agent_id] = a
            self._by_ip.pop(ip, None)
            self._by_ip[ip] = agent_id
        conn.send({"type": "hello_ack", "v": 1,
                   "policy": self.default_policy()})
        self.events.put(("log", (
            "受控端注册：%s（%s@%s，agent_id=%s）"
            % (ip, a.user or "?", a.hostname or "?", agent_id), "success")))
        self.events.put(("hello", a.snapshot()))
        return a

    def _drop(self, agent, ip):
        with self._lock:
            cur = self._agents.get(agent.agent_id)
            if cur and cur.conn is agent.conn:
                del self._agents[agent.agent_id]
                if self._by_ip.get(ip) == agent.agent_id:
                    del self._by_ip[ip]
                self.events.put(("offline", agent.snapshot()))
        self.events.put(("log", ("受控端断开：%s（%s）" % (ip, agent.hostname or "?"), "warn")))

    def _reaper(self):
        while not self._stop.is_set():
            time.sleep(REAP_INTERVAL)
            now = time.time()
            with self._lock:
                dead = [a for a in self._agents.values()
                        if now - a.last_hb > HB_TIMEOUT]
            for a in dead:
                a.conn.close()          # 触发 _serve 中的断线清理

    # ---------------- 策略 ----------------
    @staticmethod
    def default_policy():
        # 反监视 / 设备屏蔽先默认关闭：这两项会改动极域自身的取屏与驱动访问，
        # 实测会让极域无法运行；确认稳定后再由老师在受控端页手动开启。
        return {
            "gb_lock": 0,
            "gb_auto_window": 1,
            "block_power": 1,
            "ask_exec": 1,
            "block_exec": 2,
            "block_input": 1,
            "block_devices": 0,
            "fake_desktop": 0,
            "block_blackout": 1,
            "block_close": 1,
        }

    # ---------------- 对外 API ----------------
    def agents(self):
        with self._lock:
            return [a.snapshot() for a in self._agents.values()]

    def online_count(self):
        with self._lock:
            return len(self._agents)

    def is_online(self, ip):
        with self._lock:
            aid = self._by_ip.get(ip)
            return bool(aid and aid in self._agents)

    def agent_id(self, ip):
        with self._lock:
            return self._by_ip.get(ip)

    def send(self, agent_id, msg):
        with self._lock:
            a = self._agents.get(agent_id)
            if not a:
                return False
            return a.conn.send(msg)

    def send_ip(self, ip, msg):
        aid = self.agent_id(ip)
        if not aid:
            return False
        return self.send(aid, msg)

    def broadcast(self, msg):
        with self._lock:
            conns = [a.conn for a in self._agents.values()]
        n = 0
        for c in conns:
            if c.send(msg):
                n += 1
        return n

    def agent_ids(self):
        with self._lock:
            return list(self._agents.keys())
