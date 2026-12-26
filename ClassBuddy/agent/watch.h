/* watch.h - 看护极域学生端，支持自动注入 / 分离停止 / 重新开启 / 卸载 */
#ifndef CB_WATCH_H
#define CB_WATCH_H

#ifdef __cplusplus
extern "C" {
#endif

/* 状态回调：injected=当前是否已注入 Hook，enabled=反控制开关是否开启 */
typedef void (*CbWatchState)(int injected, int enabled);

/* dll_path 为空时使用同目录 ClassBuddyHook.dll；回调可为 NULL */
void cb_watch_start(const char *dll_path, void (*on_event)(const char *text),
                    CbWatchState on_state);
void cb_watch_stop(void);

/* 当前被注入的 StudentMain PID，0 表示未注入 */
unsigned long cb_watch_pid(void);

/* 反控制开关：1=自动注入并看护；0=从极域分离 Hook 并停止自动注入（Agent 保持运行/连接） */
void cb_watch_set_enabled(int enabled);
int cb_watch_enabled(void);
void cb_watch_wake(void);
int cb_watch_is_injected(void);

/* 卸载流程：关闭开关并完成与极域分离后，cb_watch_uninstall_done() 返回 1 */
void cb_watch_request_uninstall(void);
int cb_watch_uninstall_done(void);

#ifdef __cplusplus
}
#endif
#endif /* CB_WATCH_H */
