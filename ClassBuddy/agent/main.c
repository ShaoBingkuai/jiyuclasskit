/* main.c —— ClassBuddyAgent（P0 调试版）
 *
 * 用法：ClassBuddyAgent.exe [服务器IP] [端口] [-test]
 *   -test  机器指纹追加 PID（本机多实例联调用）
 * 控制台命令：q=退出
 *
 * 职责：连接 ClassKit、注册、心跳、断线重连、
 *       执行指令并回传结果（exec / exec_result）。
 * 课堂交流已移除，消息下发后续由独立网站实现。
 */
#include "cbproto.h"
#include "util.h"
#include "net.h"
#include "exec.h"
#include "json.h"
#include "bridge.h"
#include "watch.h"
#include "inject.h"
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <conio.h>

static CbNet *g_net;
static CbPolicy g_policy;
static volatile LONG g_seq = 1;

/* ---------- Hook 事件上报给 ClassKit ---------- */
static void on_hook_notify(const char *text) {
    if (!text) return;
    char esc[1400];
    char line[1600];
    cb_json_escape(text, esc, sizeof(esc));
    _snprintf(line, sizeof(line), "{\"type\":\"%s\",\"text\":\"%s\"}", CB_T_NOTIFY, esc);
    cb_net_send(g_net, line);
}

/* ---------- Hook 注入状态上报（ClassKit 受控列：已注入/未注入） ---------- */
static void on_watch_state(int injected, int enabled) {
    char line[256];
    _snprintf(line, sizeof(line),
              "{\"type\":\"%s\",\"injected\":%d,\"enabled\":%d,\"hook_ready\":%d,\"pid\":%lu}",
              CB_T_HOOK_STATE, injected ? 1 : 0, enabled ? 1 : 0,
              cb_bridge_hook_ready(), cb_watch_pid());
    cb_net_send(g_net, line);
    cb_log("状态上报：injected=%d enabled=%d", injected, enabled);
}

/* ---------- 指令结果回传 ---------- */
static void send_exec_result(long seq, int code, const char *out, const char *err) {
    static char line[CB_MAX_LINE + 512];
    if (!out) out = "";
    if (!err) err = "";
    char *p = line;
    int left = (int)sizeof(line);
    int n;
#define _CHK do { if (n < 0 || n >= left) return; p += n; left -= n; } while (0)
    n = _snprintf(p, left, "{\"type\":\"%s\",\"seq\":%ld,\"exit\":%d,\"out\":\"",
                  CB_T_EXEC_RESULT, seq, code); _CHK;
    n = cb_json_escape(out, p, left); _CHK;
    n = _snprintf(p, left, "\",\"err\":\""); _CHK;
    n = cb_json_escape(err, p, left); _CHK;
#undef _CHK
    if (left < 4) return;
    memcpy(p, "\"}", 3);   /* 引号、花括号、NUL */
    cb_net_send(g_net, line);
}

/* ---------- 流式执行（单台终端实时回传） ---------- */
typedef struct ExecStreamJob {
    long seq;
    int timeout_ms;
    char cmd[4096];
} ExecStreamJob;

