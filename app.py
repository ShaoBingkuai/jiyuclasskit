"""ClassKit —— 课堂终端工具箱（改版 by 烧饼块）。

界面分三块：左上主机表格（支持 Ctrl/Shift 多选）、右侧分页操作、底部日志。
所有动作复用极域的命令通道下发，协议细节见 protocol.py。
"""

import base64
import codecs
import datetime
import json
import os
import queue
import re
import subprocess
import sys
import threading
import tkinter as tk
import webbrowser
from tkinter import filedialog, messagebox, ttk

import customtkinter as ctk

import discovery
import fileserver
import protocol
import tasks
import cbnet

TITLE = "ClassKit 课堂终端工具箱"
VERSION = "2.0"
AUTHOR = "烧饼块"
GITHUB = "https://github.com/ShaoBingkuai/jiyuclasskit"


def _base_dir():
    """打包成 exe 后用 exe 所在目录，源码运行用脚本目录"""
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


BASE_DIR = _base_dir()

DEFAULT_PORT = discovery.DEFAULT_PORTS[0]
DEFAULT_PORTS_TEXT = ",".join(str(p) for p in discovery.DEFAULT_PORTS)
DEFAULT_RETRY = 1
DEFAULT_GAP = 0.0
SETTINGS_FILE = os.path.join(BASE_DIR, "ClassKit.json")

# 部署包文件名（与 ClassBuddy\build.ps1 产物一致，定义在 tasks 里）
DEPLOY_FILES = tasks.DEPLOY_FILES


def _asset(name):
    """资源路径：源码运行取脚本目录，打包后取 PyInstaller 解压目录"""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    path = os.path.join(base, name)
    return path if os.path.exists(path) else ""


def _apply_icon(window):
    """设置窗口图标：Tk 先设置；窗口显示后按当前 DPI 用 WM_SETICON 设为对应尺寸的清晰图标"""
    path = _asset("icon.ico")
    if not path:
        return
    try:
        window.iconbitmap(path)
    except Exception:
        pass

    def _apply_hidpi():
        try:
            import ctypes
            from ctypes import wintypes
            user32 = ctypes.windll.user32
            frame = window.wm_frame()
            if not frame:
                return
            hwnd = int(frame, 16)
            dpi = 96
            try:
                user32.GetDpiForWindow.argtypes = [wintypes.HWND]
                user32.GetDpiForWindow.restype = wintypes.UINT
                dpi = int(user32.GetDpiForWindow(hwnd)) or 96
            except Exception:
                try:
                    hdc = user32.GetDC(0)
                    dpi = int(ctypes.windll.gdi32.GetDeviceCaps(hdc, 88)) or 96
                    user32.ReleaseDC(0, hdc)
                except Exception:
                    dpi = 96
            user32.LoadImageW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR,
                                          wintypes.UINT, ctypes.c_int, ctypes.c_int,
                                          wintypes.UINT]
            user32.LoadImageW.restype = ctypes.c_void_p
            user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT,
                                            ctypes.c_size_t, ctypes.c_void_p]
            user32.SendMessageW.restype = ctypes.c_void_p

            def _load(px):
                return user32.LoadImageW(None, path, 1, int(px), int(px), 0x10)

            small_px = max(16, int(round(16 * dpi / 96.0)))
            big_px = max(32, int(round(48 * dpi / 96.0)))
            small = _load(small_px)
            big = _load(big_px)
            icons = []
            if small:
                user32.SendMessageW(hwnd, 0x0080, 0, small)   # WM_SETICON / ICON_SMALL
                icons.append(small)
            if big:
                user32.SendMessageW(hwnd, 0x0080, 1, big)     # ICON_BIG
                icons.append(big)
            window._cb_hicons = icons
        except Exception:
            pass

    try:
        window.after(80, _apply_hidpi)
    except Exception:
        pass


def _is_admin():
    try:
        import ctypes
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _is_admin_member():
    """当前登录账号是否在 Administrators 组（未提权的过滤令牌也算）"""
    try:
        out = subprocess.run(["whoami", "/groups"], capture_output=True, timeout=5,
                             creationflags=0x08000000).stdout
        txt = out.decode(errors="ignore") if isinstance(out, bytes) else str(out)
        return "S-1-5-32-544" in txt
    except Exception:
        return False


def _ensure_admin():
    """有管理员权限可用时以管理员身份重启自己；UAC 取消/非管理员则继续普通权限运行"""
    if "--no-elevate" in sys.argv or os.environ.get("CLASSKIT_NO_ELEVATE"):
        return
    if _is_admin() or not _is_admin_member():
        return
    try:
        import ctypes
        def _q(a):
            return '"%s"' % a if (" " in a or not a) else a
        if getattr(sys, "frozen", False):
            exe = sys.executable
            params = " ".join(_q(a) for a in sys.argv[1:])
        else:
            exe = sys.executable
            params = '"%s"' % os.path.abspath(sys.argv[0])
            if len(sys.argv) > 1:
                params += " " + " ".join(_q(a) for a in sys.argv[1:])
        params = (params + " --no-elevate").strip()
        r = ctypes.windll.shell32.ShellExecuteW(None, "runas", exe, params, BASE_DIR, 1)
        if r > 32:
            sys.exit(0)
    except Exception:
        pass


class AboutDialog(ctk.CTkToplevel):
    """关于窗口：作者与项目地址"""

    def __init__(self, master):
        super().__init__(master)
        self.title("关于 ClassKit")
        self.geometry("440x340")
        self.resizable(False, False)
        self.transient(master)
        self.grab_set()
        _apply_icon(self)

        ctk.CTkLabel(self, text=TITLE,
                     font=ctk.CTkFont(size=18, weight="bold")).pack(pady=(26, 2))
        ctk.CTkLabel(self, text="版本 %s" % VERSION,
                     text_color="gray60").pack()
        ctk.CTkLabel(self, text="作者：%s" % AUTHOR,
                     font=ctk.CTkFont(size=14)).pack(pady=(18, 4))

        link = ctk.CTkLabel(self, text="GitHub：%s" % GITHUB,
                            text_color="#4FC3F7", cursor="hand2",
                            font=ctk.CTkFont(size=12, underline=True))
        link.pack()
        link.bind("<Button-1>", lambda e: webbrowser.open(GITHUB))

        ctk.CTkLabel(self,
                     text="本软件完全免费，如遇收费请勿购买。\n"
                          "基于极域 DMOC 协议实现的局域网课堂工具，\n"
                          "仅限在自己管理的教学环境中使用。",
                     text_color="gray60", font=ctk.CTkFont(size=11),
                     justify="center").pack(pady=18)

        ctk.CTkButton(self, text="关闭", width=90,
                      command=self.destroy).pack(pady=(0, 16))


def _payload_ready(path):
    return all(os.path.exists(os.path.join(path, n)) for n in DEPLOY_FILES)


def payload_dir():
    """定位部署包目录。

    优先级：
      1. exe 同目录的 payload\\ClassBuddy（外置，便于不重新打包就换版本）
      2. PyInstaller 打进 exe 的内置副本（--onefile 运行时解压到 sys._MEIPASS）
      3. 源码运行时的 payload 目录
    """
    external = os.path.join(BASE_DIR, "payload", "ClassBuddy")
    if _payload_ready(external):
        return external

    if getattr(sys, "frozen", False):
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            builtin = os.path.join(meipass, "payload", "ClassBuddy")
            if _payload_ready(builtin):
                return builtin

    return external


def ip_key(ip):
    """IP 排序键：按数值比较（192.168.1.9 < 192.168.1.100），非法值排最后"""
    try:
        parts = tuple(int(p) for p in (ip or "").split("."))
        return parts + (0,) * (4 - len(parts)) if len(parts) <= 4 else (999, 999, 999, 999)
    except ValueError:
        return (999, 999, 999, 999)


def local_ip_for(targets):
    """挑一个和目标机同网段的本机 IP。

    这台机器可能装了 VPN/虚拟网卡（默认路由网卡不一定是教室网卡），
    按"默认路由"取 IP 会把下载地址指到学生机访问不到的地址上。
    """
    mine = [ip for ip in discovery.local_ips() if ip != "127.0.0.1"]
    for t in targets:
        prefix = (t or "").rsplit(".", 1)[0]
        if not prefix:
            continue
        for lip in mine:
            if lip.rsplit(".", 1)[0] == prefix:
                return lip
    return None


PAYLOAD_DIR = payload_dir()


