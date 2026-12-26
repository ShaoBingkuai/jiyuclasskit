/* net.c —— TCP 连接实现 */
#include "net.h"
#include "cbproto.h"
#include "util.h"
#include <stdio.h>
#include <string.h>

struct CbNet {
    SOCKET sock;
    char ip[64];
    int port;
    volatile LONG connected;
    CRITICAL_SECTION lock;
    volatile DWORD last_recv;      /* GetTickCount */
    HANDLE thread;
    DWORD recv_tid;
    CbNetOnRecv on_recv;
    void *ctx;
    char buf[CB_MAX_LINE + 8];
    int len;
};

static CRITICAL_SECTION g_wsa_cs;
static int g_init_done = 0;

static void ensure_wsa(void) {
    if (g_init_done) return;
    InitializeCriticalSection(&g_wsa_cs);
    g_init_done = 1;
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
}

static DWORD WINAPI recv_thread(LPVOID p) {
    CbNet *n = (CbNet *)p;
    char tmp[4096];
    while (n->connected) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(n->sock, &fds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 400000;
        int sel = select(0, &fds, NULL, NULL, &tv);
        if (sel < 0) break;
        if (sel == 0) continue;
        int got = recv(n->sock, tmp, sizeof(tmp), 0);
        if (got <= 0) break;                    /* 断开 */
        n->last_recv = GetTickCount();
        for (int i = 0; i < got; i++) {
            char c = tmp[i];
            if (c == '\n') {
                n->buf[n->len] = 0;
                int l = n->len;
                n->len = 0;
                while (l > 0 && (n->buf[l - 1] == '\r' || n->buf[l - 1] == ' ')) {
                    n->buf[--l] = 0;
                }
                if (l > 0 && n->on_recv) n->on_recv(n->ctx, n->buf);
            } else if (n->len < CB_MAX_LINE) {
                n->buf[n->len++] = c;
            } else {
                n->len = 0;                     /* 行超长，丢弃保护 */
            }
        }
    }
    return 0;
}

CbNet *cb_net_create(const char *ip, int port) {
    ensure_wsa();
    CbNet *n = (CbNet *)calloc(1, sizeof(CbNet));
    if (!n) return NULL;
    n->sock = INVALID_SOCKET;
    n->connected = 0;
    InitializeCriticalSection(&n->lock);
    strncpy(n->ip, ip ? ip : "127.0.0.1", sizeof(n->ip) - 1);
    n->ip[sizeof(n->ip) - 1] = 0;
    n->port = port;
    return n;
}

void cb_net_free(CbNet *n) {
    if (!n) return;
    cb_net_disconnect(n);
    DeleteCriticalSection(&n->lock);
    free(n);
}

static void join_recv_locked(CbNet *n) {
    if (n->thread) {
        if (GetCurrentThreadId() != n->recv_tid) {
            WaitForSingleObject(n->thread, 2000);
        }
        CloseHandle(n->thread);
        n->thread = NULL;
        n->recv_tid = 0;
    }
}

int cb_net_try_connect(CbNet *n) {
    EnterCriticalSection(&n->lock);
    if (n->sock != INVALID_SOCKET) {
        int ok = n->connected ? 1 : 0;
        LeaveCriticalSection(&n->lock);
        return ok;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        LeaveCriticalSection(&n->lock);
        return 0;
    }
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)n->port);
    if (InetPtonA(AF_INET, n->ip, &a.sin_addr) != 1) {
        closesocket(s);
        LeaveCriticalSection(&n->lock);
        cb_log("服务器地址无效：%s", n->ip);
        return 0;
    }
    WSASetLastError(0);
    int cr = connect(s, (struct sockaddr *)&a, sizeof(a));
    if (cr == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(s, &w);
            struct timeval tv;
            tv.tv_sec = 2;
            tv.tv_usec = 0;
            if (select(0, NULL, &w, NULL, &tv) <= 0) {
                closesocket(s);
                LeaveCriticalSection(&n->lock);
                return 0;
            }
            int soerr = 0, l = sizeof(soerr);
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &l);
            if (soerr != 0) {
                closesocket(s);
                LeaveCriticalSection(&n->lock);
                return 0;
            }
        } else {
            closesocket(s);
            LeaveCriticalSection(&n->lock);
            return 0;
        }
    }
    mode = 0;
    ioctlsocket(s, FIONBIO, &mode);
    int nd = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nd, sizeof(nd));
    n->sock = s;
    n->last_recv = GetTickCount();
    InterlockedExchange(&n->connected, 1);
    LeaveCriticalSection(&n->lock);
    return 1;
}

void cb_net_disconnect(CbNet *n) {
    if (!n) return;
    EnterCriticalSection(&n->lock);
    InterlockedExchange(&n->connected, 0);
    if (n->sock != INVALID_SOCKET) {
        closesocket(n->sock);
        n->sock = INVALID_SOCKET;
    }
    join_recv_locked(n);      /* 等旧收包线程退出，防止与新连接抢 socket */
    LeaveCriticalSection(&n->lock);
}

int cb_net_connected(CbNet *n) {
    return n && n->connected ? 1 : 0;
}

int cb_net_send(CbNet *n, const char *line) {
    if (!n || !line) return 0;
    EnterCriticalSection(&n->lock);
    int ok = 0;
    if (n->sock != INVALID_SOCKET && n->connected) {
        const char *p = line;
        int left = (int)strlen(line);
        int fail = 0;
        while (left > 0) {
            int s = send(n->sock, p, left, 0);
            if (s <= 0) { fail = 1; break; }
            p += s;
            left -= s;
        }
        int e = fail ? -1 : send(n->sock, "\n", 1, 0);
        if (e != 1) fail = 1;
        if (fail) {
            InterlockedExchange(&n->connected, 0);
            closesocket(n->sock);
            n->sock = INVALID_SOCKET;
        } else {
            ok = 1;
        }
    }
    LeaveCriticalSection(&n->lock);
    return ok;
}

void cb_net_start_recv(CbNet *n, CbNetOnRecv on_recv, void *ctx) {
    if (!n) return;
    EnterCriticalSection(&n->lock);
    join_recv_locked(n);      /* 确保旧线程已回收 */
    n->on_recv = on_recv;
    n->ctx = ctx;
    n->len = 0;
    n->thread = CreateThread(NULL, 0, recv_thread, n, 0, &n->recv_tid);
    LeaveCriticalSection(&n->lock);
}

DWORD cb_net_last_recv_ms(CbNet *n) {
    return n ? n->last_recv : 0;
}

const char *cb_net_ip(CbNet *n) {
    return n ? n->ip : "";
}

int cb_net_port(CbNet *n) {
    return n ? n->port : 0;
}