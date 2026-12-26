/* json.c —— 极简 JSON 取值/拼装实现 */
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cb_json_find(const char *j, const char *key, int *vstart, int *vend) {
    if (!j || !key) return 0;
    int klen = (int)strlen(key);
    const char *p = j;
    while (*p) {
        if (*p == '"') {
            if (strncmp(p + 1, key, klen) == 0 && p[klen + 1] == '"') {
                const char *q = p + klen + 2;
                while (*q == ' ' || *q == '\t') q++;
                if (*q != ':') return 0;
                q++;
                while (*q == ' ' || *q == '\t') q++;
                if (vstart) *vstart = (int)(q - j);
                if (*q == '"') {
                    /* 找真正的闭合引号：前面反斜杠个数为偶数才算闭合 */
                    const char *e = q + 1;
                    while (*e) {
                        if (*e == '"') {
                            int bs = 0;
                            const char *t = e - 1;
                            while (t > q && *t == '\\') { bs++; t--; }
                            if (!(bs & 1)) break;
                        }
                        e++;
                    }
                    if (vend) *vend = (int)(e - j);
                    return 1;
                }
                /* 数字/字面量：读到分隔符 */
                const char *e = q;
                while (*e && *e != ',' && *e != '}' && *e != ']' &&
                       *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n')
                    e++;
                if (vend) *vend = (int)((e - 1) - j);
                return 1;
            }
        }
        p++;
    }
    return 0;
}

static void utf8_put(char **o, int *left, unsigned int cp) {
    if (cp < 0x80) {
        if (*left >= 1) { *(*o)++ = (char)cp; (*left)--; }
    } else if (cp < 0x800) {
        if (*left >= 2) {
            *(*o)++ = (char)(0xC0 | (cp >> 6));
            *(*o)++ = (char)(0x80 | (cp & 0x3F));
            *left -= 2;
        }
    } else {
        if (*left >= 3) {
            *(*o)++ = (char)(0xE0 | (cp >> 12));
            *(*o)++ = (char)(0x80 | ((cp >> 6) & 0x3F));
            *(*o)++ = (char)(0x80 | (cp & 0x3F));
            *left -= 3;
        }
    }
}

static int hex4(const char *s) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

char *cb_json_get_str(const char *json, const char *key, char *out, int outlen) {
    int vs, ve;
    if (!out || outlen <= 0) return NULL;
    out[0] = 0;
    if (!cb_json_find(json, key, &vs, &ve)) return NULL;
    if (json[vs] != '"') return NULL;   /* 非字符串值 */
    char *o = out;
    int left = outlen - 1;
    const char *p = json + vs + 1;
    const char *end = json + ve;
    while (p < end && left > 0) {
        char c = *p++;
        if (c == '\\' && p < end) {
            char e = *p++;
            switch (e) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                if (p + 4 <= end) {
                    int cp = hex4(p);
                    p += 4;
                    if (cp >= 0) { utf8_put(&o, &left, (unsigned int)cp); continue; }
                }
                c = '?';
                break;
            }
            default: c = e; break;
            }
        }
        /* 普通字节原样拷贝（JSON 字符串本就是 UTF-8 字节流） */
        *o++ = c;
        left--;
    }
    *o = 0;
    return out;
}

long cb_json_get_int(const char *json, const char *key, long def) {
    int vs, ve;
    if (!cb_json_find(json, key, &vs, &ve)) return def;
    char tmp[32];
    int n = ve - vs + 1;
    if (n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    memcpy(tmp, json + vs, (size_t)n);
    tmp[n] = 0;
    return strtol(tmp, NULL, 10);
}

int cb_json_escape(const char *src, char *out, int outlen) {
    const char *p = src ? src : "";
    int n = 0;
    while (*p && n + 6 < outlen) {
        char c = *p++;
        const char *esc = NULL;
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\t': esc = "\\t"; break;
        case '\b': esc = "\\b"; break;
        case '\f': esc = "\\f"; break;
        default: break;
        }
        if (esc) {
            int l = (int)strlen(esc);
            memcpy(out + n, esc, (size_t)l);
            n += l;
        } else {
            out[n++] = (char)c;
        }
    }
    if (outlen > n) out[n] = 0;
    else if (outlen > 0) out[outlen - 1] = 0;
    return n;
}

int cb_json_kv_str(char *out, int outlen, const char *key, const char *value) {
    int n = snprintf(out, outlen, "\"%s\":\"", key);
    if (n < 0 || n >= outlen) return 0;
    int e = cb_json_escape(value, out + n, outlen - n);
    n += e;
    if (n + 2 > outlen) return 0;
    out[n++] = '"';
    out[n] = 0;
    return n;
}

int cb_json_kv_int(char *out, int outlen, const char *key, long value) {
    int n = snprintf(out, outlen, "\"%s\":%ld", key, value);
    if (n < 0 || n >= outlen) return 0;
    return n;
}