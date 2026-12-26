/* cbctx.h - Hook DLL 全局上下文：共享内存策略、管道提示、日志 */
#ifndef CB_CTX_H
#define CB_CTX_H

#include <windows.h>
#include "../shared/cbproto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CbCtx {
    CbShared *shm;
    HANDLE shm_map;
    HANDLE pipe;
    CRITICAL_SECTION cs;
    int loaded;
    int initialized;
} CbCtx;

extern CbCtx g_cb;

/* 初始化共享内存映射与日志（幂等）；返回 1 表示共享内存可用 */
int cb_ctx_init(void);
void cb_ctx_free(void);

/* 读取当前策略（共享内存不可用时返回默认默认值） */
CbPolicy cb_policy(void);

/* 同步询问学生：kind 为 power/exec/input 等；返回 1=允许 0=拒绝/超时 */
int cb_prompt(const char *kind, const char *text);

/* 异步上报（不等待回复） */
void cb_notify(const char *text);

/* 写 Hook 日志到 %TEMP%\ClassBuddyHook.log */
void cb_hlog(const char *fmt, ...);

/* 运行期标志：Hook 是否已装好 */
extern volatile LONG g_hook_ready;

#ifdef __cplusplus
}
#endif
#endif /* CB_CTX_H */