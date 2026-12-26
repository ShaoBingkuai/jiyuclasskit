/* hooks.h - 所有 API hook 的安装入口与共享常量 */
#ifndef CB_HOOKS_H
#define CB_HOOKS_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 安装全部 hook；返回成功安装的数量 */
int cb_hooks_install(void);

/* 卸载全部 hook */
void cb_hooks_remove(void);

/* 广播窗模块初始化与命令处理 */
void cb_gb_init(void);
void cb_gb_poll(void);
void cb_gb_shutdown(void);

/* 分离（停止反控制）：恢复广播窗子类化/热键；在 Hook 自己的线程里调用 */
void cb_gb_detach(void);
/* 由广播窗监控线程检测到 hook_stop_req 后调用：恢复窗口、卸载全部 hook、回写完成状态 */
void cb_hook_do_detach(void);

/* ---- 窗口分类（gbwin.c 实现，hooks.c 使用） ---- */
int cb_win_is_gb(HWND h);          /* 广播/演示/共享窗口 */
int cb_win_is_blackout(HWND h);    /* 黑屏肃静窗口 */
int cb_win_is_managed(HWND h);     /* 已接管的广播窗：极域不能改尺寸/样式 */
void cb_win_set_gb_founded(int v); /* 当前是否有广播窗 */
int cb_win_gb_founded(void);

/* 允许本模块自己调整窗口（绕过全屏拦截） */
void cb_win_bypass(int on);

/* 是否允许广播窗进入全屏（ClassKit 远程切换 / 学生手动选择） */
void cb_win_allow_full(int on);
int cb_win_full_allowed(void);

/* 广播窗被隐藏后，允许下一次全屏请求真实生效一次（JiYuTrainer 的 jiYuWndCanSize） */
int cb_gb_allow_once_take(HWND h);

#ifdef __cplusplus
}
#endif
#endif /* CB_HOOKS_H */
