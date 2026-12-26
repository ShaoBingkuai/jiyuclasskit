/* hooks.c - API hook 实现
 *
 * 拦截点参考 JiYuTrainer 的实现思路（窗口全屏拦截、低级键鼠钩子接管、
 * 截屏编码拦截），代码为 ClassBuddy 自己的原创实现。
 *
 * 关键前提：本 DLL 只注入进 StudentMain.exe，因此这里的所有调用
 * 都来自极域进程，不需要额外判断来源。ClassKit 的指令走 Agent 直连，
 * 根本不经过这里，天然不会被拦。
 */
#include "hooks.h"
#include "hookengine.h"
#include "cbctx.h"
#define WIN32_LEAN_AND_MEAN
#include <tlhelp32.h>
#include <dwmapi.h>
#include <stdio.h>
#include <string.h>

/* ---------------- hook 上下文 ---------------- */
static CbHook h_SetWindowPos;
static CbHook h_MoveWindow;
static CbHook h_DeferWindowPos;
static CbHook h_SetForegroundWindow;
static CbHook h_SetWindowLongA;
static CbHook h_SetWindowLongW;
static CbHook h_SetClassLongA;
static CbHook h_SetClassLongW;
static CbHook h_BringWindowToTop;
static CbHook h_CreateProcessW;
static CbHook h_CreateProcessA;
static CbHook h_WinExec;
static CbHook h_ExitWindowsEx;
static CbHook h_TerminateProcess;
static CbHook h_PostMessageW;
static CbHook h_SendMessageW;
static CbHook h_GetForegroundWindow;
static CbHook h_CreateFileW;
static CbHook h_CreateFileA;
static CbHook h_FilterConnect;
static CbHook h_SendInput;
static CbHook h_mouse_event;
static CbHook h_GetDesktopWindow;
static CbHook h_GetWindowDC;
static CbHook h_CreateDCW;
static CbHook h_EncodeJPEG;
static CbHook h_DwmEnableComposition;
static CbHook h_SetWindowsHookExA;
static CbHook h_CallNextHookEx;
static CbHook h_UnhookWindowsHookEx;

static int g_installed = 0;
static HWND g_fake_desktop = NULL;
static HWND g_real_desktop = NULL;
static HMODULE g_self = NULL;

/* 我们自己调整窗口时置 1，绕过全屏拦截（按线程隔离，避免误放行极域其它线程的调用） */
static DWORD g_bypass_tls = TLS_OUT_OF_INDEXES;
/* 是否允许广播窗进入全屏（ClassKit 远程切换 / 学生手动选择） */
static volatile LONG g_allow_full = 0;

/* ---------------- 工具 ---------------- */
static int contains_i(const wchar_t *s, const wchar_t *sub) {
    if (!s || !sub) return 0;
    size_t n = wcslen(sub);
    if (!n) return 0;
    for (const wchar_t *p = s; *p; p++) {
        if (_wcsnicmp(p, sub, n) == 0) return 1;
    }
    return 0;
}

static int contains_a(const char *s, const char *sub) {
    if (!s || !sub) return 0;
    size_t n = strlen(sub);
    if (!n) return 0;
    for (const char *p = s; *p; p++) {
        if (_strnicmp(p, sub, n) == 0) return 1;
    }
    return 0;
}

/* 这些进程/程序属于系统或极域自身正常组件，一律放行 */
static int is_whitelisted(const wchar_t *s) {
    if (!s) return 0;
    static const wchar_t *wl[] = {
        L"explorer", L"ctfmon", L"ime", L"tabtip", L"sogouinput",
        L"baidupinyin", L"classbuddy", L"cbloader", L"rundll32",
        L"conhost", L"CB_MARK",
    };
    for (int i = 0; i < (int)(sizeof(wl) / sizeof(wl[0])); i++) {
        if (contains_i(s, wl[i])) return 1;
    }
    return 0;
}

static int is_whitelisted_a(const char *s) {
    if (!s) return 0;
    static const char *wl[] = {
        "explorer", "ctfmon", "ime", "tabtip", "sogouinput",
        "baidupinyin", "classbuddy", "cbloader", "rundll32",
        "conhost", "CB_MARK",
    };
    for (int i = 0; i < (int)(sizeof(wl) / sizeof(wl[0])); i++) {
        if (contains_a(s, wl[i])) return 1;
    }
    return 0;
}

/* 带 CB_MARK 的命令 = 我们自己的部署/修复通道，必须放行 */
static int has_mark(const wchar_t *s) {
    return s && (contains_i(s, L"CB_MARK") || contains_i(s, L"cb_mark"));
}

static int has_mark_a(const char *s) {
    return s && (contains_a(s, "CB_MARK") || contains_a(s, "cb_mark"));
}

static void wide_to_u8(const wchar_t *w, char *out, int outlen) {
    out[0] = 0;
    if (!w) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, outlen, NULL, NULL);
}

/* 极域自身组件：StudentMain 同目录下的程序 / 常见组件名。
 * 这些是极域内部启动，不是老师下发的命令，必须放行，否则会把极域自己拦死。 */
