/* gbwin.c - 广播窗口控制（与 JiYuTrainer 窗口行为对齐）
 *
 * 窗口行为对齐 JiYuTrainer（MIT，Mengyu/梦欤）：
 *   - 窗口模式：WS_OVERLAPPEDWINDOW | WS_SYSMENU，可拖动、缩放、最大化/最小化；
 *     默认位置为屏幕 3/4 宽 × 4/5 高、居中。
 *   - 全屏模式：去掉标题栏/边框（WS_POPUP），铺满屏幕，视觉与极域原生全屏一致。
 *   - 子类化 TDDesk Render Window 渲染子窗：跟随父窗客户区，扣掉 2016 版工具栏高度。
 *   - 右键菜单：广播窗口全屏（勾选切换）、广播窗口置顶（勾选切换）；没有关闭项。
 *   - 全局热键 Ctrl+Alt+F：与右键“广播窗口全屏”一致，切换全屏/窗口。
 *   - 隐藏后放行一次全屏请求（JiYuTrainer 的 jiYuWndCanSize）。
 *
 * 与 JiYuTrainer 的差异（按需求）：
 *   - 不提供“关闭广播窗口”：WM_CLOSE / SC_CLOSE 一律拦截并提示。
 *   - 不依赖外部主控进程，改为同进程线程轮询 + 共享内存命令（ClassKit 远程控制）。
 */
#include "hooks.h"
#include "cbctx.h"
#define WIN32_LEAN_AND_MEAN
#include <stdio.h>
#include <string.h>

/* 与 JiYuTrainer 相同的菜单 ID（系统菜单与右键菜单共用） */
#define IDM_TOPMOST     25600
#define IDM_FULL        25601
#define IDM_ABOUT       25602
#define IDM_TOOL_TOP    0x07E5   /* 2016 豪华版工具栏：置顶 → 对应 IDM_TOPMOST */
#define IDM_TOOL_FULL   0x03EC   /* 2016 豪华版工具栏：全屏 → 对应 IDM_FULL */

#define GB_POLL_MS      200
#define GB_MAX          16
#define GB_ALLOW_ONCE_MAX 8
#define GB_PENDING_MAX  8
/* 全局热键 Ctrl+Alt+F：与 JiYuTrainer 默认热键一致，切换广播窗全屏/窗口 */
#define GB_HOTKEY_ID    0xCB01
#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT    0x4000
#endif

typedef struct GbState {
    HWND hwnd;
    WNDPROC orig;
    HWND render;
    WNDPROC render_orig;
    HWND tool;
    int tool_h;
    LONG orig_style;
    int fullscreen;
    int topmost;
    int sysmenu_added;
    int applying;          /* 正在应用窗口/全屏，防止 WM_SHOWWINDOW 递归 */
} GbState;

typedef struct GbPendingCmd {
    HWND hwnd;
    int cmd;
} GbPendingCmd;

static GbState g_gb[GB_MAX];
static CRITICAL_SECTION g_gb_cs;
static volatile LONG g_gb_run = 0;
static HANDLE g_gb_thread = NULL;
static HANDLE g_gb_wake = NULL;
static GbPendingCmd g_pend[GB_PENDING_MAX];
static int g_pend_count = 0;
static LONG g_last_cmd_seq = 0;
static int g_gb_founded = 0;

static const wchar_t *k_titles[] = {
    L"广播", L"演示", L"共享", L"共享屏幕", L"屏幕演播室窗口",
    L"屏幕演播室", L"桌面共享", L"屏幕广播",
};

static const wchar_t *k_blackout_titles[] = {
    L"BlackScreen", L"黑屏", L"肃静",
};

/* 隐藏后一次性放行队列（对应 JiYuTrainer 的 jiYuWndCanSize） */
static HWND g_allow_once[GB_ALLOW_ONCE_MAX];

static void gb_apply_windowed(GbState *st);
static void gb_apply_full(GbState *st);
static void gb_find_children(GbState *st);
static void gb_menu_cmd(GbState *st, int cmd);
static void gb_show_menu(GbState *st);
static void sync_render_size(GbState *st);
static void gb_post_cmd(HWND h, int cmd);
static void gb_process_pending(void);

