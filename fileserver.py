"""内置 HTTP 文件服务：把本地文件临时共享给目标终端下载。

支持单文件与多文件共享（部署受控端时需要同时提供
Agent / Hook DLL / Loader 三个文件）。
"""

import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote, unquote


class _Handler(BaseHTTPRequestHandler):
    file_map = {}          # 文件名 -> 绝对路径

    def do_GET(self):
        name = unquote(self.path.split("?")[0].lstrip("/"))
        path = self.file_map.get(name)
        if not path or not os.path.isfile(path):
            self.send_error(404)
            return
        try:
            size = os.path.getsize(path)
            f = open(path, "rb")
        except OSError:
            self.send_error(500)
            return
        with f:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(size))
            # HTTP 头只能是 latin-1，中文文件名必须走 RFC 5987 的百分号编码，
            # 否则 send_header 会抛 UnicodeEncodeError，浏览器看到"未发送任何数据"。
            self.send_header("Content-Disposition",
                             "attachment; filename*=UTF-8''%s" % quote(name))
            self.end_headers()
            try:
                while True:
                    chunk = f.read(64 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass

    def log_message(self, *args):
        pass


class FileServer:
    """可共享一个或多个文件；start() 返回 (host_ip, port) 用于拼接 URL"""

    def __init__(self, file_path=None, port=0):
        self.files = {}
        if file_path:
            self.add(file_path)
        self.port = port
        self.httpd = None
        self._thread = None

    # 兼容旧用法
    @property
    def file_path(self):
        return next(iter(self.files.values()), "")

    @property
    def file_name(self):
        return next(iter(self.files.keys()), "")

    def add(self, path):
        path = os.path.abspath(path)
        if not os.path.exists(path):
            raise FileNotFoundError(path)
        self.files[os.path.basename(path)] = path
        return self.files[os.path.basename(path)]

    def url(self, host_ip, name):
        return "http://%s:%d/%s" % (host_ip, self.port, quote(name))

    def start(self, host_ip):
        handler = type("Handler", (_Handler,), {"file_map": dict(self.files)})
        self.httpd = ThreadingHTTPServer(("0.0.0.0", self.port), handler)
        self.port = self.httpd.server_address[1]
        self._thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self._thread.start()
        first = next(iter(self.files.keys()), "")
        return self.url(host_ip, first) if first else "http://%s:%d/" % (host_ip, self.port)

    def stop(self):
        if self.httpd:
            self.httpd.shutdown()
            self.httpd.server_close()
            self.httpd = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.stop()