static int is_jiyu_component(const wchar_t *path) {
    if (!path || !path[0]) return 0;
    static const wchar_t *names[] = {
        L"studentmain", L"topmain", L"mythware", L"jiyu", L"classroom",
    };
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        if (contains_i(path, names[i])) return 1;
    }
    wchar_t self[MAX_PATH] = {0};
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) return 0;
    wchar_t *slash = wcsrchr(self, L'\\');
    if (!slash) return 0;
    *slash = 0;
    size_t n = wcslen(self);
    return n > 2 && _wcsnicmp(path, self, n) == 0 &&
           (path[n] == L'\\' || path[n] == L'/');
}

static int is_jiyu_component_a(const char *path) {
    if (!path || !path[0]) return 0;
    static const char *names[] = {
        "studentmain", "topmain", "mythware", "jiyu", "classroom",
    };
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        if (contains_a(path, names[i])) return 1;
    }
    char self[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(NULL, self, MAX_PATH);
    if (!n) return 0;
    char *slash = strrchr(self, '\\');
    if (!slash) return 0;
    *slash = 0;
    size_t l = strlen(self);
    return l > 2 && _strnicmp(path, self, l) == 0 &&
           (path[l] == '\\' || path[l] == '/');
}

/* 白名单只应作用于“要启动的可执行文件”，不能匹配整条命令行，
 * 否则 cmd /c del explorer.txt 会因为含 explorer 被误放行。 */
static int exe_in_whitelist(const wchar_t *app, const wchar_t *cmdline) {
    const wchar_t *src = (app && app[0]) ? app : cmdline;
    if (!src) return 0;
    wchar_t buf[300];
    int i = 0;
    if (src[0] == L'"') {
        const wchar_t *p = src + 1;
        while (*p && *p != L'"' && i < 299) buf[i++] = *p++;
    } else {
        const wchar_t *p = src;
        while (*p && *p != L' ' && *p != L'\t' && i < 299) buf[i++] = *p++;
    }
    buf[i] = 0;
    return is_whitelisted(buf) || is_jiyu_component(buf);
}

static int exe_in_whitelist_a(const char *app, const char *cmdline) {
    const char *src = (app && app[0]) ? app : cmdline;
    if (!src) return 0;
    char buf[300];
    int i = 0;
    if (src[0] == '"') {
        const char *p = src + 1;
        while (*p && *p != '"' && i < 299) buf[i++] = *p++;
    } else {
        const char *p = src;
        while (*p && *p != ' ' && *p != '\t' && i < 299) buf[i++] = *p++;
    }
    buf[i] = 0;
    return is_whitelisted_a(buf) || is_jiyu_component_a(buf);
}

/* ---------------- 进程启动拦截 ---------------- */
static int decide_exec_u8(const wchar_t *app, const wchar_t *cmdline) {
    CbPolicy pol = cb_policy();
    if (has_mark(app) || has_mark(cmdline)) return 1;
    if (exe_in_whitelist(app, cmdline)) return 1;

    char app_u8[512] = "", cmd_u8[1024] = "";
    wide_to_u8(app, app_u8, sizeof(app_u8));
    wide_to_u8(cmdline, cmd_u8, sizeof(cmd_u8));

    if (contains_i(app, L"shutdown") || contains_i(cmdline, L"shutdown")) {
        if (!pol.block_power) return 1;
        return cb_prompt("power", "教师端试图关闭或重启本机");
    }
    if (pol.block_exec == 0) return 1;
    if (pol.block_exec == 1) {
        cb_notify("已阻止教师端启动程序");
        return 0;
    }
    char text[1200];
    _snprintf(text, sizeof(text), "教师端试图运行：%s",
              (app_u8[0] ? app_u8 : cmd_u8));
    int allow = cb_prompt("exec", text);
    if (!allow) cb_notify("已拒绝教师端启动程序");
    return allow;
}

typedef BOOL(WINAPI *PfnCreateProcessW)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES,
                                        LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID,
                                        LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);

static BOOL WINAPI hk_CreateProcessW(LPCWSTR app, LPWSTR cmdline,
                                     LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta,
                                     BOOL inherit, DWORD flags, LPVOID env,
                                     LPCWSTR cwd, LPSTARTUPINFOW si,
                                     LPPROCESS_INFORMATION pi) {
    PfnCreateProcessW real = (PfnCreateProcessW)h_CreateProcessW.trampoline;
    if (!decide_exec_u8(app, cmdline)) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
}

typedef BOOL(WINAPI *PfnCreateProcessA)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES,
                                        LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID,
                                        LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);