/* ---------------- 窗口分类（hooks.c 也会调用） ---------------- */
int cb_win_is_gb(HWND h) {
    if (!h || !IsWindow(h)) return 0;
    wchar_t title[256] = {0};
    GetWindowTextW(h, title, 256);
    if (!title[0]) return 0;
    if (wcsstr(title, L"ClassBuddy")) return 0;
    for (int i = 0; i < (int)(sizeof(k_titles) / sizeof(k_titles[0])); i++) {
        if (wcsstr(title, k_titles[i])) return 1;
    }
    return 0;
}

int cb_win_is_blackout(HWND h) {
    if (!h || !IsWindow(h)) return 0;
    wchar_t title[256] = {0};
    GetWindowTextW(h, title, 256);
    if (!title[0]) return 0;
    for (int i = 0; i < (int)(sizeof(k_blackout_titles) /
                             sizeof(k_blackout_titles[0])); i++) {
        if (wcsstr(title, k_blackout_titles[i])) return 1;
    }
    return 0;
}

/* 已被接管的广播窗口：极域不得再改其尺寸/样式 */
int cb_win_is_managed(HWND h) {
    if (!h) return 0;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd == h && IsWindow(g_gb[i].hwnd)) return 1;
    }
    return 0;
}

void cb_win_set_gb_founded(int v) {
    g_gb_founded = v;
    if (g_cb.shm) g_cb.shm->gb_window_found = v ? 1 : 0;
}

int cb_win_gb_founded(void) {
    return g_gb_founded;
}

/* ---------------- 隐藏后一次性放行 ---------------- */
static void gb_allow_once_add(HWND h) {
    if (!h) return;
    for (int i = 0; i < GB_ALLOW_ONCE_MAX; i++) {
        if (g_allow_once[i] == h) return;
    }
    for (int i = 0; i < GB_ALLOW_ONCE_MAX; i++) {
        if (!g_allow_once[i] || !IsWindow(g_allow_once[i])) {
            g_allow_once[i] = h;
            return;
        }
    }
    g_allow_once[0] = h;
}

int cb_gb_allow_once_take(HWND h) {
    for (int i = 0; i < GB_ALLOW_ONCE_MAX; i++) {
        if (g_allow_once[i] == h) {
            g_allow_once[i] = NULL;
            return 1;
        }
    }
    return 0;
}

/* ---------------- 状态查找 ---------------- */
static GbState *gb_state_of(HWND h) {
    if (!h) return NULL;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd == h) return &g_gb[i];
    }
    return NULL;
}

static GbState *gb_state_of_render(HWND r) {
    if (!r) return NULL;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd && g_gb[i].render == r) return &g_gb[i];
    }
    return NULL;
}

/* ---------------- 默认窗口矩形（JiYuTrainer：3/4 宽 × 4/5 高，居中） ---------------- */
static void gb_default_rect(int *x, int *y, int *w, int *h) {
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    *w = (int)((double)sw * 3.0 / 4.0);
    *h = (int)((double)sh * 4.0 / 5.0);
    if (*w <= 0) *w = sw * 3 / 4;
    if (*h <= 0) *h = sh * 4 / 5;
    *x = (sw - *w) / 2;
    *y = (sh - *h) / 2;
}

/* ---------------- 渲染子窗同步 ---------------- */
static void sync_render_size(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    if (!st->render || !IsWindow(st->render)) return;
    if (IsWindowVisible(st->hwnd) && !IsWindowVisible(st->render))
        ShowWindow(st->render, SW_SHOW);

    RECT cr;
    if (!GetClientRect(st->hwnd, &cr)) return;
    int top = st->fullscreen ? 0 : st->tool_h;
    int w = cr.right - cr.left;
    int h = cr.bottom - cr.top - top;
    if (w <= 0 || h <= 0) return;

    POINT pt;
    pt.x = 0;
    pt.y = top;
    ClientToScreen(st->hwnd, &pt);
    RECT cur;
    if (!GetWindowRect(st->render, &cur)) return;
    if (cur.left == pt.x && cur.top == pt.y &&
        (cur.right - cur.left) == w && (cur.bottom - cur.top) == h)
        return;

    cb_win_bypass(1);
    SetWindowPos(st->render, NULL, 0, top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    cb_win_bypass(0);
}

/* 渲染子窗过程：极域改尺寸时强行拉齐；右键/按键转发给父窗（否则右键菜单出不来） */
static LRESULT CALLBACK gb_render_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    GbState *st = gb_state_of_render(h);
    if (!st) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_SIZE:
        sync_render_size(st);
        break;
    case WM_RBUTTONUP:
    case WM_KEYUP: {
        HWND parent = GetParent(h);
        if (parent) PostMessageW(parent, msg, wp, lp);
        return 0;
    }
    default:
        break;
    }

    LRESULT r = st->render_orig ? CallWindowProcW(st->render_orig, h, msg, wp, lp)
                                : DefWindowProcW(h, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        st->render = NULL;
        st->render_orig = NULL;
    }
    return r;
}

