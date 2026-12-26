/* util.h —— 日志与字符串小工具 */
#ifndef CB_UTIL_H
#define CB_UTIL_H

#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 控制台带时间戳日志（线程安全） */
void cb_log(const char *fmt, ...);

/* UTF-8 <-> UTF-16 转换，返回 malloc 的指针（调用方 free） */
wchar_t *cb_wide_from_u8(const char *u8);
char *cb_u8_from_wide(const wchar_t *w);

/* 稳定的机器指纹：hostname+user 的 FNV 哈希；with_pid=1 时追加 PID（测试用） */
void cb_make_agent_id(char *out, int outlen, int with_pid);

void cb_get_hostname(char *out, int outlen);
void cb_get_user(char *out, int outlen);
unsigned int cb_fnv1a(const char *s);

#ifdef __cplusplus
}
#endif
#endif /* CB_UTIL_H */