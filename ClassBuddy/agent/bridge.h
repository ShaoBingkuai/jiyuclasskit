/* bridge.h - Agent 侧的桥：共享内存 + 命名管道 + 提示框 */
#ifndef CB_BRIDGE_H
#define CB_BRIDGE_H

#include "../shared/cbproto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 回调：把 Hook 上报的事件转给 ClassKit（由 main.c 提供） */
typedef void (*CbBridgeNotify)(const char *text);

/* 创建共享内存 + 启动管道服务线程；notify 可为 NULL */
int cb_bridge_start(CbBridgeNotify notify);
void cb_bridge_stop(void);

/* 把策略写进共享内存（Hook 侧立即生效） */
void cb_bridge_set_policy(const CbPolicy *p);

/* 向 Hook 下发广播窗命令：cmd = CB_GB_CMD_* */
void cb_bridge_gb_cmd(int cmd);

/* 读取 Hook 回写的状态；window_found/hook_ready 可为 NULL */
void cb_bridge_gb_state(int *fullscreen, int *window_found, int *lock, int *hook_ready);

/* 请求 Hook 自分离（恢复窗口/卸载全部 hook）并返回请求序号 */
long cb_bridge_request_hook_stop(void);
/* 查询指定序号的分离请求是否已完成清理 */
int cb_bridge_hook_stop_done(long seq);
/* Hook 是否已就绪（映射共享内存且安装完 hook） */
int cb_bridge_hook_ready(void);

#ifdef __cplusplus
}
#endif
#endif /* CB_BRIDGE_H */