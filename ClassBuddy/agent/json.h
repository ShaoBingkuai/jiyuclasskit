/* json.h —— 极简 JSON 工具：只服务于 ClassBuddy 消息（对象/字符串/整数）。
 * 不做嵌套 DOM，仅按 key 取值与拼装片段，够用即可（P0）。 */
#ifndef CB_JSON_H
#define CB_JSON_H

#ifdef __cplusplus
extern "C" {
#endif

/* 定位 "key" 对应值的起止下标（字符串值含引号），成功返回 1，vstart/vend 可为 NULL */
int cb_json_find(const char *json, const char *key, int *vstart, int *vend);

/* 取 key 的字符串值（去引号、反转义），失败返回 NULL */
char *cb_json_get_str(const char *json, const char *key, char *out, int outlen);

/* 取 key 的整数值，失败返回 def */
long cb_json_get_int(const char *json, const char *key, long def);

/* 把 src 按 JSON 字符串规则转义到 out，返回写入长度（不含结尾 NUL） */
int cb_json_escape(const char *src, char *out, int outlen);

/* 构造 "\"key\":\"value\"" 片段，空间不足返回 0 */
int cb_json_kv_str(char *out, int outlen, const char *key, const char *value);

/* 构造 "\"key\":123" 片段，空间不足返回 0 */
int cb_json_kv_int(char *out, int outlen, const char *key, long value);

#ifdef __cplusplus
}
#endif
#endif /* CB_JSON_H */