static BOOL WINAPI hk_CreateProcessA(LPCSTR app, LPSTR cmdline,
                                     LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta,
                                     BOOL inherit, DWORD flags, LPVOID env,
                                     LPCSTR cwd, LPSTARTUPINFOA si,
                                     LPPROCESS_INFORMATION pi) {
    PfnCreateProcessA real = (PfnCreateProcessA)h_CreateProcessA.trampoline;
    CbPolicy pol = cb_policy();

    if (has_mark_a(app) || has_mark_a(cmdline) || exe_in_whitelist_a(app, cmdline)) {
        return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
    }
    if (contains_a(app, "shutdown") || contains_a(cmdline, "shutdown")) {
        if (!pol.block_power) return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
        if (cb_prompt("power", "教师端试图关闭或重启本机"))
            return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    if (pol.block_exec == 0)
        return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
    if (pol.block_exec == 1) {
        cb_notify("已阻止教师端启动程序");
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    char text[1200];
    _snprintf(text, sizeof(text), "教师端试图运行：%s",
              (app && app[0]) ? app : (cmdline ? cmdline : "(未知)"));
    if (cb_prompt("exec", text))
        return real(app, cmdline, pa, ta, inherit, flags, env, cwd, si, pi);
    cb_notify("已拒绝教师端启动程序");
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

typedef UINT(WINAPI *PfnWinExec)(LPCSTR, UINT);

static UINT WINAPI hk_WinExec(LPCSTR cmdline, UINT show) {
    PfnWinExec real = (PfnWinExec)h_WinExec.trampoline;
    CbPolicy pol = cb_policy();

    if (has_mark_a(cmdline) || exe_in_whitelist_a(NULL, cmdline))
        return real(cmdline, show);
    if (contains_a(cmdline, "shutdown")) {
        if (!pol.block_power) return real(cmdline, show);
        if (cb_prompt("power", "教师端试图关闭或重启本机"))
            return real(cmdline, show);
        return 32;
    }
    if (pol.block_exec == 0) return real(cmdline, show);
    if (pol.block_exec == 1) {
        cb_notify("已阻止教师端启动程序");
        return 32;
    }
    char text[1200];
    _snprintf(text, sizeof(text), "教师端试图运行：%s", cmdline ? cmdline : "(未知)");
    if (cb_prompt("exec", text)) return real(cmdline, show);
    cb_notify("已拒绝教师端启动程序");
    return 32;
}

/* ---------------- 关机/重启 ---------------- */
typedef BOOL(WINAPI *PfnExitWindowsEx)(UINT, DWORD);

static BOOL WINAPI hk_ExitWindowsEx(UINT flags, DWORD reason) {
    PfnExitWindowsEx real = (PfnExitWindowsEx)h_ExitWindowsEx.trampoline;
    CbPolicy pol = cb_policy();
    if (!pol.block_power) return real(flags, reason);

    const char *what = "关闭或重启计算机";
    if (flags & EWX_REBOOT) what = "重启计算机";
    else if (flags & EWX_POWEROFF) what = "关闭计算机";
    else if (flags & EWX_LOGOFF) what = "注销当前用户";

    char text[256];
    _snprintf(text, sizeof(text), "教师端试图%s", what);
    if (cb_prompt("power", text)) return real(flags, reason);
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

/* ---------------- 反操作：杀进程 / 关窗口 / 抢焦点 ---------------- */
typedef BOOL(WINAPI *PfnTerminateProcess)(HANDLE, UINT);

static BOOL WINAPI hk_TerminateProcess(HANDLE proc, UINT code) {
    CbPolicy pol = cb_policy();
    if (pol.block_close && proc && proc != GetCurrentProcess()) {
        DWORD pid = GetProcessId(proc);
        if (pid && pid != GetCurrentProcessId()) {
            cb_notify("已阻止极域结束其它进程");
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
    }
    return ((PfnTerminateProcess)h_TerminateProcess.trampoline)(proc, code);
}

typedef BOOL(WINAPI *PfnPostMessageW)(HWND, UINT, WPARAM, LPARAM);

static BOOL WINAPI hk_PostMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    CbPolicy pol = cb_policy();
    if (pol.block_close && h && (msg == WM_CLOSE || msg == WM_DESTROY)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid && pid != GetCurrentProcessId()) {
            cb_notify("已阻止极域关闭学生窗口");
            return TRUE;
        }
    }
    return ((PfnPostMessageW)h_PostMessageW.trampoline)(h, msg, wp, lp);
}

typedef LRESULT(WINAPI *PfnSendMessageW)(HWND, UINT, WPARAM, LPARAM);

static LRESULT WINAPI hk_SendMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    CbPolicy pol = cb_policy();
    if (pol.block_close && h && (msg == WM_CLOSE || msg == WM_DESTROY)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid && pid != GetCurrentProcessId()) {
            cb_notify("已阻止极域关闭学生窗口");
            return 0;
        }
    }
    return ((PfnSendMessageW)h_SendMessageW.trampoline)(h, msg, wp, lp);
}

typedef HWND(WINAPI *PfnGetForegroundWindow)(void);

static HWND WINAPI hk_GetForegroundWindow(void) {
    CbPolicy pol = cb_policy();
    if (pol.fake_desktop) return NULL;      /* 反监视：不暴露当前前台窗口 */
    return ((PfnGetForegroundWindow)h_GetForegroundWindow.trampoline)();
}

/* ---------------- 设备屏蔽 ---------------- */
static int is_blocked_device_w(const wchar_t *name) {
    if (!name) return 0;
    CbPolicy pol = cb_policy();
    if (!pol.block_devices) return 0;
    return contains_i(name, L"\\\\.\\TDKeybd") ||
           contains_i(name, L"\\\\.\\TDProcHook") ||
           contains_i(name, L"\\\\.\\TDNetFilter") ||
           contains_i(name, L"\\\\.\\TDFileFilter");
}

static int is_blocked_device_a(const char *name) {
    if (!name) return 0;
    CbPolicy pol = cb_policy();
    if (!pol.block_devices) return 0;
    return contains_a(name, "\\\\.\\TDKeybd") ||
           contains_a(name, "\\\\.\\TDProcHook") ||
           contains_a(name, "\\\\.\\TDNetFilter") ||
           contains_a(name, "\\\\.\\TDFileFilter");
}

typedef HANDLE(WINAPI *PfnCreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                       DWORD, DWORD, HANDLE);

static HANDLE WINAPI hk_CreateFileW(LPCWSTR name, DWORD access, DWORD share,
                                    LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                    DWORD flags, HANDLE tmpl) {
    PfnCreateFileW real = (PfnCreateFileW)h_CreateFileW.trampoline;
    if (is_blocked_device_w(name)) {
        cb_notify("已屏蔽极域设备驱动访问");
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    return real(name, access, share, sa, disp, flags, tmpl);
}

typedef HANDLE(WINAPI *PfnCreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                       DWORD, DWORD, HANDLE);

static HANDLE WINAPI hk_CreateFileA(LPCSTR name, DWORD access, DWORD share,
                                    LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                    DWORD flags, HANDLE tmpl) {
    PfnCreateFileA real = (PfnCreateFileA)h_CreateFileA.trampoline;
    if (is_blocked_device_a(name)) {
        cb_notify("已屏蔽极域设备驱动访问");
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    return real(name, access, share, sa, disp, flags, tmpl);
}

typedef HRESULT(WINAPI *PfnFilterConnect)(LPCWSTR, DWORD, LPCVOID, WORD,
                                          LPSECURITY_ATTRIBUTES, HANDLE *);

static HRESULT WINAPI hk_FilterConnect(LPCWSTR port, DWORD opts, LPCVOID ctx,
                                       WORD ctxsize, LPSECURITY_ATTRIBUTES sa,
                                       HANDLE *out) {
    PfnFilterConnect real = (PfnFilterConnect)h_FilterConnect.trampoline;
    CbPolicy pol = cb_policy();
    if (pol.block_devices && port && contains_i(port, L"TDFileFilterPort")) {
        cb_notify("已解除极域 U 盘过滤");
        return S_FALSE;
    }
    return real(port, opts, ctx, ctxsize, sa, out);
}

/* ---------------- 输入屏蔽 ---------------- */
typedef UINT(WINAPI *PfnSendInput)(UINT, LPINPUT, int);

static UINT WINAPI hk_SendInput(UINT count, LPINPUT inputs, int size) {
    PfnSendInput real = (PfnSendInput)h_SendInput.trampoline;
    CbPolicy pol = cb_policy();
    if (pol.block_input) return count;      /* 假装成功，让极域以为已注入 */
    return real(count, inputs, size);
}

typedef VOID(WINAPI *PfnMouseEvent)(DWORD, DWORD, DWORD, DWORD, ULONG_PTR);

static VOID WINAPI hk_mouse_event(DWORD flags, DWORD dx, DWORD dy, DWORD data,
                                  ULONG_PTR extra) {
    PfnMouseEvent real = (PfnMouseEvent)h_mouse_event.trampoline;
    CbPolicy pol = cb_policy();
    if (pol.block_input) return;
    real(flags, dx, dy, data, extra);
}

typedef BOOL(WINAPI *PfnSetForegroundWindow)(HWND);

static BOOL WINAPI hk_SetForegroundWindow(HWND h) {
    CbPolicy pol = cb_policy();
    if (pol.block_input) return TRUE;       /* 不让极域抢焦点 */
    return ((PfnSetForegroundWindow)h_SetForegroundWindow.trampoline)(h);
}

/* ---------------- 窗口全屏拦截 ----------------
 * 与 JiYuTrainer 的 hkSetWindowPos / hkMoveWindow / hkDeferWindowPos 对齐：
 *   - 请求 (0,0,屏宽,屏高) 时：
 *       * 广播窗允许全屏（手动全屏 / ClassKit 命令）→ 放行
 *       * 广播窗刚隐藏过一次 → 放行一次
 *       * 广播窗且开启“自动转窗口”→ 吞掉，由 gbwin 控制为窗口模式
 *       * 黑屏肃静窗且开启拦截 → 吞掉
 *       * 其它窗口 → 一律吞掉（防止被强制全屏）
 *   - 已接管的广播窗：极域后续所有尺寸调用一律吞掉，窗口只能由用户/ClassKit 调整
 */
static int is_full_rect(int x, int y, int cx, int cy) {
    return x == 0 && y == 0 &&
           cx == GetSystemMetrics(SM_CXSCREEN) &&
           cy == GetSystemMetrics(SM_CYSCREEN);
}

static int is_bypass(void) {
    return g_bypass_tls != TLS_OUT_OF_INDEXES && TlsGetValue(g_bypass_tls) != NULL;
}

/* 返回 1 = 放行全屏请求；0 = 吞掉 */
static int full_allowed(HWND h) {
    CbPolicy pol = cb_policy();
    if (cb_win_is_managed(h)) {
        if (InterlockedCompareExchange(&g_allow_full, 0, 0) != 0) return 1;
        if (cb_gb_allow_once_take(h)) return 1;
        return pol.gb_auto_window ? 0 : 1;
    }
    if (cb_win_is_blackout(h)) return pol.block_blackout ? 0 : 1;
    if (cb_win_is_gb(h)) {
        if (InterlockedCompareExchange(&g_allow_full, 0, 0) != 0) return 1;
        if (cb_gb_allow_once_take(h)) return 1;
        return pol.gb_auto_window ? 0 : 1;
    }
    return 0;
}

typedef BOOL(WINAPI *PfnSetWindowPos)(HWND, HWND, int, int, int, int, UINT);

static BOOL WINAPI hk_SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy,
                                   UINT flags) {
    PfnSetWindowPos real = (PfnSetWindowPos)h_SetWindowPos.trampoline;
    if (!is_bypass()) {
        if (!(flags & SWP_NOSIZE) && is_full_rect(x, y, cx, cy)) {
            if (!full_allowed(h)) return TRUE;
        } else if (cb_win_is_managed(h)) {
            return TRUE;                 /* 已接管窗口：极域不得改尺寸/位置 */
        }
    }
    return real(h, after, x, y, cx, cy, flags);
}

typedef BOOL(WINAPI *PfnMoveWindow)(HWND, int, int, int, int, BOOL);

static BOOL WINAPI hk_MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL repaint) {
    PfnMoveWindow real = (PfnMoveWindow)h_MoveWindow.trampoline;
    if (!is_bypass()) {
        if (is_full_rect(x, y, cx, cy)) {
            if (!full_allowed(h)) return TRUE;
        } else if (cb_win_is_managed(h)) {
            return TRUE;
        }
    }
    return real(h, x, y, cx, cy, repaint);
}

typedef HDWP(WINAPI *PfnDeferWindowPos)(HDWP, HWND, HWND, int, int, int, int, UINT);

static HDWP WINAPI hk_DeferWindowPos(HDWP dwp, HWND h, HWND after, int x, int y,
                                     int cx, int cy, UINT flags) {
    PfnDeferWindowPos real = (PfnDeferWindowPos)h_DeferWindowPos.trampoline;
    if (!is_bypass()) {
        if (!(flags & SWP_NOSIZE) && is_full_rect(x, y, cx, cy)) {
            if (!full_allowed(h)) return NULL;
        } else if (cb_win_is_managed(h)) {
            return NULL;
        }
    }
    return real(dwp, h, after, x, y, cx, cy, flags);
}

/* ---------------- 已接管窗口的样式保护 ----------------
 * JiYuTrainer 在 hkSetWindowLong / hkBringWindowToTop 里对已接管窗口直接吞掉，
 * 极域无法再改回无边框/置顶或把窗口挪走。
 */
typedef LONG(WINAPI *PfnSetWindowLongA)(HWND, int, LONG);

static LONG WINAPI hk_SetWindowLongA(HWND h, int idx, LONG v) {
    if (!is_bypass() && cb_win_is_managed(h)) return GetWindowLongA(h, idx);
    return ((PfnSetWindowLongA)h_SetWindowLongA.trampoline)(h, idx, v);
}

typedef LONG(WINAPI *PfnSetWindowLongW)(HWND, int, LONG);

static LONG WINAPI hk_SetWindowLongW(HWND h, int idx, LONG v) {
    if (!is_bypass() && cb_win_is_managed(h)) return GetWindowLongW(h, idx);
    return ((PfnSetWindowLongW)h_SetWindowLongW.trampoline)(h, idx, v);
}

typedef DWORD(WINAPI *PfnSetClassLongA)(HWND, int, LONG);

static DWORD WINAPI hk_SetClassLongA(HWND h, int idx, LONG v) {
    if (!is_bypass() && idx == GCL_STYLE && cb_win_is_managed(h))
        v &= ~CS_NOCLOSE;
    return ((PfnSetClassLongA)h_SetClassLongA.trampoline)(h, idx, v);
}

typedef DWORD(WINAPI *PfnSetClassLongW)(HWND, int, LONG);

static DWORD WINAPI hk_SetClassLongW(HWND h, int idx, LONG v) {
    if (!is_bypass() && idx == GCL_STYLE && cb_win_is_managed(h))
        v &= ~CS_NOCLOSE;
    return ((PfnSetClassLongW)h_SetClassLongW.trampoline)(h, idx, v);
}

typedef BOOL(WINAPI *PfnBringWindowToTop)(HWND);

static BOOL WINAPI hk_BringWindowToTop(HWND h) {
    if (!is_bypass() && cb_win_is_managed(h)) return TRUE;
    return ((PfnBringWindowToTop)h_BringWindowToTop.trampoline)(h);
}

/* ---------------- 反监视 ---------------- */
typedef HWND(WINAPI *PfnGetDesktopWindow)(void);

static HWND WINAPI hk_GetDesktopWindow(void) {
    CbPolicy pol = cb_policy();
    if (pol.fake_desktop && g_fake_desktop) return g_fake_desktop;
    return ((PfnGetDesktopWindow)h_GetDesktopWindow.trampoline)();
}

typedef HDC(WINAPI *PfnGetWindowDC)(HWND);

static HDC WINAPI hk_GetWindowDC(HWND hwnd) {
    PfnGetWindowDC real = (PfnGetWindowDC)h_GetWindowDC.trampoline;
    CbPolicy pol = cb_policy();
    if (pol.fake_desktop && g_fake_desktop && hwnd == g_real_desktop)
        return real(g_fake_desktop);
    return real(hwnd);
}

typedef HDC(WINAPI *PfnCreateDCW)(LPCWSTR, LPCWSTR, LPCWSTR, const DEVMODEW *);

static HDC WINAPI hk_CreateDCW(LPCWSTR driver, LPCWSTR device, LPCWSTR port,
                               const DEVMODEW *dm) {
    PfnCreateDCW real = (PfnCreateDCW)h_CreateDCW.trampoline;
    CbPolicy pol = cb_policy();
    /* 广播进行中允许取真实屏幕 DC，否则极域自己的广播渲染会失败 */
    if (pol.fake_desktop && driver && _wcsicmp(driver, L"DISPLAY") == 0 &&
        !cb_win_gb_founded()) {
        return NULL;
    }
    return real(driver, device, port, dm);
}

/* LibJPEG20!EncodeToJPEGBuffer：极域截屏后把画面编码成 JPEG 发给教师端，
 * 直接让它失败比伪造桌面 DC 更彻底、也更安全。 */
typedef BOOL(__cdecl *PfnEncodeJPEG)(int, int, int, int, int, DWORD *, int, int, int);

static BOOL __cdecl hk_EncodeJPEG(int a1, int a2, int a3, int a4, int a5,
                                  DWORD *a6, int a7, int a8, int a9) {
    CbPolicy pol = cb_policy();
    if (pol.fake_desktop) return FALSE;
    return ((PfnEncodeJPEG)h_EncodeJPEG.trampoline)(a1, a2, a3, a4, a5, a6, a7, a8, a9);
}

typedef HRESULT(WINAPI *PfnDwmEnable)(UINT);

static HRESULT WINAPI hk_DwmEnable(UINT action) {
    CbPolicy pol = cb_policy();
    if (pol.fake_desktop && action == DWM_EC_DISABLECOMPOSITION) return S_OK;
    return ((PfnDwmEnable)h_DwmEnableComposition.trampoline)(action);
}

/* ---------------- 键鼠钩子接管 ----------------
 * 极域通过 LibTDMaster 安装 WH_KEYBOARD_LL / WH_MOUSE_LL 锁键鼠。
 * 我们把它换成自己的代理：真实钩子由我们安装，极域拿到的只是假句柄，
 * 它的回调仍会被调用，但返回值被丢弃，于是锁不住输入。
 */
#define CB_FAKE_HOOK_MOUSE    ((HHOOK)0x4B4D)
#define CB_FAKE_HOOK_KEYBOARD ((HHOOK)0x4B4E)

static HOOKPROC g_orig_mouse_proc = NULL;
static HOOKPROC g_orig_kbd_proc = NULL;
static HHOOK g_real_mouse_hook = NULL;
static HHOOK g_real_kbd_hook = NULL;

typedef HHOOK(WINAPI *PfnSetWindowsHookExA)(int, HOOKPROC, HINSTANCE, DWORD);
typedef LRESULT(WINAPI *PfnCallNextHookEx)(HHOOK, int, WPARAM, LPARAM);
typedef BOOL(WINAPI *PfnUnhook)(HHOOK);

/* 判断模块是不是极域的 LibTDMaster.dll（记录 hmod 可能比我们晚加载） */
static int is_tdmaster_module(HINSTANCE hmod) {
    if (!hmod) return 0;
    wchar_t path[MAX_PATH] = {0};
    if (!GetModuleFileNameW(hmod, path, MAX_PATH)) return 0;
    return contains_i(path, L"LibTDMaster.dll");
}

static LRESULT CALLBACK low_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    PfnCallNextHookEx real = (PfnCallNextHookEx)h_CallNextHookEx.trampoline;
    LRESULT r = real ? real(g_real_mouse_hook, nCode, wParam, lParam) : 0;
    if (g_orig_mouse_proc) g_orig_mouse_proc(nCode, wParam, lParam);
    return r;
}

