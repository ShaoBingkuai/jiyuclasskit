/* net.h —— TCP 连接封装：阻塞连接（2 秒超时）+ 后台收包线程 + 行协议。
 * 重连节奏由调用方（main）驱动；断线时本模块负责安全关闭与旧收包线程回收。 */
#ifndef CB_NET_H
#define CB_NET_H

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CbNet CbNet;
typedef void (*CbNetOnRecv)(void *ctx, const char *line);

CbNet *cb_net_create(const char *server_ip, int port);
void cb_net_free(CbNet *n);

/* 建立连接（2 秒超时）。已在连接状态时直接返回 1。 */
int cb_net_try_connect(CbNet *n);

/* 关闭连接并等待旧收包线程退出（若从收包线程自身调用则不等待） */
void cb_net_disconnect(CbNet *n);

int cb_net_connected(CbNet *n);

/* 发送一行（自动补 \n），失败会自动断开并返回 0 */
int cb_net_send(CbNet *n, const char *line);

/* 启动收包线程：每收到一行回调 on_recv（在收包线程内同步执行） */
void cb_net_start_recv(CbNet *n, CbNetOnRecv on_recv, void *ctx);

/* 最近一次收到数据的 GetTickCount 值 */
DWORD cb_net_last_recv_ms(CbNet *n);

const char *cb_net_ip(CbNet *n);
int cb_net_port(CbNet *n);

#ifdef __cplusplus
}
#endif
#endif /* CB_NET_H */