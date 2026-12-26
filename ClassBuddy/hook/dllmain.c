/* dllmain.c - ClassBuddyHook 入口
 *
 * 注意：DllMain 内不能做重活（LoadLibrary / 等待线程等都可能死锁），
 * 因此这里只创建初始化线程，真正的 hook 安装在线程里完成。
 */
#include "hooks.h"
#include "cbctx.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static HMODULE g_self = NULL;
static HANDLE g_init_thread = NULL;
static volatile LONG g_stop = 0;
static volatile LONG g_detached = 0;

/* 在 Hook 自己的监控线程里执行分离清理（Agent 通过共享内存 hook_stop_req 触发）。
 * 清理完成后 DLL 内不再有运行中的线程/窗口过程/Hook，Agent 即可安全远端 FreeLibrary。 */
void cb_hook_do_detach(void) {
    if (InterlockedExchange(&g_detached, 1)) return;
    LONG req = g_cb.shm ? g_cb.shm->hook_stop_req : 0;
    cb_hlog("收到分离请求（seq=%ld），开始恢复极域 ...", (long)req);
    g_hook_ready = 0;
    if (g_cb.shm) g_cb.shm->hook_ready = 0;

    cb_gb_detach();      /* 恢复广播窗/渲染子窗过程、注销热键 */
    cb_hooks_remove();   /* 还原全部 API Hook、解除键鼠代理钩子 */

    if (g_cb.shm) g_cb.shm->hook_pid = 0;
    cb_hlog("已与极域分离：全部 Hook 已卸载，极域恢复正常");
    /* 完成标记放最后写：Agent 看到它时本线程即将退出（Agent 还会等待片刻再 FreeLibrary） */
    if (g_cb.shm) g_cb.shm->hook_stop_done = req;
}

static DWORD WINAPI init_thread(LPVOID p) {
    (void)p;
    cb_hlog("ClassBuddyHook 载入 pid=%lu", (unsigned long)GetCurrentProcessId());
    int ok = cb_ctx_init();
    cb_hlog("共享内存：%s", ok ? "已连接" : "未连接（策略用默认值）");

    int n = cb_hooks_install();
    cb_hlog("已安装 %d 个 hook", n);

    cb_gb_init();

    if (g_cb.shm) {
        g_cb.shm->hook_ready = 1;
        g_cb.shm->hook_pid = GetCurrentProcessId();
    }
    g_hook_ready = 1;
    cb_notify("ClassBuddy 反控制已就绪");
    return 0;
}

/* 导出：启动/停止（供 loader 或调试工具调用） */
__declspec(dllexport) void __stdcall CbHookStart(void) {
    if (g_init_thread) return;
    g_stop = 0;
    g_init_thread = CreateThread(NULL, 0, init_thread, NULL, 0, NULL);
}

__declspec(dllexport) void __stdcall CbHookStop(void) {
    g_stop = 1;
    g_hook_ready = 0;
    if (g_cb.shm) g_cb.shm->hook_ready = 0;
    cb_gb_shutdown();
    cb_hooks_remove();
    cb_ctx_free();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        CbHookStart();
        break;

    case DLL_PROCESS_DETACH:
        g_hook_ready = 0;
        if (reserved == NULL) {
            /* FreeLibrary 卸载（正常情况下已先走 cb_hook_do_detach 清理完）：
               这里只释放共享内存/管道句柄，不做重活，避免 loader lock 死锁 */
            if (g_cb.shm) g_cb.shm->hook_ready = 0;
            cb_ctx_free();
            cb_hlog("ClassBuddyHook 已从极域进程卸载");
        }
        break;

    default:
        break;
    }
    return TRUE;
}