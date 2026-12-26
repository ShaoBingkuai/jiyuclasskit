/* cbctx.c - Hook DLL 上下文实现 */
#include "cbctx.h"
#define WIN32_LEAN_AND_MEAN
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

CbCtx g_cb;
volatile LONG g_hook_ready = 0;

#define CB_PIPE_NAME "\\\\.\\pipe\\ClassBuddyPipe"

int cb_ctx_init(void) {
    if (g_cb.initialized) return g_cb.shm != NULL;
    g_cb.initialized = 1;
    InitializeCriticalSection(&g_cb.cs);
    g_cb.pipe = INVALID_HANDLE_VALUE;

    g_cb.shm_map = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, CB_SHARED_NAME);
    if (g_cb.shm_map) {
        g_cb.shm = (CbShared *)MapViewOfFile(g_cb.shm_map, FILE_MAP_READ | FILE_MAP_WRITE,
                                             0, 0, sizeof(CbShared));
        if (g_cb.shm && g_cb.shm->magic != CB_SHARED_MAGIC) {
            UnmapViewOfFile(g_cb.shm);
            g_cb.shm = NULL;
        }
    }
    cb_hlog("ctx init shm=%s", g_cb.shm ? "ok" : "missing");
    return g_cb.shm != NULL;
}

void cb_ctx_free(void) {
    if (!g_cb.initialized) return;
    if (g_cb.pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_cb.pipe);
        g_cb.pipe = INVALID_HANDLE_VALUE;
    }
    if (g_cb.shm) {
        UnmapViewOfFile(g_cb.shm);
        g_cb.shm = NULL;
    }
    if (g_cb.shm_map) {
        CloseHandle(g_cb.shm_map);
        g_cb.shm_map = NULL;
    }
    g_cb.initialized = 0;
}

CbPolicy cb_policy(void) {
    CbPolicy p;
    /* 默认策略：保守优先。反监视/设备屏蔽会改动极域自身的 DC 与驱动访问，
       确认稳定前默认关闭，避免把极域直接搞坏 */
    p.gb_lock = 0;
    p.gb_auto_window = 1;
    p.block_power = 1;
    p.ask_exec = 1;
    p.block_exec = 2;
    p.block_input = 1;
    p.block_devices = 0;
    p.fake_desktop = 0;
    p.block_blackout = 1;
    p.block_close = 1;
    if (!g_cb.shm) return p;
    p.gb_lock = g_cb.shm->policy[0];
    p.gb_auto_window = g_cb.shm->policy[1];
    p.block_power = g_cb.shm->policy[2];
    p.ask_exec = g_cb.shm->policy[3];
    p.block_exec = g_cb.shm->policy[4];
    p.block_input = g_cb.shm->policy[5];
    p.block_devices = g_cb.shm->policy[6];
    p.fake_desktop = g_cb.shm->policy[7];
    p.block_blackout = g_cb.shm->policy[8];
    p.block_close = g_cb.shm->policy[9];
    return p;
}

/* 确保管道已连接（调用方持有 g_cb.cs） */
static int pipe_ensure(void) {
    if (g_cb.pipe != INVALID_HANDLE_VALUE) return 1;
    HANDLE h = CreateFileA(CB_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    g_cb.pipe = h;
    return 1;
}

static void pipe_drop(void) {
    if (g_cb.pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_cb.pipe);
        g_cb.pipe = INVALID_HANDLE_VALUE;
    }
}

/* 读一整行（阻塞，带超时）；成功返回 1 */
static int pipe_read_line(char *out, int outlen) {
    int n = 0;
    while (n < outlen - 1) {
        char c;
        DWORD got = 0;
        if (!ReadFile(g_cb.pipe, &c, 1, &got, NULL) || got == 0) return 0;
        if (c == '\n') break;
        if (c == '\r') continue;
        out[n++] = c;
    }
    out[n] = 0;
    return 1;
}

int cb_prompt(const char *kind, const char *text) {
    if (!g_cb.initialized) cb_ctx_init();
    char line[1024];
    int allow = 0;

    EnterCriticalSection(&g_cb.cs);
    if (pipe_ensure()) {
        int n = _snprintf(line, sizeof(line), "PROMPT|%s|%s\n",
                          kind ? kind : "exec", text ? text : "");
        if (n > 0) {
            DWORD wrote = 0;
            if (WriteFile(g_cb.pipe, line, (DWORD)strlen(line), &wrote, NULL)) {
                char resp[64];
                if (pipe_read_line(resp, sizeof(resp)) && !_stricmp(resp, "ALLOW")) {
                    allow = 1;
                }
            } else {
                pipe_drop();
            }
        }
    }
    LeaveCriticalSection(&g_cb.cs);
    cb_hlog("prompt %s -> %s", kind ? kind : "?", allow ? "ALLOW" : "DENY");
    return allow;
}

void cb_notify(const char *text) {
    if (!g_cb.initialized) cb_ctx_init();
    if (!text) return;
    EnterCriticalSection(&g_cb.cs);
    if (pipe_ensure()) {
        char line[1024];
        _snprintf(line, sizeof(line), "NOTIFY|%s\n", text);
        DWORD wrote = 0;
        if (!WriteFile(g_cb.pipe, line, (DWORD)strlen(line), &wrote, NULL)) {
            pipe_drop();
        }
    }
    LeaveCriticalSection(&g_cb.cs);
}

void cb_hlog(const char *fmt, ...) {
    char msg[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);

    /* 优先写到 DLL 所在目录（部署包目录），找不到再退回 %TEMP% */
    char path[MAX_PATH] = "";
    char alt[MAX_PATH] = "";
    HMODULE self = GetModuleHandleA("ClassBuddyHook.dll");
    DWORD n = self ? GetModuleFileNameA(self, path, MAX_PATH) : 0;
    char *slash = n ? strrchr(path, '\\') : NULL;
    if (slash) {
        *(slash + 1) = 0;
        lstrcatA(path, "ClassBuddyHook.log");
    } else {
        path[0] = 0;
    }

    HANDLE f = INVALID_HANDLE_VALUE;
    if (path[0]) {
        /* 允许多线程/多句柄同时追加，避免并发写日志时落到备用文件导致丢行 */
        f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (f == INVALID_HANDLE_VALUE) {
        DWORD m = GetTempPathA(MAX_PATH, alt);
        if (m == 0 || m >= MAX_PATH - 32) return;
        lstrcatA(alt, "ClassBuddyHook.log");
        f = CreateFileA(alt, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
    }
    char out[1024];
    int len = _snprintf(out, sizeof(out), "[%02d:%02d:%02d.%03d][%lu] %s\r\n",
                        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                        (unsigned long)GetCurrentProcessId(), msg);
    if (len > 0) {
        DWORD wrote = 0;
        WriteFile(f, out, (DWORD)len, &wrote, NULL);
    }
    CloseHandle(f);
}