static LRESULT CALLBACK low_kbd_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    PfnCallNextHookEx real = (PfnCallNextHookEx)h_CallNextHookEx.trampoline;
    LRESULT r = real ? real(g_real_kbd_hook, nCode, wParam, lParam) : 0;
    if (g_orig_kbd_proc) g_orig_kbd_proc(nCode, wParam, lParam);
    return r;
}

static HHOOK WINAPI hk_SetWindowsHookExA(int id, HOOKPROC fn, HINSTANCE hmod, DWORD tid) {
    PfnSetWindowsHookExA real = (PfnSetWindowsHookExA)h_SetWindowsHookExA.trampoline;
    CbPolicy pol = cb_policy();

    if (pol.block_input && is_tdmaster_module(hmod)) {
        if (id == WH_KEYBOARD_LL) {
            g_orig_kbd_proc = fn;
            g_real_kbd_hook = real(id, low_kbd_proc, g_self, tid);
            return g_real_kbd_hook ? CB_FAKE_HOOK_KEYBOARD : NULL;
        }
        if (id == WH_MOUSE_LL || id == WH_MOUSE) {
            g_orig_mouse_proc = fn;
            g_real_mouse_hook = real(id, low_mouse_proc, g_self, tid);
            return g_real_mouse_hook ? CB_FAKE_HOOK_MOUSE : NULL;
        }
        if (id == WH_CBT) {                 /* 极域用它监视窗口创建 */
            SetLastError(ERROR_ACCESS_DENIED);
            return NULL;
        }
    }
    return real(id, fn, hmod, tid);
}