static void gb_find_children(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    HWND h = st->hwnd;

    if (st->render && (!IsWindow(st->render) || GetParent(st->render) != h)) {
        st->render = NULL;
        st->render_orig = NULL;
    }
    if (!st->render) {
        st->render = FindWindowExW(h, NULL, NULL, L"TDDesk Render Window");
        if (st->render) {
            cb_win_bypass(1);
            st->render_orig = (WNDPROC)SetWindowLongPtrW(st->render, GWLP_WNDPROC,
                                                         (LONG_PTR)gb_render_wndproc);
            cb_win_bypass(0);
            cb_hlog("渲染子窗 TDDesk Render Window：%p（%s）", (void *)st->render,
                    st->render_orig ? "已接管" : "接管失败");
        }
    }

    /* 工具栏（2016 豪华版）：render 之外高度较小的可见子窗 */
    int th = 0;
    st->tool = NULL;
    if (st->render) {
        HWND c = GetWindow(h, GW_CHILD);
        while (c) {
            if (c != st->render && IsWindowVisible(c)) {
                RECT r;
                GetWindowRect(c, &r);
                int ch = r.bottom - r.top;
                if (ch > 0 && ch <= 120 && ch > th) {
                    th = ch;
                    st->tool = c;
                }
            }
            c = GetWindow(c, GW_HWNDNEXT);
        }
    }
    st->tool_h = th;
}

