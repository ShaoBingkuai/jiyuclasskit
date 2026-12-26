/* exec.c —— 命令执行实现（管道捕获 + 超时终止） */
#include "exec.h"
#include "cbproto.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef struct _CB_EXEC_READER {
    HANDLE h;
    char *buf;
    int cap;
    volatile int len;
} CB_EXEC_READER;

static DWORD WINAPI reader_proc(LPVOID p) {
    CB_EXEC_READER *r = (CB_EXEC_READER *)p;
    char tmp[2048];
    DWORD got;
    for (;;) {
        BOOL ok = ReadFile(r->h, tmp, sizeof(tmp), &got, NULL);
        if (!ok || got == 0) break;
        int room = r->cap - r->len - 1;
        if ((int)got > room) got = (DWORD)(room > 0 ? room : 0);
        if (got > 0) {
            memcpy(r->buf + r->len, tmp, (size_t)got);
            r->len += (int)got;
        }
    }
    return 0;
}

int cb_exec(const char *cmd, int timeout_ms, char *out, int outlen, char *err, int errlen) {
    if (!cmd || !cmd[0] || !out || outlen <= 0) return -1;
    if (timeout_ms <= 0) timeout_ms = 30000;
    out[0] = 0;
    if (err && errlen > 0) err[0] = 0;

    char cmdline[CB_MAX_LINE];
    snprintf(cmdline, sizeof(cmdline), "cmd.exe /c %s", cmd);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE ro1 = NULL, wo1 = NULL, ro2 = NULL, wo2 = NULL;
    if (!CreatePipe(&ro1, &wo1, &sa, 0)) return -1;
    if (!CreatePipe(&ro2, &wo2, &sa, 0)) {
        CloseHandle(ro1);
        CloseHandle(wo1);
        return -1;
    }
    /* 读端不允许子进程继承，否则子进程不退出、管道读不到 EOF */
    SetHandleInformation(ro1, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(ro2, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wo1;
    si.hStdError = wo2;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wo1);
    CloseHandle(wo2);
    if (!ok) {
        CloseHandle(ro1);
        CloseHandle(ro2);
        return -1;
    }
    CloseHandle(pi.hThread);

    char junk[256];
    CB_EXEC_READER r1;
    CB_EXEC_READER r2b;
    CB_EXEC_READER *r2;
    r1.h = ro1; r1.buf = out; r1.cap = outlen; r1.len = 0;
    if (err && errlen > 0) {
        r2 = &r2b;
        r2->h = ro2; r2->buf = err; r2->cap = errlen; r2->len = 0;
    } else {
        r2 = &r2b;
        r2->h = ro2; r2->buf = junk; r2->cap = sizeof(junk); r2->len = 0;
    }

    HANDLE t1 = CreateThread(NULL, 0, reader_proc, &r1, 0, NULL);
    HANDLE t2 = CreateThread(NULL, 0, reader_proc, r2, 0, NULL);

    DWORD wr = WaitForSingleObject(pi.hProcess, (DWORD)timeout_ms);
    int timed_out = (wr == WAIT_TIMEOUT);
    if (timed_out) TerminateProcess(pi.hProcess, 1);

    if (t1) WaitForSingleObject(t1, INFINITE);
    if (t2) WaitForSingleObject(t2, INFINITE);
    if (t1) CloseHandle(t1);
    if (t2) CloseHandle(t2);

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(ro1);
    CloseHandle(ro2);

    /* 收尾 NUL（长度由读者保证 < cap-1，双保险） */
    int l1 = r1.len; if (l1 > outlen - 1) l1 = outlen - 1;
    out[l1] = 0;
    if (err && errlen > 0) {
        int l2 = r2b.len; if (l2 > errlen - 1) l2 = errlen - 1;
        err[l2] = 0;
    }
    return timed_out ? -2 : (int)code;
}

/* ---------------- 流式执行（实时回调 stdout/stderr） ---------------- */
static int pipe_drain_once(HANDLE h, int is_err, CbExecChunk cb, void *ctx, int *eof) {
    if (*eof) return 0;
    DWORD avail = 0;
    if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) *eof = 1;
        return 0;
    }
    if (avail == 0) return 0;
    char buf[2048];
    if (avail > (DWORD)sizeof(buf)) avail = (DWORD)sizeof(buf);
    DWORD got = 0;
    if (!ReadFile(h, buf, avail, &got, NULL) || got == 0) {
        *eof = 1;
        return 0;
    }
    if (cb) cb(ctx, is_err, buf, (int)got);
    return 1;
}

int cb_exec_stream(const char *cmd, int timeout_ms, CbExecChunk cb, void *ctx) {
    if (!cmd || !cmd[0] || !cb) return -1;
    char cmdline[CB_MAX_LINE];
    snprintf(cmdline, sizeof(cmdline), "cmd.exe /c %s", cmd);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE ro1 = NULL, wo1 = NULL, ro2 = NULL, wo2 = NULL;
    if (!CreatePipe(&ro1, &wo1, &sa, 0)) return -1;
    if (!CreatePipe(&ro2, &wo2, &sa, 0)) {
        CloseHandle(ro1);
        CloseHandle(wo1);
        return -1;
    }
    SetHandleInformation(ro1, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(ro2, HANDLE_FLAG_INHERIT, 0);
    HANDLE hIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, 0, NULL);

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = (hIn != INVALID_HANDLE_VALUE) ? hIn : NULL;
    si.hStdOutput = wo1;
    si.hStdError = wo2;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wo1);
    CloseHandle(wo2);
    if (hIn != INVALID_HANDLE_VALUE) CloseHandle(hIn);
    if (!ok) {
        CloseHandle(ro1);
        CloseHandle(ro2);
        return -1;
    }
    CloseHandle(pi.hThread);

    int eof1 = 0, eof2 = 0, exited = 0, timed_out = 0, idle_exit = 0;
    DWORD start = GetTickCount();
    for (;;) {
        int did = 0;
        did += pipe_drain_once(ro1, 0, cb, ctx, &eof1);
        did += pipe_drain_once(ro2, 1, cb, ctx, &eof2);
        if (!exited) {
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
                exited = 1;
            } else if (timeout_ms > 0 &&
                       (int)(GetTickCount() - start) >= timeout_ms) {
                timed_out = 1;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                exited = 1;
            }
        }
        if (exited) {
            if (eof1 && eof2) break;
            if (!did) {
                if (++idle_exit >= 15) break;   /* 进程已退出且管道无新数据 */
                Sleep(10);
            } else {
                idle_exit = 0;
            }
            continue;
        }
        if (!did) Sleep(15);
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(ro1);
    CloseHandle(ro2);
    if (timed_out) return -2;
    return (int)code;
}