static LRESULT WINAPI hk_CallNextHookEx(HHOOK hhk, int nCode, WPARAM wParam,
                                        LPARAM lParam) {
    if (hhk == CB_FAKE_HOOK_MOUSE || hhk == CB_FAKE_HOOK_KEYBOARD) return 0;
    return ((PfnCallNextHookEx)h_CallNextHookEx.trampoline)(hhk, nCode, wParam, lParam);
}

static BOOL WINAPI hk_UnhookWindowsHookEx(HHOOK hhk) {
    PfnUnhook real = (PfnUnhook)h_UnhookWindowsHookEx.trampoline;
    if (hhk == CB_FAKE_HOOK_MOUSE) {
        BOOL ok = g_real_mouse_hook ? real(g_real_mouse_hook) : TRUE;
        g_real_mouse_hook = NULL;
        g_orig_mouse_proc = NULL;
        return ok;
    }
    if (hhk == CB_FAKE_HOOK_KEYBOARD) {
        BOOL ok = g_real_kbd_hook ? real(g_real_kbd_hook) : TRUE;
        g_real_kbd_hook = NULL;
        g_orig_kbd_proc = NULL;
        return ok;
    }
    return real(hhk);
}

/* ---------------- 对外：窗口调整旁路 ---------------- */
void cb_win_bypass(int on) {
    if (g_bypass_tls == TLS_OUT_OF_INDEXES) g_bypass_tls = TlsAlloc();
    if (g_bypass_tls != TLS_OUT_OF_INDEXES)
        TlsSetValue(g_bypass_tls, on ? (LPVOID)1 : NULL);
}

