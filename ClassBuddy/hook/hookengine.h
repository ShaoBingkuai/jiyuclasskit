/* hookengine.h - 自写 inline hook 引擎（仅 32 位 x86）
 *
 * 做法：把目标函数开头 >=5 字节的完整指令复制到 trampoline，
 * trampoline 末尾跳回 target+len；target 开头改写为 E9 rel32 -> detour。
 * 调用原函数时使用 ctx->trampoline。
 *
 * 限制（有意为之，保证稳定）：
 *   - 只支持 32 位 x86；
 *   - 被覆盖的指令若含相对跳转/调用（E8/E9/Jcc/loop 等），拒绝安装并返回 0；
 *   - 不处理热补丁（mov edi,edi）以外的特殊对齐，但会解析它。
 */
#ifndef CB_HOOKENGINE_H
#define CB_HOOKENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CbHook {
    void *target;              /* 原始函数地址 */
    void *detour;              /* 我们的替换函数 */
    void *trampoline;          /* 调用原函数用 */
    unsigned char backup[24];  /* 原字节备份 */
    int backup_len;            /* 被覆盖的字节数（>=5） */
    int active;
} CbHook;

/* 安装 hook，成功返回 1，失败返回 0（线程安全由调用方保证，通常在 DllMain 串行执行） */
int cb_hook_install(CbHook *h, void *target, void *detour);

/* 卸载 hook，恢复原始字节 */
int cb_hook_remove(CbHook *h);

/* 最小指令长度解码：返回该指令字节数，无法解码返回 0 */
int cb_instr_len(const unsigned char *code);

#ifdef __cplusplus
}
#endif
#endif /* CB_HOOKENGINE_H */