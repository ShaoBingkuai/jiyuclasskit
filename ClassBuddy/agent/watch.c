/* watch.c - 学生端看护线程
 *
 * 循环检查 StudentMain.exe：
 *   - 反控制开关开启（默认）：未运行→等待；运行但未注入→注入；已加载→保持
 *   - 反控制开关关闭（ClassKit「停止受控端」）：通过共享内存请求 Hook 自分离，
 *     清理完再用 JiYuTrainer 同款远端 FreeLibrary 把 DLL 从极域进程卸载；
 *     Agent 进程继续运行并保持与 ClassKit 的连接，随时可开关重新开启
 *   - 卸载受控端：完成分离后置位 uninstall_done，由主线程退出并删除本体
 * 连续失败 3 次后降频到 30 秒，避免刷日志。
 */
#include "watch.h"
#include "inject.h"
#include "util.h"
#include "bridge.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define TARGET_EXE  "StudentMain.exe"
#define HOOK_DLL    "ClassBuddyHook.dll"
#define POLL_MS     3000

static HANDLE g_thread = NULL;
static HANDLE g_stop = NULL;
static HANDLE g_wake = NULL;
static char g_dll[MAX_PATH * 4] = "";
static void (*g_on_event)(const char *) = NULL;
static CbWatchState g_on_state = NULL;
static volatile unsigned long g_pid = 0;
static volatile LONG g_enabled = 1;
static volatile LONG g_injected = 0;
static volatile LONG g_uninstall = 0;
static volatile LONG g_uninstall_done = 0;

/* 仅看护线程访问 */
static int g_last_inj = -1;
static int g_last_en = -1;
static int g_stop_acked = 0;          /* 已收到 Hook 分离清理完成 */
static unsigned long g_stop_acked_pid = 0;
static unsigned long g_handshake_fail_pid = 0; /* 旧版 Hook 不支持分离请求 */

static void fire(const char *text) {
    cb_log("[看护] %s", text);
    if (g_on_event) g_on_event(text);
}

static void report_state(int injected) {
    int en = g_enabled ? 1 : 0;
    if (injected == g_last_inj && en == g_last_en) return;
    g_last_inj = injected;
    g_last_en = en;
    g_injected = injected ? 1 : 0;
    if (g_on_state) g_on_state(injected, en);
}

/* 接管旧反控工具（JiYuTrainer）：结束其主程序，尽量卸载其注入的 Hook。
 * 不杀 StudentMain —— 极域掉线对课堂的破坏远大于两套 Hook 共存。 */
static void takeover_legacy(unsigned long student_pid) {
    unsigned long jt = cb_find_process("JiYuTrainer.exe");
    if (jt) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)jt);
        if (p) {
            if (TerminateProcess(p, 0)) fire("已结束旧反控工具 JiYuTrainer.exe");
            CloseHandle(p);
        }
    }
    if (cb_is_module_loaded(student_pid, "JiYuTrainerHooks.dll")) {
        if (cb_eject_dll(student_pid, "JiYuTrainerHooks.dll"))
            fire("已卸载旧 Hook：JiYuTrainerHooks.dll");
        else
            fire("旧 Hook 卸载失败，两套 Hook 共存（我们的策略仍然生效）");
    }
}

static int wait_hook_ready(int ms) {
    DWORD start = GetTickCount();
    while ((int)(GetTickCount() - start) < ms) {
        if (cb_bridge_hook_ready()) return 1;
        Sleep(50);
    }
    return cb_bridge_hook_ready();
}

/* 让 Hook 先自清理（恢复窗口/卸载全部 Hook），再远端 FreeLibrary 卸载 DLL */
static void detach_hook(unsigned long pid) {
    if (g_handshake_fail_pid == pid) return;

    int acked = (g_stop_acked && g_stop_acked_pid == pid);
    if (!acked) {
        fire("开始停止反控制：请求 Hook 与极域分离");
        long seq = cb_bridge_request_hook_stop();
        if (seq > 0) {
            DWORD start = GetTickCount();
            while ((int)(GetTickCount() - start) < 4000) {
                if (cb_bridge_hook_stop_done(seq)) { acked = 1; break; }
                if (!cb_is_module_loaded(pid, HOOK_DLL)) { acked = 1; break; }
                Sleep(50);
            }
        }
        if (acked) {
            g_stop_acked = 1;
            g_stop_acked_pid = pid;
            Sleep(250);      /* 等 Hook 的监控线程完全退出再卸载 DLL */
        }
    }
    if (!acked) {
        g_handshake_fail_pid = pid;
        fire("Hook 未响应分离请求（可能是旧版本 Hook），已跳过强制卸载");
        return;
    }

    if (cb_is_module_loaded(pid, HOOK_DLL)) {
        int ok = 0;
        for (int i = 0; i < 2 && !ok; i++) {
            ok = cb_eject_dll(pid, HOOK_DLL);
            if (!ok) Sleep(250);
        }
        if (ok) fire("已与极域分离：Hook 已卸载，极域恢复正常");
        else fire("Hook 已停止工作，但 DLL 卸载失败（下次循环重试）");
    } else {
        fire("已与极域分离：Hook 已不在极域进程中");
    }
    if (!cb_is_module_loaded(pid, HOOK_DLL)) {
        g_stop_acked = 0;
        g_stop_acked_pid = 0;
    }
}