class App(ctk.CTk):
    def __init__(self):
        super().__init__()
        self.title("%s   by %s" % (TITLE, AUTHOR))
        self.geometry("1200x820")
        self.minsize(1000, 700)
        ctk.set_appearance_mode("dark")
        ctk.set_default_color_theme("dark-blue")
        _apply_icon(self)

        self._q = queue.Queue()
        self._stop = False
        self._scanning = False
        self._server = None
        self._server_file = None
        self._deploy_server = None

        # 设置（默认值即可正常使用；仅调整后才生成 ClassKit.json）
        self._auto_subnet = ""
        self._settings = self._load_settings()
        self._pending_exec = {}
        self._term_ip = ""
        self._term_host = ""
        self._term_busy = False
        self._term_seq = 0
        self._term_decoders = {}
        self._ctrl_cmd_mode = ""

        # 受控端（ClassBuddy Agent）服务与界面状态
        self._runseq = 0
        self._local_ips = discovery.local_ips()   # 本机不执行任何控制类操作
        self._tree_font_size = 10                 # 表格基准字号（最小值）
        self.cb = cbnet.CBServer()
        self._cb_ok = self.cb.start()
        threading.Thread(target=self._pump_cb, daemon=True).start()

        self._build()
        self.after(80, self._drain)
        threading.Thread(target=self._autofill, daemon=True).start()

    # ---------------------------------------------------------------- 构建
    def _build(self):
        self.grid_columnconfigure(0, weight=3)
        self.grid_columnconfigure(1, weight=2)
        self.grid_rowconfigure(1, weight=1)
        self.grid_rowconfigure(2, weight=0)

        self._build_header()
        self._build_hosts()
        self._build_actions()
        self._build_log()

    def _build_header(self):
        head = ctk.CTkFrame(self, corner_radius=0)
        head.grid(row=0, column=0, columnspan=2, sticky="ew")
        head.grid_columnconfigure(1, weight=1)

        ctk.CTkLabel(head, text=TITLE, font=ctk.CTkFont(size=18, weight="bold")
                     ).grid(row=0, column=0, sticky="w", padx=14, pady=(10, 0))
        ctk.CTkLabel(head, text="极域终端管理 · 局域网工具", text_color="gray60",
                     font=ctk.CTkFont(size=11)
                     ).grid(row=1, column=0, sticky="w", padx=16, pady=(0, 8))

        # 扫描 / 停止 放在表头
        btns = ctk.CTkFrame(head, fg_color="transparent")
        btns.grid(row=0, column=1, rowspan=2, sticky="w", padx=(16, 0))
        self.btn_scan = ctk.CTkButton(btns, text="扫描", width=72, command=self.start_scan)
        self.btn_scan.grid(row=0, column=0, padx=(0, 4))
        self.btn_stop = ctk.CTkButton(btns, text="停止", width=64, fg_color="#B71C1C",
                                      hover_color="#7F1010", command=self.stop_scan)
        self.btn_stop.grid(row=0, column=1)

        # 本机 IP 与已选台数移到表头右侧
        info = ctk.CTkFrame(head, fg_color="transparent")
        info.grid(row=0, column=2, rowspan=2, sticky="e", padx=(0, 10))
        self.port_label = ctk.CTkLabel(info, text="本机 IP：--", text_color="gray60",
                                       font=ctk.CTkFont(size=11))
        self.port_label.pack(side="left", padx=(0, 12))
        self.target_label = ctk.CTkLabel(info, text="已选 0 台", text_color="#4FC3F7",
                                         font=ctk.CTkFont(size=13, weight="bold"))
        self.target_label.pack(side="left")

        # 右上角：关于（使用正式版关于界面/图标）
        ctk.CTkButton(head, text="关于", width=72, command=self._open_about
                      ).grid(row=0, column=3, rowspan=2, padx=(6, 14))

    def _build_hosts(self):
        box = ctk.CTkFrame(self)
        box.grid(row=1, column=0, sticky="nsew", padx=(8, 4), pady=6)
        box.grid_columnconfigure(0, weight=1)
        box.grid_rowconfigure(1, weight=1)

        self.status = ctk.CTkLabel(box, text="就绪（表格内按住 Ctrl 滚轮可缩放）",
                                   anchor="w", text_color="gray60")
        self.status.grid(row=0, column=0, sticky="ew", padx=12, pady=(8, 2))

        table_wrap = ctk.CTkFrame(box, fg_color="transparent")
        table_wrap.grid(row=1, column=0, sticky="nsew", padx=8, pady=2)
        table_wrap.grid_columnconfigure(0, weight=1)
        table_wrap.grid_rowconfigure(0, weight=1)

        style = ttk.Style()
        style.theme_use("clam")
        style.configure("CK.Treeview", background="#1f2124", fieldbackground="#1f2124",
                        foreground="#d8d8d8", rowheight=26, borderwidth=0)
        style.configure("CK.Treeview.Heading", background="#2b2f33", foreground="#e8e8e8",
                        relief="flat", font=("Microsoft YaHei", 10, "bold"))
        style.map("CK.Treeview", background=[("selected", "#1f538d")],
                  foreground=[("selected", "#ffffff")])

        cols = ("ip", "name", "port", "rtt", "kind", "ctrl")
        self.tree = ttk.Treeview(table_wrap, columns=cols, show="headings",
                                 selectmode="extended", style="CK.Treeview")
        self._tree_col_base = {}
        for key, text, width, anchor in (
                ("ip", "IP 地址", 130, "w"), ("name", "主机名", 130, "w"),
                ("port", "端口", 60, "center"), ("rtt", "延迟", 60, "center"),
                ("kind", "类型", 70, "center"), ("ctrl", "受控", 64, "center")):
            self.tree.heading(key, text=text, command=lambda c=key: self._sort(c))
            self.tree.column(key, width=width, anchor=anchor, stretch=(key in ("name",)))
            self._tree_col_base[key] = width
        self.tree.tag_configure("jiyu", foreground="#7ED48B")
        self.tree.tag_configure("buddy", foreground="#58A6FF")
        self.tree.tag_configure("buddyidle", foreground="#D9B36C")
        self.tree.tag_configure("buddyoff", foreground="#8a8f94")
        self.tree.tag_configure("local", foreground="#E0A03A")   # 本机：只允许发消息
        self.tree.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(table_wrap, orient="vertical", command=self.tree.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.bind("<<TreeviewSelect>>", lambda e: self._on_tree_select())
        self.tree.bind("<Button-3>", self._context_menu)
        # Ctrl + 滚轮缩放表格（字体、行高、列宽一起变），类似终端
        self.tree.bind("<Control-MouseWheel>", self._zoom_tree)
        self._apply_tree_font()

        self.menu = tk.Menu(self, tearoff=0)
        self.menu.add_command(label="复制 IP", command=self._copy_ips)
        self.menu.add_separator()
        self.menu.add_command(label="发送消息…", command=lambda: self.tabview.set("消息"))
        self.menu.add_command(label="执行命令…", command=lambda: self.tabview.set("命令"))

        tools = ctk.CTkFrame(box, fg_color="transparent")
        tools.grid(row=2, column=0, sticky="ew", padx=8, pady=(2, 8))
        for i in range(4):
            tools.grid_columnconfigure(i, weight=1)
        ctk.CTkButton(tools, text="全选", command=self._select_all).grid(row=0, column=0, padx=3, sticky="ew")
        ctk.CTkButton(tools, text="反选", command=self._invert).grid(row=0, column=1, padx=3, sticky="ew")
        ctk.CTkButton(tools, text="仅极域", fg_color="#2E7D32", hover_color="#1B5E20",
                      command=self._select_jiyu).grid(row=0, column=2, padx=3, sticky="ew")
        ctk.CTkButton(tools, text="清空", fg_color="#4a4a4a", hover_color="#3a3a3a",
                      command=self._clear).grid(row=0, column=3, padx=3, sticky="ew")

    def _build_actions(self):
        right = ctk.CTkFrame(self)
        right.grid(row=1, column=1, sticky="nsew", padx=(4, 8), pady=6)
        right.grid_columnconfigure(0, weight=1)
        right.grid_rowconfigure(0, weight=1)

        self.tabview = ctk.CTkTabview(right)
        self.tabview.grid(row=0, column=0, sticky="nsew", padx=8, pady=(8, 8))
        for name in ("消息", "命令", "系统", "高级", "受控端", "受控命令", "设置"):
            self.tabview.add(name)
            self.tabview.tab(name).grid_columnconfigure(0, weight=1)

        self._tab_message()
        self._tab_command()
        self._tab_system()
        self._tab_advanced()
        self._tab_control()
        self._tab_ctrl_terminal()
        self._tab_settings()

    def _tab_message(self):
        tab = self.tabview.tab("消息")
        tab.grid_rowconfigure(0, weight=1)
        self.msg = ctk.CTkTextbox(tab, font=("Microsoft YaHei", 12))
        self.msg.grid(row=0, column=0, sticky="nsew", padx=6, pady=(6, 4))
        self.msg.insert("1.0", "请输入要显示的课堂消息")
        ctk.CTkButton(tab, text="发送消息", fg_color="#1565C0", hover_color="#0D47A1",
                      height=34, command=self.do_message
                      ).grid(row=1, column=0, sticky="ew", padx=6, pady=(0, 2))
        ctk.CTkLabel(tab, text="单条最多 %d 字符（单包 UDP 上限，超出会被极域截断）"
                              % protocol.MESSAGE_TEXT_MAX,
                     text_color="gray60", font=ctk.CTkFont(size=11), anchor="w"
                     ).grid(row=2, column=0, sticky="w", padx=8, pady=(0, 6))

    def _tab_command(self):
        tab = self.tabview.tab("命令")
        tab.grid_rowconfigure(0, weight=1)
        self.cmd = ctk.CTkTextbox(tab, font=("Consolas", 12))
        self.cmd.grid(row=0, column=0, sticky="nsew", padx=6, pady=(6, 4))
        self.cmd.insert("1.0", "whoami")

        quick = ctk.CTkFrame(tab, fg_color="transparent")
        quick.grid(row=1, column=0, sticky="ew", padx=6)
        for i in range(3):
            quick.grid_columnconfigure(i, weight=1)
        for idx, (label, value) in enumerate((
                ("用户名", "whoami"), ("网络", "ipconfig /all"), ("进程", "tasklist"))):
            ctk.CTkButton(quick, text=label, height=26, fg_color="#3a3f45", hover_color="#4a5057",
                          command=lambda v=value: self._fill_cmd(v)
                          ).grid(row=0, column=idx, padx=3, pady=2, sticky="ew")

        ctk.CTkButton(tab, text="在目标机执行", fg_color="#2E7D32", hover_color="#1B5E20",
                      height=34, command=self.do_command
                      ).grid(row=2, column=0, sticky="ew", padx=6, pady=(4, 2))
        ctk.CTkLabel(tab, text="整条命令最多 %d 字符（含自动添加的放行标记）"
                              % protocol.EXEC_CMD_MAX,
                     text_color="gray60", font=ctk.CTkFont(size=11), anchor="w"
                     ).grid(row=3, column=0, sticky="w", padx=8, pady=(0, 6))

    def _tab_system(self):
        tab = self.tabview.tab("系统")
        grid = ctk.CTkFrame(tab, fg_color="transparent")
        grid.pack(fill="both", expand=True, padx=6, pady=(6, 0))
        for i in range(2):
            grid.grid_columnconfigure(i, weight=1)
        items = (("关机", "#C62828"), ("重启", "#EF6C00"), ("注销", "#5E35B1"), ("锁屏", "#3949AB"))
        for idx, (name, color) in enumerate(items):
            ctk.CTkButton(grid, text=name, fg_color=color, height=46,
                          command=lambda n=name: self.do_power(n)
                          ).grid(row=idx // 2, column=idx % 2, padx=4, pady=4, sticky="ew")

        delay = ctk.CTkFrame(tab, fg_color="transparent")
        delay.pack(fill="x", padx=10, pady=(6, 0))
        ctk.CTkLabel(delay, text="关机/重启延时").pack(side="left")
        self.power_delay = ctk.CTkEntry(delay, width=70)
        self.power_delay.insert(0, "0")
        self.power_delay.pack(side="left", padx=6)
        ctk.CTkLabel(delay, text="秒").pack(side="left")
        ctk.CTkLabel(tab, text="关机 / 重启 / 注销 会先弹二次确认",
                     text_color="gray60", font=ctk.CTkFont(size=11)
                     ).pack(anchor="w", padx=10, pady=(6, 8))

    def _tab_advanced(self):
        host = self.tabview.tab("高级")
        tab = ctk.CTkScrollableFrame(host, fg_color="transparent")
        tab.pack(fill="both", expand=True)

        # ---- 网页 / 程序 ----
        ctk.CTkLabel(tab, text="在目标机默认浏览器中打开网址", text_color="gray60"
                     ).pack(anchor="w", padx=8, pady=(4, 2))
        self.url = ctk.CTkEntry(tab, placeholder_text="https://example.com")
        self.url.pack(fill="x", padx=8, pady=4)
        self.kiosk = ctk.CTkCheckBox(tab, text="全屏显示（Edge kiosk）")
        self.kiosk.pack(anchor="w", padx=10, pady=(0, 4))
        ctk.CTkButton(tab, text="打开网页", fg_color="#00838F", hover_color="#006064", height=34,
                      command=self.do_open_url).pack(fill="x", padx=8, pady=4)
        ctk.CTkLabel(tab, text="也可以填写本机路径来打开程序", text_color="gray60",
                     font=ctk.CTkFont(size=11)).pack(anchor="w", padx=8, pady=(4, 2))
        self.app_path = ctk.CTkEntry(tab, placeholder_text="C:\\Windows\\notepad.exe")
        self.app_path.pack(fill="x", padx=8, pady=4)
        ctk.CTkButton(tab, text="打开程序", fg_color="#546E7A", hover_color="#37474F", height=30,
                      command=self.do_open_app).pack(fill="x", padx=8, pady=(0, 4))

        ctk.CTkFrame(tab, height=2, fg_color="#3a3f45").pack(fill="x", padx=10, pady=8)

        # ---- 文件 ----
        self.file_label = ctk.CTkLabel(tab, text="未选择文件", anchor="w", text_color="gray60")
        self.file_label.pack(fill="x", padx=8, pady=(0, 2))
        rowf = ctk.CTkFrame(tab, fg_color="transparent")
        rowf.pack(fill="x", padx=8)
        for i in range(2):
            rowf.grid_columnconfigure(i, weight=1)
        ctk.CTkButton(rowf, text="选择文件", command=self.pick_file
                      ).grid(row=0, column=0, padx=(0, 4), sticky="ew")
        ctk.CTkButton(rowf, text="停止共享", fg_color="#4a4a4a", hover_color="#3a3a3a",
                      command=self.stop_share).grid(row=0, column=1, padx=(4, 0), sticky="ew")
        self.share_label = ctk.CTkLabel(tab, text="", anchor="w", text_color="#4FC3F7",
                                        font=ctk.CTkFont(size=11))
        self.share_label.pack(fill="x", padx=8, pady=4)

        self.send_desktop = ctk.BooleanVar(value=True)
        ctk.CTkCheckBox(tab, text="发送到桌面", variable=self.send_desktop,
                        command=self._toggle_dest,
                        font=ctk.CTkFont(size=11)).pack(anchor="w", padx=10, pady=(4, 2))
        rowd = ctk.CTkFrame(tab, fg_color="transparent")
        rowd.pack(fill="x", padx=8, pady=(0, 4))
        ctk.CTkLabel(rowd, text="目标目录", font=ctk.CTkFont(size=11)).pack(side="left")
        self.dest_dir = ctk.CTkEntry(rowd, placeholder_text="D:\\  或  C:\\课堂资料")
        self.dest_dir.pack(side="left", fill="x", expand=True, padx=(6, 0))
        self.dest_dir.configure(state="disabled")

        ctk.CTkButton(tab, text="发送文件", fg_color="#2E7D32", hover_color="#1B5E20",
                      height=36, command=self.do_send_file).pack(fill="x", padx=8, pady=6)
        ctk.CTkLabel(tab, text="通过本机临时 HTTP 服务下发，目标机用 PowerShell 下载，\n"
                              "发送期间请保持窗口开启。目录不存在会自动创建。",
                     text_color="gray60",
                     font=ctk.CTkFont(size=11), justify="left").pack(anchor="w", padx=10)

        ctk.CTkFrame(tab, height=2, fg_color="#3a3f45").pack(fill="x", padx=10, pady=8)

        # ---- 脱离极域控制 ----
        ctk.CTkLabel(tab, text="脱离极域控制（发给目标机执行）", text_color="gray60"
                     ).pack(anchor="w", padx=8, pady=(0, 2))
        self.kill_cmd = ctk.CTkEntry(tab)
        self.kill_cmd.insert(0, "taskkill /f /im StudentMain.exe /t")
        self.kill_cmd.pack(fill="x", padx=8, pady=4)
        ctk.CTkButton(tab, text="发送杀极域命令", fg_color="#6A1B9A", hover_color="#4A148C",
                      height=34, command=self.do_kill).pack(fill="x", padx=8, pady=4)
        ctk.CTkLabel(tab, text="命令执行成功后会断开该终端，之后无法再控制它。",
                     text_color="gray60", font=ctk.CTkFont(size=11)
                     ).pack(anchor="w", padx=10, pady=(2, 10))

    def _build_log(self):
        box = ctk.CTkFrame(self)
        box.grid(row=2, column=0, columnspan=2, sticky="ew", padx=8, pady=(0, 8))
        box.grid_columnconfigure(0, weight=1)

        bar = ctk.CTkFrame(box, fg_color="transparent")
        bar.grid(row=0, column=0, sticky="ew", padx=6, pady=(6, 0))
        bar.grid_columnconfigure(1, weight=1)
        ctk.CTkLabel(bar, text="运行日志", font=ctk.CTkFont(size=12, weight="bold")
                     ).grid(row=0, column=0, sticky="w")
        ctk.CTkButton(bar, text="导出", width=60, fg_color="#3a3f45", hover_color="#4a5057",
                      command=self.export_log).grid(row=0, column=2, padx=4)
        ctk.CTkButton(bar, text="清空", width=60, fg_color="#3a3f45", hover_color="#4a5057",
                      command=lambda: self.log_box.delete("1.0", "end")
                      ).grid(row=0, column=3, padx=(0, 4))

        self.log_box = ctk.CTkTextbox(box, height=140, font=("Consolas", 11), fg_color="#16181a")
        self.log_box.grid(row=1, column=0, sticky="ew", padx=6, pady=6)

    # ---------------------------------------------------------------- 日志
    def log(self, text, level="info"):
        self._q.put(("log", (text, level)))

    def _pump_cb(self):
        """把受控端服务事件搬进 UI 队列（在线/离线/指令结果都靠它）"""
        while not self._stop:
            try:
                kind, data = self.cb.events.get(timeout=0.3)
            except queue.Empty:
                continue
            self._q.put(("cb", (kind, data)))

    def _drain(self):
        try:
            while True:
                kind, payload = self._q.get_nowait()
                if kind == "log":
                    text, level = payload
                    stamp = datetime.datetime.now().strftime("%H:%M:%S")
                    self.log_box.insert("end", "[%s] %s\n" % (stamp, text))
                    self.log_box.see("end")
                elif kind == "status":
                    self.status.configure(text=payload)
                elif kind == "host":
                    self._add_host(*payload)
                elif kind == "scan_end":
                    self._scanning = False
                    self.btn_scan.configure(state="normal")
                    # 扫描结束按当前在线受控端快照补齐/刷新受控列，避免清空重扫后显示“未部署”
                    self._sync_online_agents()
                elif kind == "share":
                    self.share_label.configure(text=payload)
                elif kind == "cb":
                    self._on_cb(*payload)
        except queue.Empty:
            pass
        self.after(80, self._drain)

    def export_log(self):
        path = filedialog.asksaveasfilename(defaultextension=".txt",
                                            filetypes=[("文本文件", "*.txt")])
        if path:
            with open(path, "w", encoding="utf-8") as f:
                f.write(self.log_box.get("1.0", "end"))
            self.log("日志已导出到 %s" % path)

    # ---------------------------------------------------------------- 扫描
    def _autofill(self):
        ip, plen, note = discovery.local_network()
        if ip:
            self._q.put(("log", ("本机网段 %s/%s%s" % (ip, plen, ("（%s）" % note) if note else ""), "info")))
            self.after(0, lambda: self._apply_autofill(ip, plen))
        elif note:
            self._q.put(("log", (note, "warn")))

    def _apply_autofill(self, ip, plen):
        self._auto_subnet = "%s/%s" % (ip, plen)
        if not self.set_subnet.get().strip():
            self.set_subnet.delete(0, "end")
            self.set_subnet.insert(0, self._auto_subnet)
            self._settings["subnet"] = self._auto_subnet
        self.port_label.configure(text="本机 IP：%s" % ip)

    def _setting_subnet(self):
        return (self._settings.get("subnet") or "").strip() or self._auto_subnet

    def _port_list(self):
        plist = self._parse_ports_text(self._settings.get("ports", DEFAULT_PORTS_TEXT))
        return plist or list(discovery.DEFAULT_PORTS)

    def start_scan(self):
        if self._scanning:
            return
        spec = self._setting_subnet()
        hosts, note = discovery.parse_spec(spec)
        if note and not hosts:
            if not spec:
                messagebox.showwarning("未设置网段",
                                       "未能自动识别本机网段，请到「设置」栏目填写默认网段。")
            self.status.configure(text=note)
            return
        self._clear()
        self._stop = False
        self._scanning = True
        self.btn_scan.configure(state="disabled")
        self.status.configure(text=note or "开始扫描...")
        threading.Thread(target=self._scan_worker,
                         args=(hosts, self._port_list()), daemon=True).start()

    def _scan_worker(self, hosts, ports):
        try:
            discovery.scan(hosts, ports,
                           on_host=lambda ip, name, port, cid, rtt:
                           self._q.put(("host", (ip, name, port, rtt, cid))),
                           on_status=lambda s: self._q.put(("status", s)),
                           stop=lambda: self._stop)
        except Exception as e:
            self._q.put(("log", ("扫描出错：%s" % e, "error")))
        finally:
            self._q.put(("scan_end", None))
            self.log("扫描结束")

    def stop_scan(self):
        self._stop = True
        self.status.configure(text="正在停止...")

    def _host_order(self, item):
        """表格排序键：本机永远第一，其余按 IP 数值升序"""
        local = "local" in self.tree.item(item, "tags")
        return (0 if local else 1, ip_key(self.tree.set(item, "ip")))

    def _insert_host(self, values, tags, is_local):
        """按 IP 顺序插入一行，保证扫描过程中表格始终整齐"""
        key = (0 if is_local else 1, ip_key(values[0]))
        for item in self.tree.get_children():
            if self._host_order(item) > key:
                return self.tree.insert("", self.tree.index(item),
                                        values=values, tags=tags)
        return self.tree.insert("", "end", values=values, tags=tags)

    def _agent_state_for(self, ip):
        """查询在线受控端快照（没有则返回 None）"""
        try:
            agents = self.cb.agents() if self.cb else []
        except Exception:
            agents = []
        for a in agents:
            if a.get("ip") == ip:
                return a
        return None

    def _apply_online_row(self, item, ip, agent):
        """按在线受控端快照刷新一行的受控列、标签、类型（已注入=蓝/未注入=琥珀）"""
        is_local = ip in self._local_ips
        injected = bool(agent.get("hook_ok")) if agent else False
        if is_local:
            tag = ("local",)
        else:
            tag = ("buddy",) if injected else ("buddyidle",)
        self.tree.set(item, "kind", "本机" if is_local else "受控")
        self.tree.set(item, "ctrl", "已注入" if injected else "未注入")
        self.tree.item(item, tags=tag)
        if agent and not self.tree.set(item, "name"):
            self.tree.set(item, "name", agent.get("hostname", ""))

    def _sync_online_agents(self):
        """把当前在线受控端同步到表格：已有行刷新状态，缺失行补上。
        用于扫描结束以及清空/重扫/软件重启后，避免实际仍连着的受控端显示“未部署”。"""
        if not self.cb:
            return
        try:
            agents = self.cb.agents()
        except Exception:
            agents = []
        added = 0
        for a in agents:
            ip = a.get("ip") or ""
            if not ip:
                continue
            item = self._tree_item_by_ip(ip)
            if item is None:
                is_local = ip in self._local_ips
                values = (ip, a.get("hostname", ""), "", "",
                          "本机" if is_local else "受控", "未部署")
                tags = ("local",) if is_local else ("buddy",)
                item = self._insert_host(values, tags, is_local)
                added += 1
            self._apply_online_row(item, ip, a)
        if added:
            self._refresh_count()
        self._refresh_ctrl_status()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _add_host(self, ip, name, port, rtt, cid):
        is_local = ip in self._local_ips
        agent = self._agent_state_for(ip)
        port_s = str(port) if port not in (None, "", 0, "0") else ""
        kind = "本机" if is_local else ("受控" if agent is not None else
                                       ("极域" if port_s else "普通"))
        values = (ip, name or "", port_s, ("%dms" % rtt) if rtt else "", kind, "未部署")
        item = self._tree_item_by_ip(ip)
        if item is not None:
            # 已有行（例如受控端先上报上线插过行）：只补齐扫描信息，保留在线状态，避免重复行
            if name and not self.tree.set(item, "name"):
                self.tree.set(item, "name", name)
            if port_s:
                self.tree.set(item, "port", port_s)
            if rtt:
                self.tree.set(item, "rtt", "%dms" % rtt)
            self.tree.set(item, "kind", kind)
            if agent is not None:
                self._apply_online_row(item, ip, agent)
            elif is_local:
                self.tree.item(item, tags=("local",))
            else:
                self.tree.item(item, tags=("jiyu",) if port_s else ())
        else:
            if is_local:
                tags = ("local",)
            elif agent is not None:
                tags = ("buddy",) if agent.get("hook_ok") else ("buddyidle",)
            elif port_s:
                tags = ("jiyu",)
            else:
                tags = ()
            item = self._insert_host(values, tags, is_local)
            if agent is not None:
                self._apply_online_row(item, ip, agent)
        self._refresh_count()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _clear(self):
        for item in self.tree.get_children():
            self.tree.delete(item)
        self._refresh_count()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _select_all(self):
        self.tree.selection_set(self.tree.get_children())

    def _invert(self):
        current = set(self.tree.selection())
        self.tree.selection_set([i for i in self.tree.get_children() if i not in current])

    def _select_jiyu(self):
        self.tree.selection_set([i for i in self.tree.get_children()
                                 if self.tree.item(i, "tags")])

    def _sort(self, column):
        rows = [(self.tree.set(i, column), i) for i in self.tree.get_children()]

        def key(pair):
            v, item = pair
            if column == "ip":
                local = "local" in self.tree.item(item, "tags")
                return (0 if local else 1, ip_key(v))
            if column in ("port", "rtt"):
                return int(v.replace("ms", "") or 0)
            if column == "ctrl":
                return v
            return v.lower()
        for idx, (_, item) in enumerate(sorted(rows, key=key)):
            self.tree.move(item, "", idx)

    def _refresh_count(self):
        n = len(self.tree.selection())
        self.target_label.configure(text="已选 %d 台" % n)

    # ---- 表格缩放（Ctrl + 滚轮，类似终端） ----
    TREE_FONT_MIN = 10
    TREE_FONT_MAX = 22

    def _zoom_tree(self, event):
        step = 1 if event.delta > 0 else -1
        size = max(self.TREE_FONT_MIN,
                   min(self.TREE_FONT_MAX, self._tree_font_size + step))
        if size != self._tree_font_size:
            self._tree_font_size = size
            self._apply_tree_font()
            self.status.configure(text="表格字号 %d（Ctrl+滚轮继续调整）" % size)
        return "break"

    def _apply_tree_font(self):
        size = self._tree_font_size
        rowheight = max(26, int(size * 2.55))
        style = ttk.Style()
        style.configure("CK.Treeview", font=("Microsoft YaHei", size),
                        rowheight=rowheight)
        # 表头同步缩放
        style.configure("CK.Treeview.Heading",
                        font=("Microsoft YaHei", size, "bold"))
        # 列宽适度跟随（上限 1.35 倍，避免超出左栏宽度被裁）
        scale = min(1.35, size / 10.0)
        for key, base in getattr(self, "_tree_col_base", {}).items():
            self.tree.column(key, width=int(base * scale))

    def _copy_ips(self):
        ips = self.selected()
        if not ips:
            return
        self.clipboard_clear()
        self.clipboard_append(";".join(ips))
        self.log("已复制 %d 个 IP" % len(ips))

    def _context_menu(self, event):
        row = self.tree.identify_row(event.y)
        if row and row not in self.tree.selection():
            self.tree.selection_set(row)
        self.menu.tk_popup(event.x_root, event.y_root)

    def selected(self):
        return [self.tree.set(i, "ip") for i in self.tree.selection()]

    # ---------------------------------------------------------------- 发送
    def _require(self, allow_local=False):
        ips = self.selected()
        if not ips:
            messagebox.showwarning("未选择目标", "请先在左侧表格中选择主机（可 Ctrl/Shift 多选）。")
            return None
        if allow_local:
            return ips
        local = [ip for ip in ips if ip in self._local_ips]
        if local:
            rest = [ip for ip in ips if ip not in self._local_ips]
            messagebox.showinfo(
                "已跳过本机",
                "本机（%s）不执行该操作。\n\n"
                "本机只支持「消息」页的课堂消息发送，用于测试重放；\n"
                "其余功能一律不对本机执行，也不会向本机极域注入 Hook。"
                % "、".join(local))
            return rest or None
        return ips

    def _run(self, command, title, confirm=False, ports=None):
        ips = self._require()
        if not ips:
            return
        full = command if tasks.MARK in command else tasks.MARK + command
        if len(full) > protocol.EXEC_CMD_MAX:
            packet = protocol.build_execute(ips[0], full)
            messagebox.showerror(
                "命令过长",
                "『%s』长度 %d 字符，超过单包上限 %d 字符。\n\n"
                "当前报文 %d 字节（上限 %d 字节），超过会被极域截断，目标机不会有任何反应。\n\n"
                "请缩短命令、路径或文件名后重试。"
                % (title, len(full), protocol.EXEC_CMD_MAX,
                   len(packet), protocol.MAX_UDP_PAYLOAD))
            return
        if confirm:
            text = "将向 %d 台主机执行『%s』：\n%s\n\n确定继续？" % (
                len(ips), title, "\n".join(ips[:12]))
            if not messagebox.askyesno("二次确认", text):
                return
        try:
            port = int(self._settings.get("port", DEFAULT_PORT))
        except Exception:
            port = DEFAULT_PORT
        try:
            retry = max(1, int(self._settings.get("retry", DEFAULT_RETRY)))
        except Exception:
            retry = DEFAULT_RETRY
        try:
            gap = max(0.0, min(10.0, float(self._settings.get("gap", DEFAULT_GAP))))
        except Exception:
            gap = DEFAULT_GAP
        threading.Thread(target=self._sender,
                         args=(ips, port, retry, gap, command, title, ports), daemon=True).start()

    def _sender(self, ips, port, retry, gap, command, title, ports=None):
        # 统一打 CB_MARK：受控端 Hook 见到标记即放行，不会当成极域老师的命令拦截
        if tasks.MARK not in command:
            command = tasks.MARK + command
        jobs = []
        for ip in ips:
            p = (ports or {}).get(ip) or port
            try:
                packet = protocol.build_execute(ip, command)
            except Exception as e:
                self.log("%s 组包失败 %s：%s" % (title, ip, e), "error")
                continue
            jobs.append((ip, p, packet))
        sent = 0
        # gap=0：同时并发发送（连发不等待）；gap>0：每次发送之间等待 gap 秒
        for idx, (ip, p, packet) in enumerate(jobs):
            for i in range(retry):
                if discovery.send(packet, ip, p):
                    sent += 1
                else:
                    self.log("发送失败 %s" % ip, "error")
                if gap > 0 and (i + 1 < retry or idx + 1 < len(jobs)):
                    threading.Event().wait(gap)
            self.log("%s -> %s:%d（报文 %d 字节）" % (title, ip, p, len(packet)))
        self.log("%s 完成：%d 台目标，%d 次发送" % (title, len(ips), sent), "success")

    # ---------------------------------------------------------------- 动作
    def do_message(self):
        text = self.msg.get("1.0", "end").strip()
        if not text:
            return
        if len(text) > protocol.MESSAGE_TEXT_MAX:
            packet = protocol.build_message("0.0.0.0", text)
            messagebox.showerror(
                "消息过长",
                "消息长度 %d 字符，超过单包上限 %d 字符。\n\n"
                "当前报文 %d 字节（上限 %d 字节），超过会被极域截断，学生端只会显示半截。\n\n"
                "请删减后重试。" % (len(text), protocol.MESSAGE_TEXT_MAX,
                                   len(packet), protocol.MAX_UDP_PAYLOAD))
            return
        # 消息是唯一允许对本机执行的操作（用于验证重放链路）
        ips = self._require(allow_local=True)
        if not ips:
            return
        try:
            port = int(self._settings.get("port", DEFAULT_PORT))
        except Exception:
            port = DEFAULT_PORT
        threading.Thread(target=self._send_message, args=(ips, port, text), daemon=True).start()

    def _send_message(self, ips, port, text):
        packet = None
        for ip in ips:
            try:
                packet = protocol.build_message(ip, text)
            except Exception as e:
                self.log("消息组包失败：%s" % e, "error")
                continue
            discovery.send(packet, ip, port)
            self.log("消息 -> %s" % ip)
        self.log("消息发送完成", "success")

    def do_command(self):
        cmd = self.cmd.get("1.0", "end").strip()
        if cmd:
            self._run(cmd, "执行命令")

    def _fill_cmd(self, value):
        self.cmd.delete("1.0", "end")
        self.cmd.insert("1.0", value)

    def do_power(self, name):
        command, confirm = tasks.POWER[name]
        if name in ("关机", "重启"):
            try:
                delay = max(0, int(self.power_delay.get()))
            except Exception:
                delay = 0
            command = command.replace("/t 0", "/t %d" % delay)
        self._run(command, name, confirm=confirm)

    def do_open_url(self):
        url = self.url.get().strip()
        if not url:
            return
        if self.kiosk.get():
            if not url.startswith(("http://", "https://")):
                url = "http://" + url
            command = 'start msedge --kiosk "%s"' % url
        else:
            command = tasks.open_url(url)
        self._run(command, "打开网页")

    def do_open_app(self):
        path = self.app_path.get().strip()
        if not path:
            return
        self._run(tasks.open_app(path), "打开程序")

    def do_kill(self):
        cmd = self.kill_cmd.get().strip()
        if cmd:
            self._run(cmd, "杀极域进程", confirm=True)

    # ---------------------------------------------------------------- 文件
    def pick_file(self):
        path = filedialog.askopenfilename()
        if path:
            if self._server and self._server.file_path != os.path.abspath(path):
                self.stop_share()
            self._server_file = path
            self.file_label.configure(text="%s（%.1f MB）" % (
                os.path.basename(path), os.path.getsize(path) / 1024 / 1024))

    def stop_share(self):
        if self._server:
            self._server.stop()
            self._server = None
            self._q.put(("share", ""))
            self.log("已停止文件共享")

    def _toggle_dest(self):
        """勾选「发送到桌面」时禁用目录输入框"""
        state = "disabled" if self.send_desktop.get() else "normal"
        self.dest_dir.configure(state=state)
        if state == "normal":
            self.dest_dir.focus_set()

    def _dest_dir(self):
        """读取目标目录；桌面返回空串，输入不合法返回 None

        这里只接受目录（如 D:\\），如果末尾误带了要发送的文件名会自动去掉。
        """
        if self.send_desktop.get():
            return ""
        d = self.dest_dir.get().strip().strip('"')
        if not d:
            messagebox.showwarning(
                "未填写目录",
                "请取消勾选「发送到桌面」后填写目标目录，例如 D:\\ 或 C:\\课堂资料。")
            return None

        name = os.path.basename(self._server_file or "")
        tail = d.rstrip("\\/").rsplit("\\", 1)[-1].rsplit("/", 1)[-1]
        if name and tail.lower() == name.lower():
            parent = d.rstrip("\\/")[:-len(tail)].rstrip("\\/")
            if not parent:
                messagebox.showwarning(
                    "目录不正确",
                    "请填写目录，不要带文件名，例如 D:\\ 而不是 D:\\%s。" % name)
                return None
            self.log("已忽略目录末尾的文件名：%s" % name, "warn")
            d = parent

        bad = [c for c in "&|<>^%" if c in d]
        if bad:
            messagebox.showwarning(
                "目录含特殊字符",
                "目录中不能包含 %s，这些字符会被命令行解析破坏。\n"
                "请换一个目录名后重试。" % " ".join(bad))
            return None
        return d

    def do_send_file(self):
        if not self._server_file:
            messagebox.showwarning("未选择文件", "请先选择要发送的文件。")
            return
        ips = self._require()
        if not ips:
            return
        dest = self._dest_dir()
        if dest is None:
            return
        host_ip = local_ip_for(ips) or discovery.local_network()[0]
        if not host_ip:
            self.log("获取本机 IP 失败", "error")
            return
        if not self._server:
            try:
                self._server = fileserver.FileServer(self._server_file)
                url = self._server.start(host_ip)
                self._q.put(("share", "共享中：%s" % url))
                self.log("文件共享已启动：%s" % url)
            except Exception as e:
                self.log("启动共享失败：%s" % e, "error")
                self._server = None
                return
        else:
            url = tasks.build_url(host_ip, self._server.port, self._server.file_name)

        name = os.path.basename(self._server_file)
        command = tasks.download(url, name, dest)
        self.log("发送 %s -> %s" % (name, dest or "桌面"))
        self._run(command, "发送文件" if not dest else "发送文件到 %s" % dest)

    # ---------------------------------------------------------------- 受控端
    def _tab_control(self):
        host = self.tabview.tab("受控端")
        # 内容较多，放进可滚动容器，避免矮窗口时按钮/输出框被裁掉
        tab = ctk.CTkScrollableFrame(host, fg_color="transparent")
        tab.pack(fill="both", expand=True)
        tab.grid_columnconfigure(0, weight=1)

        info = ctk.CTkFrame(tab, fg_color="transparent")
        info.grid(row=0, column=0, sticky="ew", padx=8, pady=(10, 2))
        info.grid_columnconfigure(1, weight=1)
        ctk.CTkLabel(info, text="受控端服务").grid(row=0, column=0, sticky="w", padx=(2, 6))
        self.ctrl_status = ctk.CTkLabel(info, text="启动中…", text_color="gray60", anchor="e")
        self.ctrl_status.grid(row=0, column=1, sticky="e")

        # ---- 部署（走极域 UDP，未受控机器也能装） ----
        dep = ctk.CTkFrame(tab)
        dep.grid(row=1, column=0, sticky="ew", padx=8, pady=(2, 2))
        for i in range(3):
            dep.grid_columnconfigure(i, weight=1)
        ctk.CTkLabel(dep, text="受控端部署（经极域通道下发，无需预先安装）",
                     font=ctk.CTkFont(size=12, weight="bold")
                     ).grid(row=0, column=0, columnspan=3, sticky="w", padx=8, pady=(6, 2))
        ctk.CTkButton(dep, text="部署受控端", height=28,
                      fg_color="#2E7D32", hover_color="#1B5E20",
                      command=self.do_deploy
                      ).grid(row=1, column=0, padx=4, pady=(2, 6), sticky="ew")
        ctk.CTkButton(dep, text="注入/分离", height=28,
                      fg_color="#EF6C00", hover_color="#E65100",
                      command=self.do_toggle_agent
                      ).grid(row=1, column=1, padx=4, pady=(2, 4), sticky="ew")
        ctk.CTkButton(dep, text="卸载受控端", height=28,
                      fg_color="#6A1B9A", hover_color="#4A148C",
                      command=self.do_uninstall_agent
                      ).grid(row=1, column=2, padx=4, pady=(2, 4), sticky="ew")
        ctk.CTkLabel(dep, text="注入/分离：选中在线受控机后点击，已注入的会与极域分离（变为未注入），"
                              "未注入的会重新注入（变为已注入）；两种情况都保持与 ClassKit 的连接。",
                     text_color="gray60", font=ctk.CTkFont(size=11), anchor="w",
                     justify="left", wraplength=430
                     ).grid(row=2, column=0, columnspan=3, sticky="w", padx=10, pady=(0, 6))

        # ---- 策略 ----
        pol = ctk.CTkFrame(tab)
        pol.grid(row=2, column=0, sticky="ew", padx=8, pady=(4, 2))
        pol.grid_columnconfigure(0, weight=1)
        pol.grid_columnconfigure(1, weight=1)
        ctk.CTkLabel(pol, text="反控制策略（对选中受控机生效）",
                     font=ctk.CTkFont(size=12, weight="bold")
                     ).grid(row=0, column=0, columnspan=2, sticky="w", padx=8, pady=(6, 2))

        self._pol_sw = {}
        switches = (
            ("fake_desktop", "反监视（假桌面）", 0),
            ("block_devices", "屏蔽驱动（网络/U盘）", 0),
            ("block_input", "禁止远程键鼠控制", 1),
            ("block_power", "拦截关机/重启", 1),
            ("block_blackout", "拦截黑屏肃静", 1),
            ("block_close", "禁止极域结束进程/关窗口", 1),
            ("gb_auto_window", "全屏广播自动转窗口", 1),
            ("gb_lock", "锁定广播窗", 0),
        )
        for idx, (key, label, default) in enumerate(switches):
            sw = ctk.CTkSwitch(pol, text=label, font=ctk.CTkFont(size=11))
            sw.grid(row=1 + idx // 2, column=idx % 2, sticky="w", padx=10, pady=2)
            if default:
                sw.select()
            self._pol_sw[key] = sw

        rowcm = ctk.CTkFrame(pol, fg_color="transparent")
        rowcm.grid(row=1 + (len(switches) + 1) // 2, column=0, columnspan=2,
                   sticky="ew", padx=8, pady=(4, 8))
        rowcm.grid_columnconfigure(1, weight=1)
        ctk.CTkLabel(rowcm, text="极域命令策略", font=ctk.CTkFont(size=11)
                     ).grid(row=0, column=0, sticky="w", padx=(2, 6))
        self.pol_exec = ctk.CTkOptionMenu(rowcm, values=["逐个询问", "全部阻止", "全部放行"],
                                          width=110, font=ctk.CTkFont(size=11))
        self.pol_exec.set("逐个询问")
        self.pol_exec.grid(row=0, column=1, sticky="w")
        ctk.CTkButton(rowcm, text="应用策略", width=90, height=26,
                      fg_color="#1565C0", hover_color="#0D47A1",
                      command=self.do_policy_apply
                      ).grid(row=0, column=2, padx=(6, 0))

        # ---- 广播窗控制 ----
        gb = ctk.CTkFrame(tab)
        gb.grid(row=3, column=0, sticky="ew", padx=8, pady=2)
        for i in range(4):
            gb.grid_columnconfigure(i, weight=1)
        ctk.CTkLabel(gb, text="广播窗口控制", font=ctk.CTkFont(size=12, weight="bold")
                     ).grid(row=0, column=0, columnspan=4, sticky="w", padx=8, pady=(6, 2))
        ctk.CTkButton(gb, text="切全屏", height=28, fg_color="#3949AB", hover_color="#283593",
                      command=lambda: self.do_gb("fullscreen")
                      ).grid(row=1, column=0, padx=4, pady=2, sticky="ew")
        ctk.CTkButton(gb, text="切窗口", height=28, fg_color="#00838F", hover_color="#006064",
                      command=lambda: self.do_gb("window")
                      ).grid(row=1, column=1, padx=4, pady=2, sticky="ew")
        ctk.CTkButton(gb, text="查询状态", height=28, fg_color="#546E7A", hover_color="#37474F",
                      command=lambda: self.do_gb("query")
                      ).grid(row=1, column=2, padx=4, pady=2, sticky="ew")
        ctk.CTkButton(gb, text="解除锁定", height=28, fg_color="#6A1B9A", hover_color="#4A148C",
                      command=self.do_gb_unlock
                      ).grid(row=1, column=3, padx=4, pady=2, sticky="ew")
        self.gb_status = ctk.CTkLabel(gb, text="广播窗状态：未查询", text_color="gray60",
                                      font=ctk.CTkFont(size=11), anchor="w")
        self.gb_status.grid(row=2, column=0, columnspan=4, sticky="w", padx=10, pady=(2, 6))

        ctk.CTkLabel(tab, text="受控列：已注入＝反控制生效；未注入＝已分离（仍保持连接，可再点「注入/分离」）；"
                              "未部署＝未安装受控端。\n"
                              "部署后的机器走直连通道（不受极域拦截）；"
                              "橙色「本机」只允许发送课堂消息，其余操作一律跳过，"
                              "也不会给本机极域注入 Hook。",
                     text_color="gray60", font=ctk.CTkFont(size=11), justify="left", wraplength=430
                     ).grid(row=4, column=0, sticky="w", padx=10, pady=(2, 4))

        rowc = ctk.CTkFrame(tab, fg_color="transparent")
        rowc.grid(row=5, column=0, sticky="ew", padx=8, pady=4)
        rowc.grid_columnconfigure(0, weight=1)
        ctk.CTkLabel(rowc, text="受控端命令已移至「受控命令」栏目（类终端，无长度限制）",
                     text_color="gray60", font=ctk.CTkFont(size=11), anchor="w"
                     ).grid(row=0, column=0, sticky="w")

        paths = ctk.CTkFrame(tab)
        paths.grid(row=6, column=0, sticky="ew", padx=8, pady=(4, 12))
        ctk.CTkLabel(paths, text="受控端理论安装位置与日志（调试时带回）",
                     font=ctk.CTkFont(size=11, weight="bold"), anchor="w"
                     ).pack(fill="x", padx=10, pady=(6, 2))
        ctk.CTkLabel(
            paths,
            text="安装目录：%TEMP%\\ClassBuddy\n"
                 "　　　　　极域以 SYSTEM 运行时：C:\\Windows\\Temp\\ClassBuddy\n"
                 "日志文件：ClassBuddyAgent.log、ClassBuddyHook.log、deploy.log（同目录）",
            text_color="gray60", font=ctk.CTkFont(size=11), justify="left", anchor="w"
            ).pack(fill="x", padx=10, pady=(0, 6))

        self._refresh_ctrl_status()

    # ---- 受控命令（单台终端 / 多台命令） ----
    def _tab_ctrl_terminal(self):
        tab = self.tabview.tab("受控命令")
        tab.grid_rowconfigure(1, weight=1)

        top = ctk.CTkFrame(tab, fg_color="transparent")
        top.grid(row=0, column=0, sticky="ew", padx=6, pady=(6, 0))
        top.grid_columnconfigure(0, weight=1)
        self.ct_hint = ctk.CTkLabel(top, text="", text_color="gray60",
                                    font=ctk.CTkFont(size=11), anchor="w",
                                    justify="left", wraplength=420)
        self.ct_hint.grid(row=0, column=0, sticky="w")
        ctk.CTkButton(top, text="清空", width=54, height=24, fg_color="#4a4a4a",
                      hover_color="#3a3a3a", command=self._clear_terminal
                      ).grid(row=0, column=1, sticky="e")

        content = ctk.CTkFrame(tab, fg_color="transparent")
        content.grid(row=1, column=0, sticky="nsew", padx=6, pady=(4, 6))
        content.grid_columnconfigure(0, weight=1)
        content.grid_rowconfigure(0, weight=1)

        # ---- 未选择 / 选择无效时的提示 ----
        self.ct_empty = ctk.CTkLabel(content, text="", text_color="gray60",
                                     font=ctk.CTkFont(size=12), justify="center")
        self.ct_empty.grid(row=0, column=0)

        # ---- 多台：与「命令」页一致的命令输入（无长度限制、不回传） ----
        self.ct_multi = ctk.CTkFrame(content, fg_color="transparent")
        self.ct_multi.grid(row=0, column=0, sticky="nsew")
        self.ct_multi.grid_columnconfigure(0, weight=1)
        self.ct_multi.grid_rowconfigure(0, weight=1)
        self.mct_cmd = ctk.CTkTextbox(self.ct_multi, font=("Consolas", 12))
        self.mct_cmd.grid(row=0, column=0, sticky="nsew", pady=(0, 4))
        self.mct_cmd.insert("1.0", "whoami")
        mquick = ctk.CTkFrame(self.ct_multi, fg_color="transparent")
        mquick.grid(row=1, column=0, sticky="ew")
        for i in range(3):
            mquick.grid_columnconfigure(i, weight=1)
        for idx, (label, value) in enumerate((
                ("用户名", "whoami"), ("网络", "ipconfig /all"), ("进程", "tasklist"))):
            ctk.CTkButton(mquick, text=label, height=26, fg_color="#3a3f45",
                          hover_color="#4a5057",
                          command=lambda v=value: self._fill_mct_cmd(v)
                          ).grid(row=0, column=idx, padx=3, pady=2, sticky="ew")
        ctk.CTkButton(self.ct_multi, text="在目标机执行", fg_color="#2E7D32",
                      hover_color="#1B5E20", height=34, command=self.do_ctrl_multi
                      ).grid(row=2, column=0, sticky="ew", pady=(4, 2))
        ctk.CTkLabel(self.ct_multi, text="走受控端直连通道：无长度限制；多台仅下发执行，不显示回传。",
                     text_color="gray60", font=ctk.CTkFont(size=11), anchor="w"
                     ).grid(row=3, column=0, sticky="w", padx=2, pady=(0, 4))

        # ---- 单台：类电脑终端（输入与输出都在终端内，回传实时显示） ----
        self.ct_single = ctk.CTkFrame(content, fg_color="#0c0c0c", corner_radius=6)
        self.ct_single.grid(row=0, column=0, sticky="nsew")
        self.ct_single.grid_columnconfigure(0, weight=1)
        self.ct_single.grid_rowconfigure(0, weight=1)
        self.term_out = ctk.CTkTextbox(self.ct_single, font=("Consolas", 11),
                                       fg_color="#0c0c0c", text_color="#d8d8d8",
                                       wrap="word", corner_radius=0, border_width=0)
        self.term_out.grid(row=0, column=0, sticky="nsew", padx=2, pady=(2, 0))
        self.term_out.configure(state="disabled")
        prompt_row = ctk.CTkFrame(self.ct_single, fg_color="#0c0c0c", corner_radius=0)
        prompt_row.grid(row=1, column=0, sticky="ew", padx=2, pady=(0, 2))
        prompt_row.grid_columnconfigure(1, weight=1)
        self.term_prompt = ctk.CTkLabel(prompt_row, text="PS>", text_color="#7ED48B",
                                        font=("Consolas", 11))
        self.term_prompt.grid(row=0, column=0, sticky="w", padx=(6, 4), pady=4)
        self.term_in = ctk.CTkEntry(prompt_row, font=("Consolas", 11),
                                    fg_color="#0c0c0c", border_width=0,
                                    text_color="#e8e8e8")
        self.term_in.grid(row=0, column=1, sticky="ew", pady=4, padx=(0, 6))
        self.term_in.bind("<Return>", lambda e: self._term_submit())

        self.ct_empty.grid_remove()
        self.ct_multi.grid_remove()
        self.ct_single.grid_remove()
        self._update_ctrl_cmd_mode()

    def _fill_mct_cmd(self, value):
        self.mct_cmd.delete("1.0", "end")
        self.mct_cmd.insert("1.0", value)
        self.mct_cmd.focus_set()

    def _ctrl_cmd_targets(self):
        """返回 (valid_ips, invalid_ips)；合法 = 在线受控端且非本机（已注入/未注入均可）"""
        valid, invalid = [], []
        for ip in self.selected():
            if ip not in self._local_ips and self.cb.is_online(ip):
                valid.append(ip)
            else:
                invalid.append(ip)
        return valid, invalid

    def _on_tree_select(self):
        self._refresh_count()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _ctrl_state_text(self, ip):
        item = self._tree_item_by_ip(ip)
        if item is not None:
            st = self.tree.set(item, "ctrl")
            if st in ("已注入", "未注入"):
                return st
        return "未注入"

    def _update_ctrl_cmd_mode(self):
        valid, invalid = self._ctrl_cmd_targets()
        n = len(self.selected())
        if n == 0:
            mode = "empty"
            self.ct_hint.configure(text="请选择一台或多台已注入或未注入的受控机")
            self.ct_empty.configure(
                text="请选择一台或多台已注入或未注入的受控机\n"
                     "（未注入仅表示未挂 Hook，仍可执行受控命令）")
        elif invalid or not valid:
            mode = "invalid"
            self.ct_hint.configure(
                text="只能选择已注入或未注入的受控机（本机/未部署不可执行受控命令）")
            self.ct_empty.configure(
                text="当前选择中包含本机或未部署/未上线的机器\n"
                     "只能选择已注入或未注入的受控机")
        elif len(valid) == 1:
            mode = "single"
            ip = valid[0]
            st = self._ctrl_state_text(ip)
            self.ct_hint.configure(text="单台终端：%s（%s）— 输入命令回车执行，回传实时显示"
                                        % (ip, st))
        else:
            mode = "multi"
            self.ct_hint.configure(
                text="多台命令：已选 %d 台 — 与「命令」页一致，无长度限制，不显示回传"
                     % len(valid))

        for w in (self.ct_empty, self.ct_multi, self.ct_single):
            w.grid_remove()
        if mode in ("empty", "invalid"):
            self.ct_empty.grid()
        elif mode == "multi":
            self.ct_multi.grid()
        else:
            self.ct_single.grid()
            ip = valid[0]
            agents = {a.get("ip"): a for a in self.cb.agents()}
            host = (agents.get(ip) or {}).get("hostname", "")
            if ip != self._term_ip:
                self._term_reset(ip, host, self._ctrl_state_text(ip))
        self._ctrl_cmd_mode = mode

    def _term_reset(self, ip, host, state_text):
        self._term_ip = ip
        self._term_host = host
        self._term_busy = False
        self._term_seq = 0
        self._term_decoders = {}
        self.term_out.configure(state="normal")
        self.term_out.delete("1.0", "end")
        self.term_out.configure(state="disabled")
        self.term_prompt.configure(text="PS %s>" % ip)
        self.term_in.configure(state="normal")
        self.term_in.delete(0, "end")
        self._append_terminal("受控终端 %s（%s，%s）\n"
                              "输入命令后回车执行，输出实时显示；在左侧改选其它机器可切换目标。\n\n"
                              % (ip, host or "?", state_text))

    def _append_terminal(self, text):
        if not text:
            return
        self.term_out.configure(state="normal")
        self.term_out.insert("end", text)
        self.term_out.see("end")
        self.term_out.configure(state="disabled")

    def _clear_terminal(self):
        self.term_out.configure(state="normal")
        self.term_out.delete("1.0", "end")
        self.term_out.configure(state="disabled")

    def _term_submit(self):
        if self._term_busy:
            return
        cmd = self.term_in.get().strip()
        if not cmd:
            return
        ip = self._term_ip
        if not ip:
            return
        if ip in self._local_ips or not self.cb.is_online(ip):
            self._append_terminal("[目标不可用：%s 未上线或未部署]\n\n" % ip)
            return
        self._runseq += 1
        seq = self._runseq
        self._term_seq = seq
        self._term_busy = True
        self._term_decoders = {}
        self._pending_exec[seq] = (ip, self._term_host, cmd)
        self.term_in.delete(0, "end")
        self.term_in.configure(state="disabled")
        self._append_terminal("PS %s> %s\n" % (ip, cmd))
        if not self.cb.send_ip(ip, {"type": "exec", "seq": seq, "cmd": cmd,
                                    "timeout": 0, "stream": 1}):
            self._term_busy = False
            self._term_seq = 0
            self.term_in.configure(state="normal")
            self._append_terminal("[发送失败：受控端连接不可用]\n\n")
            self.log("受控命令下发失败：%s 连接不可用" % ip, "error")

    def do_ctrl_multi(self):
        cmd = self.mct_cmd.get("1.0", "end").strip()
        if not cmd:
            return
        valid, invalid = self._ctrl_cmd_targets()
        if not valid and not invalid:
            messagebox.showwarning("未选择目标",
                                   "请选择一台或多台已注入或未注入的受控机。")
            return
        if invalid or not valid:
            messagebox.showwarning(
                "选择无效",
                "只能选择已注入或未注入的受控机（本机/未部署不可执行受控命令）。")
            return
        if len(valid) == 1:
            messagebox.showinfo("当前为单台终端",
                                "选中一台时请直接在终端输入框中输入命令后回车。")
            return
        agents = {a.get("ip"): a for a in self.cb.agents()}
        done = 0
        for ip in valid:
            self._runseq += 1
            a = agents.get(ip) or {}
            self._pending_exec[self._runseq] = (ip, a.get("hostname", ""), cmd)
            if self.cb.send_ip(ip, {"type": "exec", "seq": self._runseq,
                                    "cmd": cmd, "timeout": 60}):
                done += 1
        if done:
            self.log("受控命令已下发 %d 台：%s" % (done, cmd[:80]), "success")

    # ---- 设置（默认网段/端口/扫描端口/重试/间隔） ----
    @staticmethod
    def _parse_ports_text(s):
        out = []
        for c in str(s or "").replace(" ", ",").replace("，", ",").split(","):
            c = c.strip()
            if not c:
                continue
            if not c.isdigit():
                return None
            p = int(c)
            if p < 1 or p > 65535:
                return None
            if p not in out:
                out.append(p)
        return out or None

    @staticmethod
    def _parse_gap_text(s):
        s = str(s).strip()
        if not re.match(r"^\d+(\.\d)?$", s):
            return None
        v = float(s)
        if v < 0 or v > 10:
            return None
        return v

    @staticmethod
    def _fmt_gap(v):
        f = float(v)
        return str(int(f)) if abs(f - int(f)) < 1e-9 else "%.1f" % f

    def _load_settings(self):
        s = {
            "subnet": "",
            "port": DEFAULT_PORT,
            "ports": DEFAULT_PORTS_TEXT,
            "retry": DEFAULT_RETRY,
            "gap": DEFAULT_GAP,
        }
        try:
            with open(SETTINGS_FILE, "r", encoding="utf-8") as f:
                raw = json.load(f)
        except Exception:
            return s
        if not isinstance(raw, dict):
            return s
        sub = raw.get("subnet")
        if isinstance(sub, str) and sub.strip():
            hosts, _note = discovery.parse_spec(sub.strip())
            if hosts:
                s["subnet"] = sub.strip()
        try:
            p = int(raw.get("port"))
            if 1 <= p <= 65535:
                s["port"] = p
        except Exception:
            pass
        if isinstance(raw.get("ports"), str):
            pl = self._parse_ports_text(raw["ports"])
            if pl:
                s["ports"] = ",".join(str(p) for p in pl)
        try:
            r = int(raw.get("retry"))
            if 1 <= r <= 20:
                s["retry"] = r
        except Exception:
            pass
        try:
            g = float(raw.get("gap"))
            if 0 <= g <= 10:
                s["gap"] = round(g, 1)
        except Exception:
            pass
        return s

    def _settings_config(self, s):
        cfg = {}
        if s["subnet"] and s["subnet"] != self._auto_subnet:
            cfg["subnet"] = s["subnet"]
        if s["port"] != DEFAULT_PORT:
            cfg["port"] = s["port"]
        if s["ports"] != DEFAULT_PORTS_TEXT:
            cfg["ports"] = s["ports"]
        if s["retry"] != DEFAULT_RETRY:
            cfg["retry"] = s["retry"]
        if abs(s["gap"] - DEFAULT_GAP) > 1e-9:
            cfg["gap"] = s["gap"]
        return cfg

    def _write_settings_config(self, s):
        cfg = self._settings_config(s)
        if cfg:
            try:
                with open(SETTINGS_FILE, "w", encoding="utf-8") as f:
                    json.dump(cfg, f, ensure_ascii=False, indent=2)
                self.log("设置已保存并生成配置文件：%s" % SETTINGS_FILE, "success")
            except OSError as e:
                self.log("保存配置文件失败：%s" % e, "error")
        else:
            try:
                if os.path.exists(SETTINGS_FILE):
                    os.remove(SETTINGS_FILE)
            except OSError:
                pass
            self.log("设置为默认值，未生成配置文件")

    def _fill_settings_ui(self):
        for w, key in ((self.set_subnet, "subnet"), (self.set_port, "port"),
                       (self.set_ports, "ports"), (self.set_retry, "retry"),
                       (self.set_gap, "gap")):
            w.delete(0, "end")
            v = self._settings[key]
            if key == "gap":
                v = self._fmt_gap(v)
            w.insert(0, str(v))

    def _tab_settings(self):
        tab = self.tabview.tab("设置")
        frame = ctk.CTkScrollableFrame(tab, fg_color="transparent")
        frame.pack(fill="both", expand=True)
        frame.grid_columnconfigure(1, weight=1)

        ctk.CTkLabel(frame, text="提示：以下默认值能用就不用改；修改后点「保存设置」生效，"
                                 "调整后会在程序目录生成 ClassKit.json（恢复默认则删除配置）。",
                     text_color="#D9B36C", font=ctk.CTkFont(size=11), anchor="w",
                     justify="left", wraplength=430
                     ).grid(row=0, column=0, columnspan=2, sticky="w", padx=8, pady=(6, 8))

        def add_row(r, label, entry, hint):
            ctk.CTkLabel(frame, text=label, font=ctk.CTkFont(size=12)
                         ).grid(row=r, column=0, sticky="w", padx=(8, 6), pady=(4, 0))
            entry.grid(row=r, column=1, sticky="ew", padx=(0, 8), pady=(4, 0))
            ctk.CTkLabel(frame, text=hint, text_color="gray60",
                         font=ctk.CTkFont(size=11), anchor="w", justify="left",
                         wraplength=420
                         ).grid(row=r + 1, column=0, columnspan=2, sticky="w",
                                padx=8, pady=(0, 4))

        self.set_subnet = ctk.CTkEntry(frame, placeholder_text="留空自动识别，如 192.168.1.0/24")
        add_row(1, "默认网段", self.set_subnet,
                "留空则自动识别本机网段；也可填 192.168.1.0/24 或 192.168.1")

        self.set_port = ctk.CTkEntry(frame, placeholder_text=str(DEFAULT_PORT))
        add_row(3, "极域端口", self.set_port,
                "极域 UDP 默认通信端口（消息/命令/文件等未单独指定端口时使用）")

        self.set_ports = ctk.CTkEntry(frame, placeholder_text=DEFAULT_PORTS_TEXT)
        add_row(5, "扫描端口", self.set_ports,
                "扫描时依次探测的端口，用英文逗号分隔（默认 %s）" % DEFAULT_PORTS_TEXT)

        self.set_retry = ctk.CTkEntry(frame, placeholder_text=str(DEFAULT_RETRY))
        add_row(7, "重试", self.set_retry,
                "提示：每台目标重复发送的次数，1=只发一次；网络丢包时可调到 2~3")

        self.set_gap = ctk.CTkEntry(frame, placeholder_text="0")
        add_row(9, "间隔（秒）", self.set_gap,
                "提示：多选时的发送间隔，可填 0~10 的整数或一位小数（如 0、0.5、2）；"
                "0=同时并发发送（默认）")

        btns = ctk.CTkFrame(frame, fg_color="transparent")
        btns.grid(row=11, column=0, columnspan=2, sticky="ew", padx=8, pady=(10, 12))
        for i in range(2):
            btns.grid_columnconfigure(i, weight=1)
        ctk.CTkButton(btns, text="保存设置", fg_color="#1565C0", hover_color="#0D47A1",
                      height=32, command=self.do_save_settings
                      ).grid(row=0, column=0, padx=(0, 4), sticky="ew")
        ctk.CTkButton(btns, text="恢复默认", fg_color="#4a4a4a", hover_color="#3a3a3a",
                      height=32, command=self.do_reset_settings
                      ).grid(row=0, column=1, padx=(4, 0), sticky="ew")

        self._fill_settings_ui()

    def do_save_settings(self):
        subnet = self.set_subnet.get().strip()
        if subnet:
            hosts, note = discovery.parse_spec(subnet)
            if not hosts:
                messagebox.showerror("设置无效", "网段格式不正确：%s\n%s" % (subnet, note or ""))
                return
        port_s = self.set_port.get().strip()
        if not port_s.isdigit() or not (1 <= int(port_s) <= 65535):
            messagebox.showerror("设置无效", "极域端口应为 1~65535 的数字")
            return
        ports = self._parse_ports_text(self.set_ports.get())
        if not ports:
            messagebox.showerror("设置无效", "扫描端口格式不正确（示例：%s）" % DEFAULT_PORTS_TEXT)
            return
        retry_s = self.set_retry.get().strip()
        if not retry_s.isdigit() or not (1 <= int(retry_s) <= 20):
            messagebox.showerror("设置无效", "重试次数应为 1~20 的整数")
            return
        gap = self._parse_gap_text(self.set_gap.get())
        if gap is None:
            messagebox.showerror("设置无效", "间隔应为 0~10 的整数或一位小数（单位：秒）")
            return
        self._settings = {
            "subnet": subnet,
            "port": int(port_s),
            "ports": ",".join(str(p) for p in ports),
            "retry": int(retry_s),
            "gap": gap,
        }
        self._fill_settings_ui()
        self._write_settings_config(self._settings)

    def do_reset_settings(self):
        self._settings = {
            "subnet": self._auto_subnet,
            "port": DEFAULT_PORT,
            "ports": DEFAULT_PORTS_TEXT,
            "retry": DEFAULT_RETRY,
            "gap": DEFAULT_GAP,
        }
        self._fill_settings_ui()
        try:
            if os.path.exists(SETTINGS_FILE):
                os.remove(SETTINGS_FILE)
        except OSError:
            pass
        self.log("已恢复默认设置（不生成配置文件）", "success")

    def _open_about(self):
        AboutDialog(self)

    # ---- 部署 / 停止 / 卸载 ----
    def _ensure_deploy_server(self, targets=()):
        """启动（或复用）部署用 HTTP 服务，返回 (host_ip, port) 或 None"""
        # 每次重新定位：启动后再放外置 payload 也能生效
        src = payload_dir()
        missing = [n for n in tasks.DEPLOY_FILES
                   if not os.path.exists(os.path.join(src, n))]
        if missing:
            messagebox.showerror(
                "部署包不完整",
                "缺少以下文件：\n%s\n\n已查找位置：\n%s\n\n"
                "请运行 ClassBuddy\\build.ps1 重新编译，或把 payload\\ClassBuddy "
                "目录放到 ClassKit.exe 旁边。"
                % ("\n".join(missing), src))
            return None

        # 优先选与目标机同网段的本机 IP，避免 VPN/虚拟网卡抢了默认路由
        host_ip = local_ip_for(targets) or discovery.local_network()[0]
        if not host_ip:
            messagebox.showerror("网络错误", "无法获取本机在教室网段的 IP。")
            return None

        if self._deploy_server is None:
            srv = fileserver.FileServer()
            for name in tasks.DEPLOY_FILES:
                srv.add(os.path.join(src, name))
            srv.add(tasks.deploy_script_path())
            srv.start(host_ip)
            self._deploy_server = srv
            self.log("部署服务已启动：http://%s:%d/（包源 %s）" % (host_ip, srv.port, src))
            self.log("若学生机连不上，请放行本机 Windows 防火墙的 TCP %d 与 HTTP 端口"
                     % cbnet.DEFAULT_PORT, "warn")
        return host_ip, self._deploy_server.port

    def _host_port(self, ip):
        """取扫描结果里该主机的极域端口"""
        item = self._tree_item_by_ip(ip)
        if not item:
            return None
        try:
            return int(self.tree.set(item, "port") or 0) or None
        except ValueError:
            return None

    def do_deploy(self):
        ips = self._require()
        if not ips:
            return
        info = self._ensure_deploy_server(ips)
        if not info:
            return
        host_ip, http_port = info
        cmd = tasks.deploy_agent(host_ip, http_port)
        ports = {ip: self._host_port(ip) for ip in ips}
        self.log("开始部署 %d 台（下载源 %s:%d）" % (len(ips), host_ip, http_port))
        self._run(cmd, "部署受控端", confirm=True, ports=ports)

    def _send_agent_ctl(self, action, title):
        """向选中且在线受控机下发直连控制命令（agent_ctl）"""
        ips = self._target_agents()
        if not ips:
            return 0
        payload = {"type": "agent_ctl", "action": action}
        n = 0
        for ip in ips:
            if self.cb.send_ip(ip, payload):
                n += 1
        if n:
            self.log("%s 已下发 %d 台" % (title, n), "success")
        else:
            self.log("%s 下发失败（受控端连接不可用）" % title, "error")
        return n

    def do_toggle_agent(self):
        """注入/分离：选中在线受控机后点击，按各机当前状态取反
        （已注入 -> 分离极域，未注入 -> 重新注入；两种状态都保持与 ClassKit 的连接）"""
        sel = self.selected()
        if not sel:
            messagebox.showwarning("未选择目标",
                                   "请先在左侧表格中选择在线受控机（已注入=蓝色，未注入=琥珀色）。")
            return
        target = [ip for ip in sel
                  if ip not in self._local_ips and self.cb.is_online(ip)]
        skipped = [ip for ip in sel if ip not in target]
        if not target:
            if any(ip in self._local_ips for ip in sel):
                messagebox.showinfo("本机不执行",
                                    "选中的是本机。本机不做任何控制类操作，"
                                    "只支持「消息」页发送课堂消息。")
            else:
                messagebox.showwarning("无可操作目标",
                                       "请选择至少一台在线的受控机（已注入=蓝色，未注入=琥珀色）。")
            return
        agents = {a.get("ip"): a for a in self.cb.agents()}
        to_stop, to_start = [], []
        for ip in target:
            a = agents.get(ip)
            if a is not None and a.get("hook_ok"):
                to_stop.append(ip)
            else:
                to_start.append(ip)
        n_stop = n_start = 0
        for ip in to_stop:
            if self.cb.send_ip(ip, {"type": "agent_ctl", "action": "stop"}):
                n_stop += 1
        for ip in to_start:
            if self.cb.send_ip(ip, {"type": "agent_ctl", "action": "start"}):
                n_start += 1
        if n_stop + n_start:
            self.log("注入/分离 已下发：分离 %d 台，注入 %d 台" % (n_stop, n_start), "success")
        else:
            self.log("注入/分离 下发失败（受控端连接不可用）", "error")
        if to_stop:
            self.log("  分离：%s" % "、".join(to_stop), "info")
        if to_start:
            self.log("  注入：%s" % "、".join(to_start), "info")
        if skipped:
            self.log("  跳过 %d 台（本机或未上线/未部署）：%s"
                     % (len(skipped), "、".join(skipped)), "warn")

    def do_uninstall_agent(self):
        if not messagebox.askyesno(
                "二次确认",
                "将卸载选中在线受控机：\n"
                "分离极域 Hook 并删除受控端本体，卸载后显示为「未部署」，\n"
                "需重新部署才能再次受控。\n\n确定继续？"):
            return
        self._send_agent_ctl("uninstall", "卸载受控端")

    # ---- 策略与广播窗下发 ----
    def _target_agents(self):
        """选中且在线受控机的 IP 列表（本机始终排除）"""
        ips = [ip for ip in self.selected()
               if ip not in self._local_ips and self.cb.is_online(ip)]
        if not ips:
            sel = self.selected()
            if any(ip in self._local_ips for ip in sel):
                messagebox.showinfo("本机不执行",
                                    "选中的是本机。本机不做任何控制类操作，"
                                    "只支持「消息」页发送课堂消息。")
            else:
                messagebox.showwarning("无可操作目标",
                                       "请选择至少一台在线的受控机（已注入=蓝色，未注入=琥珀色）。")
        return ips

    def _policy_values(self):
        mode = self.pol_exec.get()
        block_exec = {"全部放行": 0, "全部阻止": 1, "逐个询问": 2}.get(mode, 2)
        vals = {}
        for key, sw in self._pol_sw.items():
            vals[key] = 1 if sw.get() else 0
        vals["block_exec"] = block_exec
        vals["ask_exec"] = vals.get("ask_exec", 1)
        return vals

    def do_policy_apply(self):
        ips = self._target_agents()
        if not ips:
            return
        payload = {"type": "policy_set"}
        payload.update(self._policy_values())
        n = 0
        for ip in ips:
            if self.cb.send_ip(ip, payload):
                n += 1
        self.log("策略已下发 %d 台：%s" % (n, payload), "success")

    def do_gb(self, mode):
        ips = self._target_agents()
        if not ips:
            return
        payload = {"type": "gb_set", "mode": mode}
        if mode == "fullscreen" and self._pol_sw["gb_lock"].get():
            payload["lock"] = 1
        n = 0
        for ip in ips:
            if self.cb.send_ip(ip, payload):
                n += 1
        self.log("广播窗命令 %s 已下发 %d 台" % (mode, n), "info")
        self.gb_status.configure(text="广播窗状态：已请求 %s，等待回传…" % mode)

    def do_gb_unlock(self):
        ips = self._target_agents()
        if not ips:
            return
        self._pol_sw["gb_lock"].deselect()
        n = 0
        for ip in ips:
            if self.cb.send_ip(ip, {"type": "gb_set", "mode": "query", "lock": 0}):
                n += 1
        self.log("已解除广播窗锁定 %d 台" % n, "success")
        self.gb_status.configure(text="广播窗状态：已解除锁定")

    def _refresh_ctrl_status(self):
        n = self.cb.online_count() if self.cb else 0
        if not self._cb_ok:
            self.ctrl_status.configure(text="服务启动失败（端口 47500）", text_color="#EF5350")
        else:
            port = self.cb.bound_port or 47500
            self.ctrl_status.configure(text="监听 :%d   在线 %d 台" % (port, n),
                                       text_color="#7ED48B" if n else "gray60")

    def _tree_item_by_ip(self, ip):
        for item in self.tree.get_children():
            if self.tree.set(item, "ip") == ip:
                return item
        return None

    def _on_cb(self, kind, data):
        """受控端服务事件（来自 cbnet 线程，已汇入主线程）"""
        if kind == "log":
            self.log(data[0], data[1] if len(data) > 1 else "info")
        elif kind == "hello":
            self._ctrl_hello(data)
        elif kind == "offline":
            self._ctrl_offline(data)
        elif kind == "hook_state":
            self._ctrl_hook_state(data)
        elif kind == "bye":
            self._ctrl_bye(data)
        elif kind == "exec_result":
            self._on_exec_result(data)
        elif kind == "exec_chunk":
            self._on_exec_chunk(data)
        elif kind == "notify":
            self.log("拦截上报 %s@%s：%s" % (
                data.get("hostname") or "?", data.get("agent_id") or "?", data.get("text", "")), "warn")
        elif kind == "gb_state":
            found = data.get("found")
            state = "全屏" if data.get("fullscreen") else "窗口"
            lock = "已锁定" if data.get("lock") else "未锁定"
            hook = "Hook 已注入" if data.get("hook_ready") else "Hook 未注入"
            if found:
                text = "广播窗状态：%s / %s（%s）" % (state, lock, hook)
            else:
                text = "广播窗状态：未检测到广播窗口（%s）" % hook
            self.gb_status.configure(text=text)
            self.log("%s：%s" % (data.get("ip") or data.get("hostname") or "?", text), "info")
        else:
            self.log("受控端事件：%s %s" % (kind, data), "debug")

    def _ctrl_hello(self, data):
        ip = data.get("ip") or ""
        is_local = ip in self._local_ips
        kind = "本机" if is_local else "受控"
        injected = bool(data.get("hook_ok"))
        state_text = "已注入" if injected else "未注入"
        if is_local:
            tag = ("local",)
        else:
            tag = ("buddy",) if injected else ("buddyidle",)
        item = self._tree_item_by_ip(ip)
        if item is None:
            values = (ip, data.get("hostname", ""), "", "", kind, state_text)
            self._insert_host(values, tag, is_local)
        else:
            if not self.tree.set(item, "name"):
                self.tree.set(item, "name", data.get("hostname", ""))
            self.tree.set(item, "kind", kind)
            self.tree.set(item, "ctrl", state_text)
            self.tree.item(item, tags=tag)
        self.log("受控机上线：%s（%s@%s，%s）" % (
            ip, data.get("user", ""), data.get("hostname", ""), state_text), "success")
        if is_local:
            self.log("注意：本机已连接受控服务，但本机不执行任何控制类操作", "warn")
        self._refresh_ctrl_status()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _ctrl_offline(self, data):
        ip = data.get("ip") or ""
        item = self._tree_item_by_ip(ip)
        if item is not None:
            self.tree.set(item, "ctrl", "未部署")
            if ip in self._local_ips:
                tag = ("local",)
            elif self.tree.set(item, "port"):
                tag = ("jiyu",)
            else:
                tag = ()
            self.tree.item(item, tags=tag)
        if ip == getattr(self, "_term_ip", ""):
            self._term_busy = False
            self._term_seq = 0
            self._term_decoders = {}
        self.log("受控机离线：%s（%s）" % (ip, data.get("hostname", "")), "warn")
        self._refresh_ctrl_status()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _ctrl_hook_state(self, data):
        ip = data.get("ip") or ""
        injected = bool(data.get("injected"))
        item = self._tree_item_by_ip(ip)
        if item is not None:
            self.tree.set(item, "ctrl", "已注入" if injected else "未注入")
            if ip in self._local_ips:
                tag = ("local",)
            else:
                tag = ("buddy",) if injected else ("buddyidle",)
            self.tree.item(item, tags=tag)
        else:
            # 行可能被“清空”删掉：按在线快照把行补回来
            self._sync_online_agents()
        self.log("受控端状态 %s：%s" % (
            data.get("hostname") or ip,
            "已注入（反控制生效）" if injected else "未注入（已与极域分离，连接保持）"),
            "success" if injected else "warn")
        self._refresh_ctrl_status()
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _ctrl_bye(self, data):
        ip = data.get("ip") or ""
        if data.get("reason") != "uninstall":
            return
        item = self._tree_item_by_ip(ip)
        if item is not None:
            self.tree.set(item, "ctrl", "未部署")
            if ip in self._local_ips:
                tag = ("local",)
            elif self.tree.set(item, "port"):
                tag = ("jiyu",)
            else:
                tag = ()
            self.tree.item(item, tags=tag)
        if ip == getattr(self, "_term_ip", ""):
            self._term_busy = False
            self._term_seq = 0
            self._term_decoders = {}
        self.log("受控端已卸载：%s（已分离极域并删除本体）"
                 % (data.get("hostname") or ip), "success")
        if hasattr(self, "ct_single"):
            self._update_ctrl_cmd_mode()

    def _on_exec_chunk(self, data):
        """单台终端的实时输出片段（base64 + 目标代码页，增量解码）"""
        seq = data.get("seq")
        if seq != getattr(self, "_term_seq", 0):
            return
        try:
            raw = base64.b64decode(data.get("data") or "")
        except Exception:
            return
        if not raw:
            return
        stream = data.get("stream") or "out"
        dec = self._term_decoders.get(stream)
        if dec is None:
            enc = "utf-8"
            try:
                cp = int(data.get("cp") or 0)
                if cp > 0:
                    enc = "cp%d" % cp
                codecs.lookup(enc)
            except Exception:
                enc = "utf-8"
            try:
                dec = codecs.getincrementaldecoder(enc)(errors="replace")
            except Exception:
                dec = codecs.getincrementaldecoder("utf-8")(errors="replace")
            self._term_decoders[stream] = dec
        try:
            text = dec.decode(raw)
        except Exception:
            text = raw.decode("utf-8", "replace")
        if text:
            self._append_terminal(text)

    def _on_exec_result(self, data):
        host = data.get("hostname") or data.get("ip") or "?"
        seq = data.get("seq")
        exit_code = data.get("exit")
        info = self._pending_exec.pop(seq, None)
        if seq == getattr(self, "_term_seq", 0):
            # 单台终端：兼容旧版 Agent（非流式结果一次性到达）
            if not data.get("streamed"):
                out = data.get("out") or ""
                err = data.get("err") or ""
                if out:
                    self._append_terminal(out.rstrip("\r\n") + "\n")
                if err:
                    self._append_terminal(err.rstrip("\r\n") + "\n")
            # 冲刷解码器，结束标记并恢复输入
            for dec in list(getattr(self, "_term_decoders", {}).values()):
                try:
                    rest = dec.decode(b"", final=True)
                    if rest:
                        self._append_terminal(rest)
                except Exception:
                    pass
            self._term_decoders = {}
            try:
                cur = self.term_out.get("1.0", "end-1c")
            except Exception:
                cur = ""
            if cur and not cur.endswith("\n"):
                self._append_terminal("\n")
            if exit_code not in (0, None):
                self._append_terminal("[退出码 %s]\n" % exit_code)
            self._append_terminal("\n")
            self._term_busy = False
            self._term_seq = 0
            try:
                self.term_in.configure(state="normal")
                self.term_in.focus_set()
            except Exception:
                pass
            self.log("受控命令完成 %s：exit=%s" % (host, exit_code), "info")
            return
        if data.get("streamed"):
            return
        # 多台模式：只记录完成日志，不用回传
        if info:
            self.log("受控命令完成 %s：exit=%s" % (host, exit_code), "info")

    # ---------------------------------------------------------------- 收尾
    def destroy(self):
        self.stop_share()
        if self._deploy_server:
            self._deploy_server.stop()
            self._deploy_server = None
        self.cb.stop()
        super().destroy()


if __name__ == "__main__":
    # 自检用：ClassKit.exe --check-payload <输出文件>
    # 打印部署包实际来源与三个文件状态（窗口版无控制台，故写入文件）
    if "--check-payload" in sys.argv:
        i = sys.argv.index("--check-payload")
        out = sys.argv[i + 1] if i + 1 < len(sys.argv) else ""
        src = payload_dir()
        lines = ["payload_dir=%s" % src]
        for name in DEPLOY_FILES:
            path = os.path.join(src, name)
            exists = os.path.exists(path)
            lines.append("%s=%s" % (name, "OK" if exists else "MISSING"))
            if exists:
                lines.append("  size=%d" % os.path.getsize(path))
        text = "\n".join(lines)
        if out:
            with open(out, "w", encoding="utf-8") as f:
                f.write(text + "\n")
        sys.exit(0)

    _ensure_admin()
    App().mainloop()