/* ---------------- 窗口 / 全屏切换 ---------------- */
static void gb_apply_windowed(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    if (st->applying) return;
    st->applying = 1;
    HWND h = st->hwnd;
    int x, y, w, hh;
    gb_default_rect(&x, &y, &w, &hh);

    cb_win_bypass(1);
    LONG style = GetWindowLongW(h, GWL_STYLE);
    style &= ~WS_POPUP;
    style |= WS_OVERLAPPEDWINDOW | WS_SYSMENU;
    SetWindowLongW(h, GWL_STYLE, style);
    SetWindowPos(h, st->topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
                 x, y, w, hh,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    st->fullscreen = 0;
    gb_find_children(st);
    sync_render_size(st);
    cb_win_bypass(0);

    if (g_cb.shm) g_cb.shm->gb_state = 0;
    st->applying = 0;
    cb_hlog("广播窗 -> 窗口 %dx%d +%d+%d", w, hh, x, y);
}

static void gb_apply_full(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    if (st->applying) return;
    st->applying = 1;
    HWND h = st->hwnd;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    cb_win_bypass(1);
    LONG style = GetWindowLongW(h, GWL_STYLE);
    style &= ~(WS_OVERLAPPEDWINDOW | WS_CAPTION | WS_THICKFRAME |
               WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
               WS_BORDER | WS_DLGFRAME);
    style |= WS_POPUP | WS_VISIBLE;
    SetWindowLongW(h, GWL_STYLE, style);
    BOOL sp = SetWindowPos(h, HWND_TOPMOST, 0, 0, sw, sh,
                           SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    {
        RECT rr;
        GetWindowRect(h, &rr);
        cb_hlog("gb_apply_full SetWindowPos=%d err=%lu rect=%ld,%ld,%ld,%ld style=0x%08lX",
                (int)sp, (unsigned long)GetLastError(),
                rr.left, rr.top, rr.right, rr.bottom,
                (unsigned long)GetWindowLongW(h, GWL_STYLE));
    }
    st->fullscreen = 1;
    gb_find_children(st);
    sync_render_size(st);
    cb_win_bypass(0);

    if (g_cb.shm) g_cb.shm->gb_state = 1;
    st->applying = 0;
    cb_hlog("广播窗 -> 全屏 %dx%d", sw, sh);
}

/* 与 JiYuTrainer 的 FixWindow 一致：极域若改掉样式/置顶，周期性补回来 */
static void gb_ensure_style(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    HWND h = st->hwnd;
    LONG style = GetWindowLongW(h, GWL_STYLE);
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);

    int style_ok = ((style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW) &&
                   ((style & WS_SYSMENU) == WS_SYSMENU) &&
                   ((style & WS_POPUP) == 0);
    if (!style_ok) {
        cb_win_bypass(1);
        style &= ~WS_POPUP;
        style |= WS_OVERLAPPEDWINDOW | WS_SYSMENU;
        SetWindowLongW(h, GWL_STYLE, style);
        SetWindowPos(h, 0, 0, 0, 0, 0,
                     SWP_NOZORDER | SWP_NOSIZE | SWP_NOMOVE |
                     SWP_DRAWFRAME | SWP_NOACTIVATE);
        cb_win_bypass(0);
        cb_hlog("广播窗样式被改，已修正：0x%08lX -> 0x%08lX",
                (unsigned long)st->orig_style, (unsigned long)style);
    }
    if (!st->topmost && (ex & WS_EX_TOPMOST)) {
        cb_win_bypass(1);
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        cb_win_bypass(0);
    }
}

/* ---------------- 菜单 ---------------- */
/* UI 线程（右键菜单 / 系统菜单 / 工具栏按钮）只投递命令，真正切换统一在广播窗监控线程执行，
 * 与 Ctrl+Alt+F 热键走同一线程、同一路径。若在 UI 线程直接执行，bypass 会在窗口过程重入期间
 * 一直是 1，极域原窗口过程对 WM_SIZE 内部的 SetWindowPos 不会被吞掉，窗口/画面缩放就会错乱。 */
static void gb_post_cmd(HWND h, int cmd) {
    if (!h || !cmd) return;
    EnterCriticalSection(&g_gb_cs);
    if (g_pend_count < GB_PENDING_MAX) {
        g_pend[g_pend_count].hwnd = h;
        g_pend[g_pend_count].cmd = cmd;
        g_pend_count++;
    }
    LeaveCriticalSection(&g_gb_cs);
    if (g_gb_wake) SetEvent(g_gb_wake);
}

static void gb_process_pending(void) {
    GbPendingCmd local[GB_PENDING_MAX];
    int n = 0;
    EnterCriticalSection(&g_gb_cs);
    n = g_pend_count;
    for (int i = 0; i < n; i++) local[i] = g_pend[i];
    g_pend_count = 0;
    LeaveCriticalSection(&g_gb_cs);
    for (int i = 0; i < n; i++) {
        GbState *st = gb_state_of(local[i].hwnd);
        if (st && IsWindow(st->hwnd)) gb_menu_cmd(st, local[i].cmd);
    }
}

static void gb_menu_cmd(GbState *st, int cmd) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    if (cb_policy().gb_lock) {
        cb_notify("广播窗已被教师锁定，学生无法操作");
        return;
    }
    switch (cmd) {
    case IDM_ABOUT:
        MessageBoxW(st->hwnd,
                    L"这个右键菜单是 ClassBuddy 为方便您控制广播全屏和窗口添加的。\n"
                    L"快捷键 Ctrl+Alt+F 可直接切换广播窗口全屏/窗口。",
                    L"ClassBuddy 提示", MB_ICONINFORMATION);
        break;
    case IDM_FULL:
        if (st->fullscreen) {
            cb_win_allow_full(0);
            gb_apply_windowed(st);
        } else {
            cb_win_allow_full(1);
            gb_apply_full(st);
        }
        break;
    case IDM_TOPMOST:
        st->topmost = !st->topmost;
        cb_win_bypass(1);
        SetWindowPos(st->hwnd, st->topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        cb_win_bypass(0);
        break;
    default:
        break;
    }
}

static void gb_show_menu(GbState *st) {
    if (!st || !st->hwnd || !IsWindow(st->hwnd)) return;
    if (cb_policy().gb_lock) {
        cb_notify("广播窗已被教师锁定，学生无法操作");
        return;
    }
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"ClassBuddy 添加的菜单");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (st->fullscreen ? MF_CHECKED : 0),
                IDM_FULL, L"广播窗口全屏");
    AppendMenuW(m, MF_STRING | (st->topmost ? MF_CHECKED : 0),
                IDM_TOPMOST, L"广播窗口置顶");

    POINT pt;
    GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON |
                                TPM_LEFTALIGN | TPM_TOPALIGN,
                             pt.x, pt.y, 0, st->hwnd, NULL);
    DestroyMenu(m);
    if (cmd) gb_post_cmd(st->hwnd, cmd);
}