void cb_win_allow_full(int on) {
    InterlockedExchange(&g_allow_full, on ? 1 : 0);
}

int cb_win_full_allowed(void) {
    return InterlockedCompareExchange(&g_allow_full, 0, 0) != 0;
}

/* ---------------- 安装/卸载 ---------------- */
#define INSTALL(hook, mod, name, fn)                                       \
    do {                                                                   \
        HMODULE m = GetModuleHandleW(mod);                                 \
        if (!m) m = LoadLibraryW(mod);                                     \
        if (m) {                                                           \
            void *p = (void *)GetProcAddress(m, name);                     \
            if (p && cb_hook_install(&hook, p, (void *)(fn))) {            \
                n++;                                                       \
                cb_hlog("hook OK %s!%s", #mod, name);                      \
            } else {                                                       \
                cb_hlog("hook 失败 %s!%s", #mod, name);                    \
            }                                                              \
        } else {                                                           \
            cb_hlog("模块缺失 %s", #mod);                                  \
        }                                                                  \
    } while (0)

int cb_hooks_install(void) {
    if (g_installed) return 0;
    int n = 0;
    cb_ctx_init();

    g_self = GetModuleHandleW(L"ClassBuddyHook.dll");
    if (g_bypass_tls == TLS_OUT_OF_INDEXES) g_bypass_tls = TlsAlloc();
    g_real_desktop = GetDesktopWindow();

    /* 假桌面：与真实屏幕同尺寸的不可见窗口；0×0 会让极域算出 0 尺寸 */
    g_fake_desktop = CreateWindowExW(0, L"STATIC", L"ClassBuddy", WS_POPUP,
                                     0, 0,
                                     GetSystemMetrics(SM_CXSCREEN),
                                     GetSystemMetrics(SM_CYSCREEN),
                                     NULL, NULL, GetModuleHandleW(NULL), NULL);

    INSTALL(h_SetWindowPos, L"user32.dll", "SetWindowPos", hk_SetWindowPos);
    INSTALL(h_MoveWindow, L"user32.dll", "MoveWindow", hk_MoveWindow);
    INSTALL(h_DeferWindowPos, L"user32.dll", "DeferWindowPos", hk_DeferWindowPos);
    INSTALL(h_SetForegroundWindow, L"user32.dll", "SetForegroundWindow", hk_SetForegroundWindow);
    INSTALL(h_SetWindowLongA, L"user32.dll", "SetWindowLongA", hk_SetWindowLongA);
    INSTALL(h_SetWindowLongW, L"user32.dll", "SetWindowLongW", hk_SetWindowLongW);
    INSTALL(h_SetClassLongA, L"user32.dll", "SetClassLongA", hk_SetClassLongA);
    INSTALL(h_SetClassLongW, L"user32.dll", "SetClassLongW", hk_SetClassLongW);
    INSTALL(h_BringWindowToTop, L"user32.dll", "BringWindowToTop", hk_BringWindowToTop);

    INSTALL(h_CreateProcessW, L"kernel32.dll", "CreateProcessW", hk_CreateProcessW);
    INSTALL(h_CreateProcessA, L"kernel32.dll", "CreateProcessA", hk_CreateProcessA);
    INSTALL(h_WinExec, L"kernel32.dll", "WinExec", hk_WinExec);
    INSTALL(h_ExitWindowsEx, L"user32.dll", "ExitWindowsEx", hk_ExitWindowsEx);
    INSTALL(h_CreateFileW, L"kernel32.dll", "CreateFileW", hk_CreateFileW);
    INSTALL(h_CreateFileA, L"kernel32.dll", "CreateFileA", hk_CreateFileA);

    INSTALL(h_SendInput, L"user32.dll", "SendInput", hk_SendInput);
    INSTALL(h_mouse_event, L"user32.dll", "mouse_event", hk_mouse_event);

    INSTALL(h_TerminateProcess, L"kernel32.dll", "TerminateProcess", hk_TerminateProcess);
    INSTALL(h_PostMessageW, L"user32.dll", "PostMessageW", hk_PostMessageW);
    INSTALL(h_SendMessageW, L"user32.dll", "SendMessageW", hk_SendMessageW);
    INSTALL(h_GetForegroundWindow, L"user32.dll", "GetForegroundWindow", hk_GetForegroundWindow);

    INSTALL(h_GetDesktopWindow, L"user32.dll", "GetDesktopWindow", hk_GetDesktopWindow);
    INSTALL(h_GetWindowDC, L"user32.dll", "GetWindowDC", hk_GetWindowDC);
    INSTALL(h_CreateDCW, L"gdi32.dll", "CreateDCW", hk_CreateDCW);
    INSTALL(h_DwmEnableComposition, L"dwmapi.dll", "DwmEnableComposition", hk_DwmEnable);

    INSTALL(h_SetWindowsHookExA, L"user32.dll", "SetWindowsHookExA", hk_SetWindowsHookExA);
    INSTALL(h_CallNextHookEx, L"user32.dll", "CallNextHookEx", hk_CallNextHookEx);
    INSTALL(h_UnhookWindowsHookEx, L"user32.dll", "UnhookWindowsHookEx", hk_UnhookWindowsHookEx);

    /* 截屏编码函数在 LibJPEG20 里，导出名固定 */
    {
        HMODULE m = GetModuleHandleW(L"LibJPEG20.dll");
        if (!m) m = LoadLibraryW(L"LibJPEG20.dll");
        if (m) {
            void *p = (void *)GetProcAddress(m, "EncodeToJPEGBuffer");
            if (p && cb_hook_install(&h_EncodeJPEG, p, (void *)hk_EncodeJPEG)) n++;
            else cb_hlog("hook 失败 LibJPEG20!EncodeToJPEGBuffer");
        }
    }

    /* FltLib 可能不存在（部分系统/精简版） */
    {
        HMODULE m = LoadLibraryW(L"FltLib.dll");
        if (m) {
            void *p = (void *)GetProcAddress(m, "FilterConnectCommunicationPort");
            if (p && cb_hook_install(&h_FilterConnect, p, (void *)hk_FilterConnect)) n++;
        }
    }

    g_installed = 1;
    {
        CbPolicy p = cb_policy();
        cb_hlog("模块：LibTDMaster=%s LibJPEG20=%s",
                GetModuleHandleW(L"LibTDMaster.dll") ? "有" : "无",
                GetModuleHandleW(L"LibJPEG20.dll") ? "有" : "无");
        cb_hlog("策略快照：自动窗口=%d 锁广播=%d 拦黑屏=%d 禁键鼠=%d 屏蔽驱动=%d 反监视=%d 命令策略=%d",
                p.gb_auto_window, p.gb_lock, p.block_blackout, p.block_input,
                p.block_devices, p.fake_desktop, p.block_exec);
    }
    cb_hlog("hooks 安装完成：%d 个", n);
    return n;
}

void cb_hooks_remove(void) {
    if (!g_installed) return;
    /* 先解除我们代装的低级键鼠钩子，否则 DLL 卸载后系统回调会跳进已卸载代码 */
    if (h_UnhookWindowsHookEx.trampoline) {
        PfnUnhook real_unhook = (PfnUnhook)h_UnhookWindowsHookEx.trampoline;
        if (g_real_mouse_hook) {
            real_unhook(g_real_mouse_hook);
            g_real_mouse_hook = NULL;
        }
        if (g_real_kbd_hook) {
            real_unhook(g_real_kbd_hook);
            g_real_kbd_hook = NULL;
        }
    }
    g_orig_mouse_proc = NULL;
    g_orig_kbd_proc = NULL;
    cb_win_allow_full(0);
    cb_hook_remove(&h_SetWindowPos);
    cb_hook_remove(&h_MoveWindow);
    cb_hook_remove(&h_DeferWindowPos);
    cb_hook_remove(&h_SetForegroundWindow);
    cb_hook_remove(&h_SetWindowLongA);
    cb_hook_remove(&h_SetWindowLongW);
    cb_hook_remove(&h_SetClassLongA);
    cb_hook_remove(&h_SetClassLongW);
    cb_hook_remove(&h_BringWindowToTop);
    cb_hook_remove(&h_CreateProcessW);
    cb_hook_remove(&h_CreateProcessA);
    cb_hook_remove(&h_WinExec);
    cb_hook_remove(&h_ExitWindowsEx);
    cb_hook_remove(&h_CreateFileW);
    cb_hook_remove(&h_CreateFileA);
    cb_hook_remove(&h_FilterConnect);
    cb_hook_remove(&h_SendInput);
    cb_hook_remove(&h_mouse_event);
    cb_hook_remove(&h_TerminateProcess);
    cb_hook_remove(&h_PostMessageW);
    cb_hook_remove(&h_SendMessageW);
    cb_hook_remove(&h_GetForegroundWindow);
    cb_hook_remove(&h_GetDesktopWindow);
    cb_hook_remove(&h_GetWindowDC);
    cb_hook_remove(&h_CreateDCW);
    cb_hook_remove(&h_EncodeJPEG);
    cb_hook_remove(&h_DwmEnableComposition);
    cb_hook_remove(&h_SetWindowsHookExA);
    cb_hook_remove(&h_CallNextHookEx);
    cb_hook_remove(&h_UnhookWindowsHookEx);
    g_installed = 0;
    if (g_fake_desktop && IsWindow(g_fake_desktop)) DestroyWindow(g_fake_desktop);
    g_fake_desktop = NULL;
    cb_hlog("hooks 已卸载");
}
