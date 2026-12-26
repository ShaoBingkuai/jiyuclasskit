/* cbproto.h —— ClassBuddy 三方协议契约（Agent / Hook / ClassKit 共用）
 *
 * 传输：TCP，JSON 行（\n 分隔），UTF-8。
 * ClassKit 侧 cbnet.py 与此文件保持同步（端口、消息类型、字段名）。
 */
#ifndef CBPROTO_H
#define CBPROTO_H

#define CB_DEFAULT_PORT     47500
#define CB_PROTO_VERSION    1
#define CB_HB_INTERVAL_MS   5000     /* 心跳间隔 */
#define CB_HB_TIMEOUT_MS    15000    /* 超过该时长未收到任何数据判离线 */
#define CB_MAX_LINE         (64 * 1024)
#define CB_DEFAULT_TOKEN    "classkit"   /* P0 调试口令；P3 起由部署包 manifest 注入 */

/* 消息类型字符串 */
#define CB_T_HELLO          "hello"
#define CB_T_HELLO_ACK      "hello_ack"
#define CB_T_HB             "hb"
#define CB_T_PONG           "pong"
#define CB_T_EXEC           "exec"
#define CB_T_EXEC_RESULT    "exec_result"
#define CB_T_EXEC_CHUNK     "exec_chunk"   /* 流式执行实时输出片段（base64 + 代码页） */
#define CB_T_POWER          "power"
#define CB_T_POLICY_SET     "policy_set"
#define CB_T_NOTIFY         "notify"
#define CB_T_GB_SET         "gb_set"
#define CB_T_GB_STATE       "gb_state"
#define CB_T_HOOK_STATE     "hook_state"   /* Agent -> ClassKit：Hook 注入状态变化 */
#define CB_T_AGENT_CTL      "agent_ctl"    /* ClassKit -> Agent：start / stop / uninstall */
#define CB_T_AGENT_BYE      "agent_bye"    /* Agent -> ClassKit：卸载退出通知 */
#define CB_T_ROSTER         "roster"
#define CB_T_SCREENSHOT_REQ "screenshot_req"
#define CB_T_SCREENSHOT_ACK "screenshot_ack"
#define CB_T_DEPLOY_ACK     "deploy_ack"
#define CB_T_BYE            "bye"
#define CB_T_ERROR          "error"

/* 策略位（与总体计划 §6.4 对应；gb_lock 默认 0，用户指定） */
typedef struct CbPolicy {
    int gb_lock;         /* 广播窗口锁定：1 时学生菜单/切换失效 */
    int gb_auto_window;  /* 全屏广播自动转窗口 */
    int block_power;     /* 拦极域关机/重启（提示） */
    int ask_exec;        /* 极域启动程序前提示 */
    int block_exec;      /* 0 放行 / 1 阻止 / 2 逐个询问（默认 2） */
    int block_input;     /* 禁止极域远程键鼠控制 */
    int block_devices;   /* 屏蔽 TDKeybd/TDNetFilter/TDFileFilter */
    int fake_desktop;    /* 反监视（假桌面） */
    int block_blackout;  /* 拦截黑屏肃静：隐藏 BlackScreen 窗口 */
    int block_close;     /* 禁止极域结束其它进程 / 关闭学生窗口 */
} CbPolicy;

/* ------------------------------------------------------------------
 * 共享内存：Agent 创建，Hook DLL 只读策略 + 双向交换广播窗命令。
 * 名称：Local\ClassBuddyShared_v1（同一登录会话内可见）。
 * ------------------------------------------------------------------ */
#define CB_SHARED_NAME   "Local\\ClassBuddyShared_v1"
#define CB_SHARED_MAGIC  0x31425043L   /* "CPB1" 小端 */

#define CB_GB_CMD_NONE     0
#define CB_GB_CMD_FULL     1   /* 切全屏 */
#define CB_GB_CMD_WINDOW   2   /* 切窗口 */
#define CB_GB_CMD_QUERY    3   /* 查询当前状态 */

typedef struct CbShared {
    volatile long magic;
    volatile long policy[10];     /* 顺序同 CbPolicy 字段（留余量） */
    volatile long gb_cmd;         /* CB_GB_CMD_* */
    volatile long gb_cmd_seq;     /* Agent 每次下发 +1 */
    volatile long gb_seq_done;    /* DLL 处理完写回，用于确认 */
    volatile long gb_state;       /* 0=窗口 1=全屏（DLL 写） */
    volatile long gb_window_found;/* 是否找到广播窗（DLL 写） */
    volatile long hook_ready;     /* DLL 装载完成置 1 */
    volatile unsigned long hook_pid; /* 注入的进程 PID */
    volatile long hook_stop_req;  /* Agent 请求 Hook 自分离，每次 +1 */
    volatile long hook_stop_done; /* Hook 清理完成写回请求序号（用于 Agent 随后卸载 DLL） */
} CbShared;

#endif /* CBPROTO_H */