static DWORD WINAPI watch_thread(LPVOID p) {
    (void)p;
    int fails = 0;
    unsigned long last_pid = 0;
    int announced_gone = 0;
    int first = 1;
    HANDLE hs[2];

    while (1) {
        hs[0] = g_stop;
        hs[1] = g_wake;
        /* 首轮不等待，启动后立即检查/注入 */
        DWORD wr = WaitForMultipleObjects(2, hs, FALSE, first ? 0 : POLL_MS);
        first = 0;
        if (wr == WAIT_OBJECT_0) break;

        int enabled = g_enabled ? 1 : 0;
        unsigned long pid = cb_find_process(TARGET_EXE);
        if (!pid) {
            if (!announced_gone) {
                fire("未发现极域学生端（StudentMain.exe）");
                announced_gone = 1;
            }
            g_pid = 0;
            last_pid = 0;
            fails = 0;
            report_state(0);
            if (g_uninstall) g_uninstall_done = 1;
            continue;
        }
        announced_gone = 0;
        int loaded = cb_is_module_loaded(pid, HOOK_DLL);

        if (!enabled) {
            if (loaded || cb_bridge_hook_ready()) {
                detach_hook(pid);
                if (!cb_is_module_loaded(pid, HOOK_DLL)) {
                    g_handshake_fail_pid = 0;
                }
            }
            g_pid = 0;
            last_pid = 0;
            fails = 0;
            report_state(0);
            if (g_uninstall) g_uninstall_done = 1;
            continue;
        }

        if (loaded) {
            int ready = cb_bridge_hook_ready() || wait_hook_ready(1500);
            if (ready) {
                g_handshake_fail_pid = 0;
                if (pid != last_pid) {
                    fire("极域学生端已加载 Hook");
                    g_pid = pid;
                    last_pid = pid;
                    fails = 0;
                }
                report_state(1);
                continue;
            }
            /* Hook 在但未就绪：可能是上一次 Agent 遗留，尝试让它分离后重新注入 */
            if (g_handshake_fail_pid != pid) {
                fire("检测到 Hook 已加载但未就绪，尝试重新接管");
                detach_hook(pid);
                last_pid = 0;
            } else {
                report_state(0);
            }
            continue;
        }

        /* 未加载 Hook：先处理旧工具，再注入 */
        g_pid = 0;
        takeover_legacy(pid);
        if (cb_inject_dll(pid, g_dll)) {
            int ready = wait_hook_ready(3000);
            g_pid = pid;
            last_pid = pid;
            fails = 0;
            g_stop_acked = 0;
            g_stop_acked_pid = 0;
            g_handshake_fail_pid = 0;
            fire(ready ? "已注入极域学生端" : "已注入极域学生端（等待 Hook 就绪）");
            report_state(ready ? 1 : 0);
        } else {
            fails++;
            g_pid = 0;
            last_pid = 0;
            char msg[256];
            _snprintf(msg, sizeof(msg), "注入失败（第 %d 次）", fails);
            fire(msg);
            report_state(0);
            if (fails >= 3) {
                fire("注入连续失败，改为 30 秒重试一次；请检查管理员权限与杀软");
                WaitForMultipleObjects(2, hs, FALSE, 30000);
            }
        }
    }
    return 0;
}

void cb_watch_start(const char *dll_path, void (*on_event)(const char *text),
                    CbWatchState on_state) {
    if (g_thread) return;
    g_on_event = on_event;
    g_on_state = on_state;
    if (dll_path && dll_path[0]) {
        snprintf(g_dll, sizeof(g_dll), "%s", dll_path);
    } else {
        cb_sibling_path(HOOK_DLL, g_dll, sizeof(g_dll));
    }
    g_enabled = 1;
    g_injected = 0;
    g_uninstall = 0;
    g_uninstall_done = 0;
    g_last_inj = -1;
    g_last_en = -1;
    g_stop_acked = 0;
    g_stop_acked_pid = 0;
    g_handshake_fail_pid = 0;

    cb_enable_debug_privilege();
    cb_log_jiyu_location();
    cb_log("看护线程启动，目标 %s，DLL %s", TARGET_EXE, g_dll);

    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_thread = CreateThread(NULL, 0, watch_thread, NULL, 0, NULL);
}

void cb_watch_stop(void) {
    if (!g_thread) return;
    if (g_stop) SetEvent(g_stop);
    if (g_wake) SetEvent(g_wake);
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = NULL;
    if (g_stop) {
        CloseHandle(g_stop);
        g_stop = NULL;
    }
    if (g_wake) {
        CloseHandle(g_wake);
        g_wake = NULL;
    }
    g_pid = 0;
}

unsigned long cb_watch_pid(void) {
    return g_pid;
}

void cb_watch_set_enabled(int enabled) {
    InterlockedExchange(&g_enabled, enabled ? 1 : 0);
    if (g_wake) SetEvent(g_wake);
}

int cb_watch_enabled(void) {
    return g_enabled ? 1 : 0;
}

void cb_watch_wake(void) {
    if (g_wake) SetEvent(g_wake);
}

int cb_watch_is_injected(void) {
    return g_injected ? 1 : 0;
}

void cb_watch_request_uninstall(void) {
    InterlockedExchange(&g_enabled, 0);
    InterlockedExchange(&g_uninstall, 1);
    if (g_wake) SetEvent(g_wake);
}

int cb_watch_uninstall_done(void) {
    return g_uninstall_done ? 1 : 0;
}
