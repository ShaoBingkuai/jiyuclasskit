"""常用课堂动作 -> 目标机命令。

所有动作最终都通过极域的解码命令通道（命令码 15，等价于 cmd /c）下发，
这样只需维护一条可靠链路，新增功能不用改动协议层。
"""

from urllib.parse import quote

POWER = {
    "关机": ("shutdown /s /t 0 /f", True),
    "重启": ("shutdown /r /t 0 /f", True),
    "注销": ("shutdown /l", True),
    "锁屏": ("rundll32.exe user32.dll,LockWorkStation", False),
}


def open_url(url):
    """用默认浏览器打开网页"""
    if not url.startswith(("http://", "https://")):
        url = "http://" + url
    return 'start "" "%s"' % url


def open_app(path):
    return 'start "" "%s"' % path


def download(url, filename):
    """下载到目标机桌面（PowerShell，避免 cmd 的引号问题）"""
    return (
        'powershell -NoProfile -ExecutionPolicy Bypass -Command '
        '"$d=Join-Path $env:USERPROFILE \'Desktop\'; '
        'Invoke-WebRequest -Uri \'%s\' -OutFile (Join-Path $d \'%s\') -UseBasicParsing"'
        % (url, filename.replace("'", "''"))
    )


def kill_jiyu(extra=""):
    cmd = "taskkill /f /im StudentMain.exe /t"
    if extra:
        cmd += " & " + extra
    return cmd


def build_url(host_ip, port, filename):
    return "http://%s:%d/%s" % (host_ip, port, quote(filename))