/* ---------------- 广播窗窗口过程 ---------------- */
static LRESULT CALLBACK gb_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    GbState *st = gb_state_of(h);
    if (!st) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_GETMINMAXINFO: {
        PMINMAXINFO mmi = (PMINMAXINFO)lp;
        mmi->ptMinTrackSize.x = 0;
        mmi->ptMinTrackSize.y = 0;
        return 0;
    }

    case WM_SHOWWINDOW:
        if (wp) {
            if (!st->fullscreen && cb_policy().gb_auto_window) {
                gb_apply_windowed(st);       /* 每次重新显示：回到默认窗口尺寸 */
            } else {
                sync_render_size(st);
            }
        } else {
            gb_allow_once_add(h);            /* 隐藏：放行下一次全屏请求 */
        }
        break;

    case WM_SIZE:
        sync_render_size(st);
        break;

    case WM_CLOSE:
        cb_notify("已拦截关闭广播窗口的操作");
        return 0;

    case WM_SYSCOMMAND: {
        UINT sc = (UINT)(wp & 0xFFF0);
        if (wp == IDM_FULL || wp == IDM_TOPMOST) {
            gb_post_cmd(h, (int)wp);
            return 0;
        }
        if (sc == SC_CLOSE) {
            cb_notify("已拦截关闭广播窗口的操作");
            return 0;
        }
        break;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDM_FULL || id == IDM_TOPMOST) {
            gb_post_cmd(h, id);
            return 0;
        }
        if (id == IDM_TOOL_TOP) {
            gb_post_cmd(h, IDM_TOPMOST);
            return 0;
        }
        if (id == IDM_TOOL_FULL) {
            gb_post_cmd(h, IDM_FULL);
            return 0;
        }
        break;
    }

    case WM_RBUTTONUP:
    case WM_NCRBUTTONUP:
        gb_show_menu(st);
        return 0;

    case WM_CONTEXTMENU:
        if (lp == (LPARAM)-1) {              /* 键盘菜单键 */
            gb_show_menu(st);
            return 0;
        }
        break;

    case WM_DESTROY: {
        WNDPROC orig = st->orig;
        st->hwnd = NULL;
        st->orig = NULL;
        st->render = NULL;
        st->render_orig = NULL;
        st->tool = NULL;
        st->fullscreen = 0;
        st->topmost = 0;
        st->applying = 0;
        if (orig) return CallWindowProcW(orig, h, msg, wp, lp);
        return DefWindowProcW(h, msg, wp, lp);
    }

    default:
        break;
    }

    if (st->orig) return CallWindowProcW(st->orig, h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---------------- 黑屏肃静拦截 ---------------- */
static void blackout_scan(void) {
    static HWND s_last = NULL;
    CbPolicy pol = cb_policy();
    if (!pol.block_blackout) return;

    HWND h = GetTopWindow(NULL);
    while (h) {
        if (IsWindowVisible(h) && cb_win_is_blackout(h)) {
            ShowWindow(h, SW_HIDE);
            if (h != s_last) {
                cb_hlog("已拦截黑屏肃静窗口：%p", (void *)h);
                s_last = h;
            }
        }
        h = GetWindow(h, GW_HWNDNEXT);
    }
}

/* ---------------- 扫描与子类化 ---------------- */
static void gb_scan(void) {
    HWND found[GB_MAX];
    int n = 0;
    HWND h = GetTopWindow(NULL);
    while (h) {
        if (IsWindowVisible(h) && cb_win_is_gb(h)) {
            if (n < GB_MAX) found[n++] = h;
        }
        h = GetWindow(h, GW_HWNDNEXT);
    }
    {
        static int s_last_n = -1;
        if (n != s_last_n) {
            s_last_n = n;
            cb_hlog("gb_scan: 可见广播窗 %d 个", n);
        }
    }

    /* 清理已销毁的窗口槽位 */
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd && !IsWindow(g_gb[i].hwnd)) {
            g_gb[i].hwnd = NULL;
            g_gb[i].render = NULL;
            g_gb[i].render_orig = NULL;
            g_gb[i].tool = NULL;
            g_gb[i].applying = 0;
        }
    }

    /* 新发现的广播窗 */
    for (int i = 0; i < n; i++) {
        HWND w = found[i];
        if (gb_state_of(w)) continue;
        GbState *st = NULL;
        for (int j = 0; j < GB_MAX; j++) {
            if (!g_gb[j].hwnd) { st = &g_gb[j]; break; }
        }
        if (!st) break;

        memset(st, 0, sizeof(*st));
        st->hwnd = w;
        st->orig_style = GetWindowLongW(w, GWL_STYLE);
        st->topmost = (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;

        RECT r;
        GetWindowRect(w, &r);
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int is_full = (r.left == 0 && r.top == 0 &&
                       (r.right - r.left) == sw && (r.bottom - r.top) == sh);

        cb_win_bypass(1);
        st->orig = (WNDPROC)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)gb_wndproc);
        if (!st->orig) {
            cb_win_bypass(0);
            cb_hlog("子类化广播窗失败：%p err=%lu", (void *)w,
                    (unsigned long)GetLastError());
            memset(st, 0, sizeof(*st));
            continue;
        }
        /* 去掉 CS_NOCLOSE：让关闭按钮正常显示；关闭动作由本模块拦截 */
        LONG cls = GetClassLongW(w, GCL_STYLE);
        if (cls & CS_NOCLOSE) SetClassLongW(w, GCL_STYLE, cls & ~CS_NOCLOSE);
        /* 系统菜单追加项（与 JiYuTrainer 一致） */
        {
            HMENU sm = GetSystemMenu(w, FALSE);
            if (sm) {
                AppendMenuW(sm, MF_SEPARATOR, 0, NULL);
                AppendMenuW(sm, MF_STRING, IDM_FULL, L"广播窗口全屏");
                AppendMenuW(sm, MF_STRING, IDM_TOPMOST, L"广播窗口置顶");
                st->sysmenu_added = 1;
            }
        }
        cb_win_bypass(0);

        /* 立即接管渲染子窗 */
        gb_find_children(st);

        cb_hlog("识别到广播窗：%p（%s，样式 0x%08lX）", (void *)w,
                is_full ? "全屏" : "窗口", (unsigned long)st->orig_style);
        cb_notify("检测到教师广播窗口");

        CbPolicy pol = cb_policy();
        if (pol.gb_auto_window) {
            cb_win_allow_full(0);
            gb_apply_windowed(st);       /* 首次统一为 3/4 x 4/5 居中窗口 */
        } else {
            st->fullscreen = is_full;
        }
    }

    /* 已有窗口的维护 */
    int active = 0;
    for (int i = 0; i < GB_MAX; i++) {
        GbState *st = &g_gb[i];
        if (!st->hwnd || !IsWindow(st->hwnd)) continue;
        active++;
        gb_find_children(st);
        if (!st->fullscreen) gb_ensure_style(st);
        sync_render_size(st);
    }
    cb_win_set_gb_founded(active > 0);
}