static void b64_encode(const unsigned char *in, int len, char *out) {
    static const char *tbl =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int i = 0, o = 0;
    while (i + 2 < len) {
        unsigned int v = ((unsigned int)in[i] << 16) |
                         ((unsigned int)in[i + 1] << 8) | in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = tbl[(v >> 6) & 63];
        out[o++] = tbl[v & 63];
        i += 3;
    }
    if (i < len) {
        int rem = len - i;
        unsigned int v = (unsigned int)in[i] << 16;
        if (rem == 2) v |= (unsigned int)in[i + 1] << 8;
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (rem == 2) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = 0;
}

static void on_exec_chunk(void *ctx, int is_err, const char *data, int len) {
    ExecStreamJob *job = (ExecStreamJob *)ctx;
    if (!job || len <= 0) return;
    int n = len > 2048 ? 2048 : len;
    char b64[4096];
    b64_encode((const unsigned char *)data, n, b64);
    size_t cap = (size_t)n * 2 + 512;
    char *line = (char *)malloc(cap);
    if (!line) return;
    _snprintf(line, cap,
              "{\"type\":\"%s\",\"seq\":%ld,\"stream\":\"%s\",\"cp\":%lu,\"data\":\"%s\"}",
              CB_T_EXEC_CHUNK, job->seq, is_err ? "err" : "out",
              (unsigned long)GetOEMCP(), b64);
    cb_net_send(g_net, line);
    free(line);
}

static DWORD WINAPI exec_stream_worker(LPVOID p) {
    ExecStreamJob *job = (ExecStreamJob *)p;
    if (!job) return 0;
    cb_log("执行指令[%ld]：%s", job->seq, job->cmd);
    int code = cb_exec_stream(job->cmd, job->timeout_ms, on_exec_chunk, job);
    cb_log("执行完毕[%ld]：exit=%d", job->seq, code);
    char line[256];
    _snprintf(line, sizeof(line),
              "{\"type\":\"%s\",\"seq\":%ld,\"exit\":%d,\"out\":\"\",\"err\":\"\",\"streamed\":1}",
              CB_T_EXEC_RESULT, job->seq, code);
    cb_net_send(g_net, line);
    free(job);
    return 0;
}

/* ---------- 收包分发（在收包线程内执行） ---------- */
static void on_recv(void *ctx, const char *line) {
    (void)ctx;
    char type[32];
    if (!cb_json_get_str(line, "type", type, sizeof(type))) return;

    if (!strcmp(type, CB_T_HELLO_ACK)) {
        g_policy.gb_lock = (int)cb_json_get_int(line, "gb_lock", g_policy.gb_lock);
        g_policy.gb_auto_window = (int)cb_json_get_int(line, "gb_auto_window", g_policy.gb_auto_window);
        g_policy.block_power = (int)cb_json_get_int(line, "block_power", g_policy.block_power);
        g_policy.ask_exec = (int)cb_json_get_int(line, "ask_exec", g_policy.ask_exec);
        g_policy.block_exec = (int)cb_json_get_int(line, "block_exec", g_policy.block_exec);
        g_policy.block_input = (int)cb_json_get_int(line, "block_input", g_policy.block_input);
        g_policy.block_devices = (int)cb_json_get_int(line, "block_devices", g_policy.block_devices);
        g_policy.fake_desktop = (int)cb_json_get_int(line, "fake_desktop", g_policy.fake_desktop);
        g_policy.block_blackout = (int)cb_json_get_int(line, "block_blackout", g_policy.block_blackout);
        g_policy.block_close = (int)cb_json_get_int(line, "block_close", g_policy.block_close);
        cb_bridge_set_policy(&g_policy);
        cb_log("注册成功（策略 gb_lock=%d block_exec=%d fake_desktop=%d 黑屏拦截=%d）",
               g_policy.gb_lock, g_policy.block_exec, g_policy.fake_desktop,
               g_policy.block_blackout);

    } else if (!strcmp(type, CB_T_PONG)) {
        /* 心跳回包，无需处理 */

    } else if (!strcmp(type, CB_T_EXEC)) {
        char cmd[4096];
        if (!cb_json_get_str(line, "cmd", cmd, sizeof(cmd))) return;
        long seq = cb_json_get_int(line, "seq", 0);
        int timeout_sec = (int)cb_json_get_int(line, "timeout", 30);
        int stream = (int)cb_json_get_int(line, "stream", 0);
        if (stream) {
            /* 流式执行放到独立线程，收包线程继续处理心跳/后续消息 */
            ExecStreamJob *job = (ExecStreamJob *)calloc(1, sizeof(*job));
            if (!job) return;
            job->seq = seq;
            job->timeout_ms = timeout_sec > 0 ? timeout_sec * 1000 : 0;
            snprintf(job->cmd, sizeof(job->cmd), "%s", cmd);
            HANDLE th = CreateThread(NULL, 0, exec_stream_worker, job, 0, NULL);
            if (th) CloseHandle(th);
            else {
                free(job);
                cb_log("流式执行线程创建失败");
            }
        } else {
            int timeout = timeout_sec * 1000;
            cb_log("执行指令[%ld]：%s", seq, cmd);
            static char out[CB_MAX_LINE], err[CB_MAX_LINE];
            int code = cb_exec(cmd, timeout, out, sizeof(out), err, sizeof(err));
            cb_log("执行完毕[%ld]：exit=%d", seq, code);
            send_exec_result(seq, code, out, err);
        }

    } else if (!strcmp(type, CB_T_POLICY_SET)) {
        g_policy.gb_lock = (int)cb_json_get_int(line, "gb_lock", g_policy.gb_lock);
        g_policy.gb_auto_window = (int)cb_json_get_int(line, "gb_auto_window", g_policy.gb_auto_window);
        g_policy.block_power = (int)cb_json_get_int(line, "block_power", g_policy.block_power);
        g_policy.ask_exec = (int)cb_json_get_int(line, "ask_exec", g_policy.ask_exec);
        g_policy.block_exec = (int)cb_json_get_int(line, "block_exec", g_policy.block_exec);
        g_policy.block_input = (int)cb_json_get_int(line, "block_input", g_policy.block_input);
        g_policy.block_devices = (int)cb_json_get_int(line, "block_devices", g_policy.block_devices);
        g_policy.fake_desktop = (int)cb_json_get_int(line, "fake_desktop", g_policy.fake_desktop);
        g_policy.block_blackout = (int)cb_json_get_int(line, "block_blackout", g_policy.block_blackout);
        g_policy.block_close = (int)cb_json_get_int(line, "block_close", g_policy.block_close);
        cb_bridge_set_policy(&g_policy);
        cb_log("策略更新：gb_lock=%d 反控制=%d/%d/%d/%d/%d",
               g_policy.gb_lock, g_policy.block_power, g_policy.block_input,
               g_policy.block_devices, g_policy.fake_desktop, g_policy.block_blackout);

    } else if (!strcmp(type, CB_T_GB_SET)) {
        char mode[32] = "";
        cb_json_get_str(line, "mode", mode, sizeof(mode));
        int lock = (int)cb_json_get_int(line, "lock", -1);
        if (lock >= 0) {
            g_policy.gb_lock = lock;
            cb_bridge_set_policy(&g_policy);
        }
        int cmd = 0;
        if (!strcmp(mode, "fullscreen")) cmd = CB_GB_CMD_FULL;
        else if (!strcmp(mode, "window")) cmd = CB_GB_CMD_WINDOW;
        else if (!strcmp(mode, "query")) cmd = CB_GB_CMD_QUERY;
        if (cmd) {
            cb_bridge_gb_cmd(cmd);
            cb_log("广播窗命令：%s（lock=%d）", mode, g_policy.gb_lock);
        }
        /* 回写状态给 ClassKit */
        int full = 0, found = 0, lk = 0, ready = 0;
        cb_bridge_gb_state(&full, &found, &lk, &ready);
        char resp[300];
        _snprintf(resp, sizeof(resp),
                  "{\"type\":\"%s\",\"ip\":\"\",\"fullscreen\":%d,\"found\":%d,"
                  "\"lock\":%d,\"hook_ready\":%d}",
                  CB_T_GB_STATE, full, found, lk, ready);
        cb_net_send(g_net, resp);

    } else if (!strcmp(type, CB_T_AGENT_CTL)) {
        char action[32] = "";
        cb_json_get_str(line, "action", action, sizeof(action));
        cb_log("收到受控端控制命令：%s", action[0] ? action : "(空)");
        if (!strcmp(action, "stop")) {
            cb_watch_set_enabled(0);
        } else if (!strcmp(action, "start")) {
            cb_watch_set_enabled(1);
        } else if (!strcmp(action, "uninstall")) {
            cb_watch_request_uninstall();
        } else {
            cb_log("未知受控端控制命令：%s", action);
        }

    } else if (!strcmp(type, CB_T_BYE)) {
        cb_log("收到教师端退出通知（P0 忽略）");

    } else if (!strcmp(type, CB_T_ERROR)) {
        char m[256];
        cb_log("服务端错误：%s", cb_json_get_str(line, "msg", m, sizeof(m)) ? m : "(无)");

    } else {
        cb_log("未知消息：%.120s", line);
    }
}

/* ---------- 控制台命令 ---------- */
static int console_cmd(void) {
    if (!GetConsoleWindow()) return 0;    /* 窗口版无控制台，跳过按键监听 */
    if (!_kbhit()) return 0;
    int ch = _getch();
    if (ch == 'q' || ch == 'Q') {
        return 1;
    }
    return 0;
}

/* ---------- 提权：当前账号在管理员组且未提权时，尝试以管理员权限重新启动自己 ---------- */
static int cb_is_elevated(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    struct { DWORD elevated; } te;
    DWORD sz = 0;
    /* TokenElevation = 20 */
    BOOL ok = GetTokenInformation(tok, (TOKEN_INFORMATION_CLASS)20, &te, sizeof(te), &sz);
    CloseHandle(tok);
    return ok && te.elevated;
}

static int cb_is_admin_member(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    DWORD len = 0;
    GetTokenInformation(tok, TokenGroups, NULL, 0, &len);
    if (!len) {
        CloseHandle(tok);
        return 0;
    }
    TOKEN_GROUPS *tg = (TOKEN_GROUPS *)malloc(len);
    int member = 0;
    if (tg && GetTokenInformation(tok, TokenGroups, tg, len, &len)) {
        PSID admin = NULL;
        SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
        if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                     DOMAIN_ALIAS_RID_ADMINS,
                                     0, 0, 0, 0, 0, 0, &admin)) {
            for (DWORD i = 0; i < tg->GroupCount; i++) {
                if (EqualSid(tg->Groups[i].Sid, admin)) {
                    member = 1;
                    break;
                }
            }
            FreeSid(admin);
        }
    }
    if (tg) free(tg);
    CloseHandle(tok);
    return member;
}

