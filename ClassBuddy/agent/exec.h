/* exec.h —— 执行 ClassKit 下发的命令并捕获输出 */
#ifndef CB_EXEC_H
#define CB_EXEC_H

#ifdef __cplusplus
extern "C" {
#endif

/* 经 cmd.exe /c 执行命令，捕获 stdout/stderr。
 * 返回值：>=0 进程退出码；-1 启动失败；-2 超时被终止。
 * out/err 始终以 NUL 结尾；timeout_ms <= 0 表示 30 秒。err 可为 NULL。 */
int cb_exec(const char *cmd, int timeout_ms, char *out, int outlen, char *err, int errlen);

/* 流式执行回调：is_err=0 为 stdout，1 为 stderr；data 为原始字节（未转码） */
typedef void (*CbExecChunk)(void *ctx, int is_err, const char *data, int len);

/* 流式执行：边运行边通过 cb 回调输出，直到进程结束。
 * 返回值：>=0 进程退出码；-1 启动失败；-2 超时被终止。
 * timeout_ms <= 0 表示不超时（终端模式）。 */
int cb_exec_stream(const char *cmd, int timeout_ms, CbExecChunk cb, void *ctx);

#ifdef __cplusplus
}
#endif
#endif /* CB_EXEC_H */