/* ---------------- 远程命令（ClassKit 共享内存） ---------------- */
static void gb_handle_cmd(void) {
    if (!g_cb.shm) return;
    LONG seq = g_cb.shm->gb_cmd_seq;
    if (seq == g_last_cmd_seq) return;
    g_last_cmd_seq = seq;
    LONG cmd = g_cb.shm->gb_cmd;
    cb_hlog("收到广播窗命令 %ld", (long)cmd);

    GbState *st = NULL;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd && IsWindow(g_gb[i].hwnd)) { st = &g_gb[i]; break; }
    }
    if (st) {
        if (cmd == CB_GB_CMD_FULL) {
            cb_win_allow_full(1);
            gb_apply_full(st);
        } else if (cmd == CB_GB_CMD_WINDOW) {
            cb_win_allow_full(0);
            gb_apply_windowed(st);
        } else if (cmd == CB_GB_CMD_QUERY) {
            g_cb.shm->gb_state = st->fullscreen;
        }
    }
    g_cb.shm->gb_seq_done = seq;
}

/* Ctrl+Alt+F：与右键菜单“广播窗口全屏”完全一致（同样受教师锁定限制） */
static void gb_hotkey_toggle(void) {
    GbState *st = NULL;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd && IsWindow(g_gb[i].hwnd) &&
            IsWindowVisible(g_gb[i].hwnd)) {
            st = &g_gb[i];
            break;
        }
    }
    cb_hlog("快捷键 Ctrl+Alt+F：%s", st ? "切换广播窗全屏/窗口" : "当前没有可见广播窗");
    if (st) gb_menu_cmd(st, IDM_FULL);
}

