/* bridge.c - 共享内存 + 命名管道服务 + 学生提示框 */
#include "bridge.h"
#include "util.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define CB_PIPE_NAME "\\\\.\\pipe\\ClassBuddyPipe"

static HANDLE g_map = NULL;
static CbShared *g_shm = NULL;
static HANDLE g_stop_evt = NULL;
static HANDLE g_thread = NULL;
static CbBridgeNotify g_notify = NULL;
static volatile LONG g_busy = 0;

/* MessageBoxTimeoutW：user32 未公开导出，动态获取，失败回退 MessageBoxW */
typedef int (WINAPI *PfnMessageBoxTimeoutW)(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

static int ask_yes_no(const wchar_t *text) {
    static PfnMessageBoxTimeoutW mb_to = NULL;
    static int resolved = 0;
    if (!resolved) {
        resolved = 1;
        HMODULE u = GetModuleHandleW(L"user32.dll");
        if (u) mb_to = (PfnMessageBoxTimeoutW)GetProcAddress(u, "MessageBoxTimeoutW");
    }
    wchar_t body[1200];
    _snwprintf(body, 1200,
               L"%ls\n\n这是 ClassBuddy 的反控制提示。\n"
               L"选择「是」允许教师端继续操作，选择「否」拒绝。", text);
    if (mb_to) {
        int r = mb_to(NULL, body, L"ClassBuddy 反控制提示",
                      MB_ICONWARNING | MB_YESNO | MB_TOPMOST | MB_SETFOREGROUND,
                      0, 30000);
        return r == IDYES;
    }
    return MessageBoxW(NULL, body, L"ClassBuddy 反控制提示",
                       MB_ICONWARNING | MB_YESNO | MB_TOPMOST | MB_SETFOREGROUND) == IDYES;
}

static void u8_to_wide(const char *u8, wchar_t *out, int outchars) {
    out[0] = 0;
    if (!u8) return;
    MultiByteToWideChar(CP_UTF8, 0, u8, -1, out, outchars);
}

/* ---------------- 管道服务 ---------------- */
static void handle_line(const char *line, char *reply, int replylen) {
    reply[0] = 0;
    if (!strncmp(line, "PROMPT|", 7)) {
        /* PROMPT|kind|text */
        const char *rest = line + 7;
        const char *bar = strchr(rest, '|');
        const char *text = bar ? bar + 1 : rest;
        char kind[32] = "exec";
        if (bar) {
            int n = (int)(bar - rest);
            if (n > 31) n = 31;
            memcpy(kind, rest, (size_t)n);
            kind[n] = 0;
        }
        wchar_t wtext[1000];
        u8_to_wide(text, wtext, 1000);
        cb_log("[提示] %s：%s", kind, text);
        int allow = ask_yes_no(wtext);
        cb_log("[提示] 学生选择：%s", allow ? "允许" : "拒绝");
        if (g_notify) {
            char nv[1200];
            _snprintf(nv, sizeof(nv), "%s：%s", allow ? "允许" : "拒绝", text);
            g_notify(nv);
        }
        strcpy(reply, allow ? "ALLOW" : "DENY");

    } else if (!strncmp(line, "NOTIFY|", 7)) {
        const char *text = line + 7;
        cb_log("[Hook] %s", text);
        if (g_notify) g_notify(text);
        strcpy(reply, "OK");

    } else {
        strcpy(reply, "ERR");
    }
}

static DWORD WINAPI pipe_thread(LPVOID p) {
    (void)p;
    char buf[2048];
    while (WaitForSingleObject(g_stop_evt, 0) != WAIT_OBJECT_0) {
        HANDLE pipe = CreateNamedPipeA(
            CB_PIPE_NAME,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            4096, 4096, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) {
            cb_log("创建管道失败：%lu", (unsigned long)GetLastError());
            Sleep(2000);
            continue;
        }
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        BOOL ok = ConnectNamedPipe(pipe, NULL);
        if (!ok && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            continue;
        }
        cb_log("Hook 已连接管道");

        int n = 0;
        char c;
        DWORD got = 0;
        while (ReadFile(pipe, &c, 1, &got, NULL) && got == 1) {
            if (c == '\n') {
                buf[n] = 0;
                char reply[256];
                handle_line(buf, reply, sizeof(reply));
                char out[300];
                int len = _snprintf(out, sizeof(out), "%s\n", reply);
                DWORD wrote = 0;
                WriteFile(pipe, out, (DWORD)len, &wrote, NULL);
                n = 0;
            } else if (n < (int)sizeof(buf) - 1) {
                buf[n++] = c;
            } else {
                n = 0;
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        cb_log("Hook 管道断开");
    }
    return 0;
}

/* ---------------- 生命周期 ---------------- */
int cb_bridge_start(CbBridgeNotify notify) {
    g_notify = notify;
    g_stop_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_stop_evt) return 0;

    g_map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                               (DWORD)sizeof(CbShared), CB_SHARED_NAME);
    if (g_map) {
        g_shm = (CbShared *)MapViewOfFile(g_map, FILE_MAP_READ | FILE_MAP_WRITE,
                                          0, 0, sizeof(CbShared));
        if (g_shm) {
            memset(g_shm, 0, sizeof(CbShared));
            g_shm->magic = CB_SHARED_MAGIC;
            /* 默认策略（与 cbctx.c / cbnet.py 保持一致：反监视与设备屏蔽先关） */
            CbPolicy d;
            d.gb_lock = 0;
            d.gb_auto_window = 1;
            d.block_power = 1;
            d.ask_exec = 1;
            d.block_exec = 2;
            d.block_input = 1;
            d.block_devices = 0;
            d.fake_desktop = 0;
            d.block_blackout = 1;
            d.block_close = 1;
            cb_bridge_set_policy(&d);
        }
    }
    if (!g_shm) cb_log("共享内存创建失败，Hook 将使用默认策略");

    g_thread = CreateThread(NULL, 0, pipe_thread, NULL, 0, NULL);
    cb_log("桥接服务已启动（管道 + 共享内存）");
    return 1;
}

void cb_bridge_stop(void) {
    if (g_stop_evt) SetEvent(g_stop_evt);
    if (g_thread) {
        /* 中断阻塞中的 ConnectNamedPipe */
        HANDLE h = CreateFileA(CB_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    if (g_shm) {
        g_shm->hook_ready = 0;
        UnmapViewOfFile(g_shm);
        g_shm = NULL;
    }
    if (g_map) {
        CloseHandle(g_map);
        g_map = NULL;
    }
    if (g_stop_evt) {
        CloseHandle(g_stop_evt);
        g_stop_evt = NULL;
    }
}

void cb_bridge_set_policy(const CbPolicy *p) {
    if (!g_shm || !p) return;
    g_shm->policy[0] = p->gb_lock;
    g_shm->policy[1] = p->gb_auto_window;
    g_shm->policy[2] = p->block_power;
    g_shm->policy[3] = p->ask_exec;
    g_shm->policy[4] = p->block_exec;
    g_shm->policy[5] = p->block_input;
    g_shm->policy[6] = p->block_devices;
    g_shm->policy[7] = p->fake_desktop;
    g_shm->policy[8] = p->block_blackout;
    g_shm->policy[9] = p->block_close;
}

void cb_bridge_gb_cmd(int cmd) {
    if (!g_shm) return;
    InterlockedExchange(&g_busy, 1);
    g_shm->gb_cmd = cmd;
    InterlockedIncrement(&g_shm->gb_cmd_seq);
    InterlockedExchange(&g_busy, 0);
}

void cb_bridge_gb_state(int *fullscreen, int *window_found, int *lock, int *hook_ready) {
    if (!g_shm) {
        if (fullscreen) *fullscreen = 0;
        if (window_found) *window_found = 0;
        if (lock) *lock = 0;
        if (hook_ready) *hook_ready = 0;
        return;
    }
    if (fullscreen) *fullscreen = g_shm->gb_state;
    if (window_found) *window_found = g_shm->gb_window_found;
    if (lock) *lock = g_shm->policy[0];
    if (hook_ready) *hook_ready = g_shm->hook_ready;
}

long cb_bridge_request_hook_stop(void) {
    if (!g_shm) return 0;
    LONG seq = InterlockedIncrement((volatile LONG *)&g_shm->hook_stop_req);
    return (long)seq;
}

int cb_bridge_hook_stop_done(long seq) {
    if (!g_shm) return 0;
    return seq > 0 && (long)g_shm->hook_stop_done >= seq;
}

int cb_bridge_hook_ready(void) {
    return g_shm != NULL && g_shm->hook_ready != 0;
}