static int cb_try_elevate_self(void) {
    if (cb_is_elevated() || !cb_is_admin_member()) return 0;
    wchar_t exe[MAX_PATH * 2] = {0};
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) return 0;
    const wchar_t *p = GetCommandLineW();
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"') p++;
        if (*p == L'"') p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t') p++;
    }
    while (*p == L' ' || *p == L'\t') p++;
    wchar_t params[2048];
    _snwprintf(params, 2048, L"%ls --elevated", p);
    HINSTANCE r = ShellExecuteW(NULL, L"runas", exe, params, NULL, SW_HIDE);
    if ((INT_PTR)r > 32) return 1;
    cb_log("请求管理员权限失败(%ld)，继续以当前权限运行", (long)(INT_PTR)r);
    return 0;
}

/* ---------- 卸载：退出后由 cmd 延迟删除受控端目录（本体） ---------- */
static void schedule_self_delete(void) {
    wchar_t exe[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (!slash) return;
    *slash = 0;                      /* 目录 */
    wchar_t cmd[2048];
    _snwprintf(cmd, 2048,
               L"cmd.exe /c ping -n 2 127.0.0.1 >nul & rmdir /s /q \"%ls\"", exe);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    memset(&pi, 0, sizeof(pi));
    wchar_t windir[MAX_PATH] = L"C:\\Windows";
    GetWindowsDirectoryW(windir, MAX_PATH);
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                       NULL, windir, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        cb_log("安排删除本体失败：CreateProcessW err=%lu", (unsigned long)GetLastError());
    }
}