static DWORD WINAPI gb_thread(LPVOID p) {
    (void)p;
    MSG msg;
    /* 建立本线程消息队列，再注册全局热键（WM_HOTKEY 投递到本线程队列） */
    PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);
    if (RegisterHotKey(NULL, GB_HOTKEY_ID,
                       MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F')) {
        cb_hlog("快捷键 Ctrl+Alt+F 已注册（切换广播窗全屏/窗口）");
    } else {
        cb_hlog("快捷键 Ctrl+Alt+F 注册失败 err=%lu", (unsigned long)GetLastError());
    }
    /* 启动时记录当前请求序号，避免旧状态让新注入的 Hook 立即自我分离 */
    LONG stop_seen = g_cb.shm ? g_cb.shm->hook_stop_req : 0;
    while (g_gb_run) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_HOTKEY && msg.wParam == GB_HOTKEY_ID) {
                gb_hotkey_toggle();
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        /* Agent 请求分离：恢复窗口、卸载全部 hook，然后线程退出；DLL 由 Agent 远端 FreeLibrary */
        if (g_cb.shm && g_cb.shm->hook_stop_req != 0 &&
            g_cb.shm->hook_stop_req != stop_seen) {
            cb_hook_do_detach();
            return 0;
        }
        /* 右键/系统/工具菜单投递来的命令与热键一样在本线程执行 */
        gb_process_pending();
        gb_scan();
        blackout_scan();
        gb_handle_cmd();
        if (g_gb_wake) WaitForSingleObject(g_gb_wake, GB_POLL_MS);
        else Sleep(GB_POLL_MS);
    }
    UnregisterHotKey(NULL, GB_HOTKEY_ID);
    if (g_gb_wake) {
        CloseHandle(g_gb_wake);
        g_gb_wake = NULL;
    }
    return 0;
}

/* 分离清理：恢复广播窗/渲染子窗的原始窗口过程、注销热键、清空状态 */
void cb_gb_detach(void) {
    UnregisterHotKey(NULL, GB_HOTKEY_ID);
    if (g_gb_wake) {
        CloseHandle(g_gb_wake);
        g_gb_wake = NULL;
    }
    cb_win_bypass(1);
    for (int i = 0; i < GB_MAX; i++) {
        GbState *st = &g_gb[i];
        if (!st->hwnd) continue;
        if (IsWindow(st->hwnd)) {
            if (st->render && IsWindow(st->render) && st->render_orig)
                SetWindowLongPtrW(st->render, GWLP_WNDPROC, (LONG_PTR)st->render_orig);
            if (st->orig)
                SetWindowLongPtrW(st->hwnd, GWLP_WNDPROC, (LONG_PTR)st->orig);
        }
        memset(st, 0, sizeof(*st));
    }
    cb_win_bypass(0);
    g_gb_founded = 0;
    if (g_cb.shm) {
        g_cb.shm->hook_ready = 0;
        g_cb.shm->gb_window_found = 0;
        g_cb.shm->gb_state = 0;
    }
    cb_hlog("广播窗监控已分离：窗口过程已恢复、热键已注销");
}

void cb_gb_init(void) {
    if (g_gb_thread) return;
    InitializeCriticalSection(&g_gb_cs);
    g_pend_count = 0;
    if (!g_gb_wake) g_gb_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_gb_run = 1;
    g_gb_thread = CreateThread(NULL, 0, gb_thread, NULL, 0, NULL);
    cb_hlog("广播窗监控线程已启动");
}

void cb_gb_poll(void) {
    gb_handle_cmd();
}

void cb_gb_shutdown(void) {
    if (!g_gb_thread) return;
    g_gb_run = 0;
    WaitForSingleObject(g_gb_thread, 2000);
    CloseHandle(g_gb_thread);
    g_gb_thread = NULL;
    for (int i = 0; i < GB_MAX; i++) {
        if (g_gb[i].hwnd && IsWindow(g_gb[i].hwnd) && g_gb[i].orig) {
            cb_win_bypass(1);
            SetWindowLongPtrW(g_gb[i].hwnd, GWLP_WNDPROC, (LONG_PTR)g_gb[i].orig);
            cb_win_bypass(0);
        }
        memset(&g_gb[i], 0, sizeof(g_gb[i]));
    }
    cb_win_set_gb_founded(0);
    DeleteCriticalSection(&g_gb_cs);
    cb_hlog("广播窗监控已停止");
}
