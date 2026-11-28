"""ClassKit —— 极域课堂终端工具箱（开源版）

界面分三块：左侧主机表格（支持 Ctrl/Shift 多选）、右侧分页操作、底部日志。
所有动作都通过极域学生端的 DMOC 命令通道下发，协议细节见 protocol.py。

作者：烧饼块
GitHub：https://github.com/ShaoBingkuai/jiyuclasskit
"""

import datetime
import os
import queue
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

TITLE = "ClassKit 课堂终端工具箱"
VERSION = "1.0"
AUTHOR = "烧饼块"
GITHUB = "https://github.com/ShaoBingkuai/jiyuclasskit"


def ip_key(ip):
    """IP 排序键：按数值比较（192.168.1.9 < 192.168.1.100），非法值排最后"""
    try:
        parts = tuple(int(p) for p in (ip or "").split("."))
        return parts + (0,) * (4 - len(parts)) if len(parts) <= 4 else (999, 999, 999, 999)
    except ValueError:
        return (999, 999, 999, 999)


def local_ip_for(targets):
    """挑一个和目标机同网段的本机 IP。

    机器上可能装了 VPN/虚拟网卡，默认路由网卡不一定是教室网卡，
    按默认路由取 IP 会把文件下载地址指到目标机访问不到的地址上。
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


def _asset(name):
    """资源路径：源码运行取脚本目录，打包后取 PyInstaller 解压目录"""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    path = os.path.join(base, name)
    return path if os.path.exists(path) else ""


def _apply_icon(window):
    """给窗口设置 title bar 图标（找不到资源就忽略）"""
    path = _asset("icon.ico")
    if not path:
        return
    try:
        window.iconbitmap(path)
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
        self._local_ips = discovery.local_ips()   # 本机不执行控制类操作
        self._tree_font_size = 10                 # 表格基准字号（最小值）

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

        self.target_label = ctk.CTkLabel(head, text="已选 0 台", text_color="#4FC3F7",
                                        font=ctk.CTkFont(size=13, weight="bold"))
        self.target_label.grid(row=0, column=2, rowspan=2, padx=14)

        self.port_label = ctk.CTkLabel(head, text="--", text_color="gray60",
                                       font=ctk.CTkFont(size=11))
        self.port_label.grid(row=1, column=1, sticky="e", padx=6)

        ctk.CTkButton(head, text="关于", width=72,
                      command=self._open_about
                      ).grid(row=0, column=3, rowspan=2, padx=(6, 14))

    def _build_hosts(self):
        box = ctk.CTkFrame(self)
        box.grid(row=1, column=0, sticky="nsew", padx=(8, 4), pady=6)
        box.grid_columnconfigure(0, weight=1)
        box.grid_rowconfigure(2, weight=1)

        bar = ctk.CTkFrame(box, fg_color="transparent")
        bar.grid(row=0, column=0, sticky="ew", padx=8, pady=(8, 2))
        bar.grid_columnconfigure(1, weight=1)
        ctk.CTkLabel(bar, text="网段").grid(row=0, column=0, padx=(2, 4))
        self.subnet = ctk.CTkEntry(bar, placeholder_text="192.168.1.0/24")
        self.subnet.grid(row=0, column=1, sticky="ew", padx=4)
        self.btn_scan = ctk.CTkButton(bar, text="扫描", width=64, command=self.start_scan)
        self.btn_scan.grid(row=0, column=2, padx=2)
        self.btn_stop = ctk.CTkButton(bar, text="停止", width=52, fg_color="#B71C1C",
                                      hover_color="#7F1010", command=self.stop_scan)
        self.btn_stop.grid(row=0, column=3, padx=(2, 0))

        self.status = ctk.CTkLabel(box, text="就绪（表格内按住 Ctrl 滚轮可缩放）",
                                   anchor="w", text_color="gray60")
        self.status.grid(row=1, column=0, sticky="ew", padx=12, pady=(2, 2))

        table_wrap = ctk.CTkFrame(box, fg_color="transparent")
        table_wrap.grid(row=2, column=0, sticky="nsew", padx=8, pady=2)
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

        cols = ("ip", "name", "rtt", "kind")
        self.tree = ttk.Treeview(table_wrap, columns=cols, show="headings",
                                 selectmode="extended", style="CK.Treeview")
        self._tree_col_base = {}
        for key, text, width, anchor in (
                ("ip", "IP 地址", 130, "w"), ("name", "主机名", 150, "w"),
                ("rtt", "延迟", 64, "center"), ("kind", "类型", 70, "center")):
            self.tree.heading(key, text=text, command=lambda c=key: self._sort(c))
            self.tree.column(key, width=width, anchor=anchor, stretch=(key in ("name",)))
            self._tree_col_base[key] = width
        self.tree.tag_configure("local", foreground="#E0A03A")   # 本机：只允许发消息
        self.tree.grid(row=0, column=0, sticky="nsew")
        sb = ttk.Scrollbar(table_wrap, orient="vertical", command=self.tree.yview)
        sb.grid(row=0, column=1, sticky="ns")
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.bind("<<TreeviewSelect>>", lambda e: self._refresh_count())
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
        tools.grid(row=3, column=0, sticky="ew", padx=8, pady=(2, 8))
        for i in range(3):
            tools.grid_columnconfigure(i, weight=1)
        ctk.CTkButton(tools, text="全选", command=self._select_all
                      ).grid(row=0, column=0, padx=3, sticky="ew")
        ctk.CTkButton(tools, text="反选", command=self._invert
                      ).grid(row=0, column=1, padx=3, sticky="ew")
        ctk.CTkButton(tools, text="清空", fg_color="#4a4a4a", hover_color="#3a3a3a",
                      command=self._clear).grid(row=0, column=2, padx=3, sticky="ew")

    def _build_actions(self):
        right = ctk.CTkFrame(self)
        right.grid(row=1, column=1, sticky="nsew", padx=(4, 8), pady=6)
        right.grid_columnconfigure(0, weight=1)
        right.grid_rowconfigure(1, weight=1)

        cfg = ctk.CTkFrame(right, fg_color="transparent")
        cfg.grid(row=0, column=0, sticky="ew", padx=10, pady=(8, 2))
        for i in range(6):
            cfg.grid_columnconfigure(i, weight=1)
        ctk.CTkLabel(cfg, text="端口").grid(row=0, column=0, sticky="w")
        self.port = ctk.CTkEntry(cfg)
        self.port.insert(0, str(discovery.DEFAULT_PORT))
        self.port.grid(row=0, column=1, sticky="ew", padx=3)
        ctk.CTkLabel(cfg, text="重试").grid(row=0, column=2, sticky="w", padx=(8, 0))
        self.retry = ctk.CTkEntry(cfg, width=50)
        self.retry.insert(0, "1")
        self.retry.grid(row=0, column=3, sticky="ew", padx=3)
        ctk.CTkLabel(cfg, text="间隔").grid(row=0, column=4, sticky="w", padx=(8, 0))
        self.gap = ctk.CTkEntry(cfg, width=50)
        self.gap.insert(0, "1")
        self.gap.grid(row=0, column=5, sticky="ew", padx=3)

        self.tabview = ctk.CTkTabview(right)
        self.tabview.grid(row=1, column=0, sticky="nsew", padx=8, pady=(2, 8))
        for name in ("消息", "命令", "系统", "网页", "文件", "高级"):
            self.tabview.add(name)
            self.tabview.tab(name).grid_columnconfigure(0, weight=1)

        self._tab_message()
        self._tab_command()
        self._tab_system()
        self._tab_web()
        self._tab_file()
        self._tab_advanced()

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
        ctk.CTkLabel(tab, text="整条命令最多 %d 字符（单包 UDP 上限）"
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

    def _tab_web(self):
        tab = self.tabview.tab("网页")
        ctk.CTkLabel(tab, text="在目标机默认浏览器中打开网址", text_color="gray60"
                     ).pack(anchor="w", padx=8, pady=(8, 2))
        self.url = ctk.CTkEntry(tab, placeholder_text="https://example.com")
        self.url.pack(fill="x", padx=8, pady=4)
        self.kiosk = ctk.CTkCheckBox(tab, text="全屏显示（Edge kiosk）")
        self.kiosk.pack(anchor="w", padx=10, pady=(0, 4))
        ctk.CTkButton(tab, text="打开网页", fg_color="#00838F", hover_color="#006064", height=34,
                      command=self.do_open_url).pack(fill="x", padx=8, pady=4)
        ctk.CTkLabel(tab, text="也可以填写本机路径来打开程序", text_color="gray60",
                     font=ctk.CTkFont(size=11)).pack(anchor="w", padx=8, pady=(10, 2))
        self.app_path = ctk.CTkEntry(tab, placeholder_text="C:\\Windows\\notepad.exe")
        self.app_path.pack(fill="x", padx=8, pady=4)
        ctk.CTkButton(tab, text="打开程序", fg_color="#546E7A", hover_color="#37474F", height=30,
                      command=self.do_open_app).pack(fill="x", padx=8, pady=(0, 8))

    def _tab_file(self):
        tab = self.tabview.tab("文件")
        self.file_label = ctk.CTkLabel(tab, text="未选择文件", anchor="w", text_color="gray60")
        self.file_label.pack(fill="x", padx=8, pady=(10, 2))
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
        ctk.CTkButton(tab, text="发送到目标机桌面", fg_color="#2E7D32", hover_color="#1B5E20",
                      height=36, command=self.do_send_file).pack(fill="x", padx=8, pady=6)
        ctk.CTkLabel(tab, text="通过本机临时 HTTP 服务下发，目标机用 PowerShell 下载，\n"
                              "发送期间请保持窗口开启。", text_color="gray60",
                     font=ctk.CTkFont(size=11), justify="left").pack(anchor="w", padx=10)

    def _tab_advanced(self):
        tab = self.tabview.tab("高级")
        ctk.CTkLabel(tab, text="脱离极域控制（发给目标机执行）", text_color="gray60"
                     ).pack(anchor="w", padx=8, pady=(10, 2))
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

    def _open_about(self):
        AboutDialog(self)

    # ---------------------------------------------------------------- 日志
    def log(self, text, level="info"):
        self._q.put(("log", (text, level)))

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
                elif kind == "share":
                    self.share_label.configure(text=payload)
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
            self.after(0, lambda: self.subnet.insert(0, "%s/%s" % (ip, plen)))
            self.after(0, lambda: self.port_label.configure(text="本机 %s" % ip))
        elif note:
            self._q.put(("log", (note, "warn")))

    def start_scan(self):
        if self._scanning:
            return
        hosts, note = discovery.parse_spec(self.subnet.get())
        if note and not hosts:
            self.status.configure(text=note)
            return
        self._clear()
        self._stop = False
        self._scanning = True
        self.btn_scan.configure(state="disabled")
        self.status.configure(text=note or "开始扫描...")
        threading.Thread(target=self._scan_worker, args=(hosts,), daemon=True).start()

    def _scan_worker(self, hosts):
        try:
            discovery.scan(hosts,
                           on_host=lambda ip, name, rtt:
                           self._q.put(("host", (ip, name, rtt))),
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

    def _add_host(self, ip, name, rtt):
        is_local = ip in self._local_ips
        values = (ip, name or "", ("%dms" % rtt) if rtt else "", "本机" if is_local else "")
        tags = ("local",) if is_local else ()
        self._insert_host(values, tags, is_local)
        self._refresh_count()

    def _clear(self):
        for item in self.tree.get_children():
            self.tree.delete(item)
        self._refresh_count()

    def _select_all(self):
        self.tree.selection_set(self.tree.get_children())

    def _invert(self):
        current = set(self.tree.selection())
        self.tree.selection_set([i for i in self.tree.get_children() if i not in current])

    def _sort(self, column):
        rows = [(self.tree.set(i, column), i) for i in self.tree.get_children()]

        def key(pair):
            v, item = pair
            if column == "ip":
                local = "local" in self.tree.item(item, "tags")
                return (0 if local else 1, ip_key(v))
            if column == "rtt":
                return int(v.replace("ms", "") or 0)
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
                "其余功能一律不对本机执行。" % "、".join(local))
            return rest or None
        return ips

    def _run(self, command, title, confirm=False):
        ips = self._require()
        if not ips:
            return
        if len(command) > protocol.EXEC_CMD_MAX:
            packet = protocol.build_execute(ips[0], command)
            messagebox.showerror(
                "命令过长",
                "『%s』长度 %d 字符，超过单包上限 %d 字符。\n\n"
                "当前报文 %d 字节（上限 %d 字节），超过会被极域截断，目标机不会有任何反应。\n\n"
                "请缩短命令、路径或文件名后重试。"
                % (title, len(command), protocol.EXEC_CMD_MAX,
                   len(packet), protocol.MAX_UDP_PAYLOAD))
            return
        if confirm:
            text = "将向 %d 台主机执行『%s』：\n%s\n\n确定继续？" % (
                len(ips), title, "\n".join(ips[:12]))
            if not messagebox.askyesno("二次确认", text):
                return
        try:
            port = int(self.port.get())
        except Exception:
            port = discovery.DEFAULT_PORT
        try:
            retry = max(1, int(self.retry.get()))
        except Exception:
            retry = 1
        try:
            gap = max(0.2, float(self.gap.get()))
        except Exception:
            gap = 1.0
        threading.Thread(target=self._sender,
                         args=(ips, port, retry, gap, command, title), daemon=True).start()

    def _sender(self, ips, port, retry, gap, command, title):
        sent = 0
        for ip in ips:
            try:
                packet = protocol.build_execute(ip, command)
            except Exception as e:
                self.log("%s 组包失败 %s：%s" % (title, ip, e), "error")
                continue
            for i in range(retry):
                if discovery.send(packet, ip, port):
                    sent += 1
                else:
                    self.log("发送失败 %s" % ip, "error")
                if i + 1 < retry:
                    threading.Event().wait(gap)
            self.log("%s -> %s:%d（报文 %d 字节）" % (title, ip, port, len(packet)))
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
            port = int(self.port.get())
        except Exception:
            port = discovery.DEFAULT_PORT
        threading.Thread(target=self._send_message, args=(ips, port, text), daemon=True).start()

    def _send_message(self, ips, port, text):
        for ip in ips:
            try:
                packet = protocol.build_message(ip, text)
            except Exception as e:
                self.log("消息组包失败：%s" % e, "error")
                continue
            discovery.send(packet, ip, port)
            self.log("消息 -> %s（报文 %d 字节）" % (ip, len(packet)))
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

    def do_send_file(self):
        if not self._server_file:
            messagebox.showwarning("未选择文件", "请先选择要发送的文件。")
            return
        ips = self._require()
        if not ips:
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
        command = tasks.download(url, name)
        self._run(command, "发送文件")

    # ---------------------------------------------------------------- 收尾
    def destroy(self):
        self.stop_share()
        super().destroy()


if __name__ == "__main__":
    App().mainloop()