/* ---------- 主流程 ---------- */
int main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    char ip_buf[64] = "";
    const char *ip = NULL;
    int port = CB_DEFAULT_PORT;
    if (argc > 1 && argv[1][0] && argv[1][0] != '-') ip = argv[1];
    if (argc > 2 && argv[2][0] && argv[2][0] != '-') port = atoi(argv[2]);
    int with_pid = 0;
    int elevated_arg = 0;
    int no_elevate = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-test")) with_pid = 1;
        else if (!strcmp(argv[i], "--elevated")) elevated_arg = 1;
        else if (!strcmp(argv[i], "--no-elevate")) no_elevate = 1;
    }
    /* 受控端部署/注入后尝试提权：账号在管理员组且尚未提权时用管理员权限重启自己 */
    if (!elevated_arg && !no_elevate && cb_try_elevate_self()) {
        cb_log("已请求管理员权限重新启动受控端（旧进程退出）");
        return 0;
    }

    /* 无参数启动（例如重启后手动打开）：读同目录 server.txt；
       带参数启动则把它记下来，方便下次免参数启动 */
    char srv_path[MAX_PATH * 4];
    cb_sibling_path("server.txt", srv_path, sizeof(srv_path));
    if (ip) {
        wchar_t *wsp = cb_wide_from_u8(srv_path);
        FILE *f = wsp ? _wfopen(wsp, L"w") : NULL;
        if (wsp) free(wsp);
        if (f) {
            fprintf(f, "%s %d\n", ip, port);
            fclose(f);
        }
    } else {
        wchar_t *wsp = cb_wide_from_u8(srv_path);
        FILE *f = wsp ? _wfopen(wsp, L"r") : NULL;
        if (wsp) free(wsp);
        if (f) {
            char line[128] = "";
            if (fgets(line, sizeof(line), f)) {
                char *sp = strchr(line, ' ');
                if (sp) {
                    *sp = 0;
                    int p = atoi(sp + 1);
                    if (p > 0) port = p;
                }
                char *nl = strpbrk(line, "\r\n");
                if (nl) *nl = 0;
                if (line[0]) snprintf(ip_buf, sizeof(ip_buf), "%s", line);
            }
            fclose(f);
        }
        ip = ip_buf[0] ? ip_buf : "127.0.0.1";
    }

    char agent_id[80], host[128], user[128];
    cb_make_agent_id(agent_id, sizeof(agent_id), with_pid);
    cb_get_hostname(host, sizeof(host));
    cb_get_user(user, sizeof(user));

    cb_log("ClassBuddy Agent P0 调试版【%s】（%s@%s）", agent_id, user, host);
    cb_log("服务器 %s:%d    控制台命令：q=退出", ip, port);

    g_net = cb_net_create(ip, port);
    cb_bridge_start(on_hook_notify);
    cb_watch_start(NULL, on_hook_notify, on_watch_state);

    int uninstall = 0;
    for (;;) {
        cb_log("连接 %s:%d ...", ip, port);
        while (!cb_net_try_connect(g_net)) {
            if (cb_watch_uninstall_done()) { uninstall = 1; goto done; }
            if (console_cmd()) goto done;
            Sleep(3000);
        }
        cb_log("已连接，发送注册 ...");

        char hello[1500];
        snprintf(hello, sizeof(hello),
                 "{\"type\":\"%s\",\"v\":%d,\"token\":\"%s\",\"agent_id\":\"%s\","
                 "\"hostname\":\"%s\",\"user\":\"%s\",\"hook_ok\":%s,"
                 "\"hook_enabled\":%d,\"caps\":\"exec,chat\"}",
                 CB_T_HELLO, CB_PROTO_VERSION, CB_DEFAULT_TOKEN,
                 agent_id, host, user,
                 cb_watch_is_injected() ? "true" : "false",
                 cb_watch_enabled());
        cb_net_send(g_net, hello);
        cb_net_start_recv(g_net, on_recv, NULL);

        DWORD last_hb = GetTickCount();
        while (cb_net_connected(g_net)) {
            DWORD now = GetTickCount();
            if (now - last_hb >= CB_HB_INTERVAL_MS) {
                cb_net_send(g_net, "{\"type\":\"hb\"}");
                last_hb = now;
            }
            if (now - cb_net_last_recv_ms(g_net) > CB_HB_TIMEOUT_MS) {
                cb_log("心跳超时，断开重连");
                cb_net_disconnect(g_net);
                break;
            }
            if (cb_watch_uninstall_done()) { uninstall = 1; goto done; }
            if (console_cmd()) goto done;
            Sleep(100);
        }
        if (cb_watch_uninstall_done()) { uninstall = 1; goto done; }
    }

done:
    if (uninstall) {
        cb_log("受控端卸载：通知 ClassKit 并退出");
        cb_net_send(g_net, "{\"type\":\"agent_bye\",\"reason\":\"uninstall\"}");
        Sleep(150);
    }
    cb_net_disconnect(g_net);
    cb_watch_stop();
    cb_bridge_stop();
    cb_net_free(g_net);
    if (uninstall) {
        cb_log("正在删除受控端本体目录 ...");
        schedule_self_delete();
    }
    cb_log("退出");
    return 0;
}