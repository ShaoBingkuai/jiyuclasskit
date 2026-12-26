/* util.c —— 日志与字符串小工具实现 */
#include "util.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static CRITICAL_SECTION g_log_cs;
static int g_log_ready = 0;

/* 优先写到 exe 同目录（部署包目录，便于学生/老师直接找到），失败再退回 %TEMP% */
static void log_to_file(const char *line) {
    char path[MAX_PATH] = "";
    char alt[MAX_PATH] = "";
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    char *slash = n ? strrchr(path, '\\') : NULL;
    if (slash && (size_t)(slash - path) + 32 < MAX_PATH) {
        *(slash + 1) = 0;
        lstrcatA(path, "ClassBuddyAgent.log");
    } else {
        path[0] = 0;
    }

    HANDLE f = INVALID_HANDLE_VALUE;
    if (path[0]) {
        f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (f == INVALID_HANDLE_VALUE) {
        DWORD m = GetTempPathA(MAX_PATH, alt);
        if (m == 0 || m >= MAX_PATH - 32) return;
        lstrcatA(alt, "ClassBuddyAgent.log");
        f = CreateFileA(alt, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
    }
    DWORD wrote = 0;
    WriteFile(f, line, (DWORD)lstrlenA(line), &wrote, NULL);
    WriteFile(f, "\r\n", 2, &wrote, NULL);
    CloseHandle(f);
}

void cb_log(const char *fmt, ...) {
    if (!g_log_ready) {
        InitializeCriticalSection(&g_log_cs);
        g_log_ready = 1;
    }
    char msg[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[1400];
    _snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s",
              st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    EnterCriticalSection(&g_log_cs);
    if (GetStdHandle(STD_OUTPUT_HANDLE)) printf("%s\n", line);
    fflush(stdout);
    log_to_file(line);
    LeaveCriticalSection(&g_log_cs);
}

wchar_t *cb_wide_from_u8(const char *u8) {
    if (!u8) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

char *cb_u8_from_wide(const wchar_t *w) {
    if (!w) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *s = (char *)malloc((size_t)n);
    if (!s) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

unsigned int cb_fnv1a(const char *s) {
    unsigned int h = 2166136261u;
    while (s && *s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

void cb_get_hostname(char *out, int outlen) {
    wchar_t w[128] = {0};
    DWORD n = 127;
    if (!GetComputerNameW(w, &n)) lstrcpyW(w, L"unknown");
    char *s = cb_u8_from_wide(w);
    if (s) {
        strncpy(out, s, (size_t)outlen - 1);
        out[outlen - 1] = 0;
        free(s);
    } else {
        out[0] = 0;
    }
}

void cb_get_user(char *out, int outlen) {
    wchar_t w[128] = {0};
    DWORD n = 127;
    if (!GetUserNameW(w, &n)) lstrcpyW(w, L"unknown");
    char *s = cb_u8_from_wide(w);
    if (s) {
        strncpy(out, s, (size_t)outlen - 1);
        out[outlen - 1] = 0;
        free(s);
    } else {
        out[0] = 0;
    }
}

void cb_make_agent_id(char *out, int outlen, int with_pid) {
    char host[128] = "";
    char user[128] = "";
    char combo[320];
    cb_get_hostname(host, sizeof(host));
    cb_get_user(user, sizeof(user));
    snprintf(combo, sizeof(combo), "cb|%s|%s", host, user);
    unsigned int h = cb_fnv1a(combo);
    if (with_pid) {
        snprintf(out, (size_t)outlen, "cb-%08x-p%lu", h, (unsigned long)GetCurrentProcessId());
    } else {
        snprintf(out, (size_t)outlen, "cb-%08x", h);
    }
}