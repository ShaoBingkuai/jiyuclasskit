/* inject.h - 进程查找、模块检查、DLL 注入（32 位） */
#ifndef CB_INJECT_H
#define CB_INJECT_H

#ifdef __cplusplus
extern "C" {
#endif

/* 提权 SeDebugPrivilege；返回 1 成功 */
int cb_enable_debug_privilege(void);

/* 按可执行名查进程 PID（大小写不敏感），0 表示未找到 */
unsigned long cb_find_process(const char *exe_name);

/* 目标进程是否已加载指定模块 */
int cb_is_module_loaded(unsigned long pid, const char *module_name);

/* 经典 LoadLibraryW 远程线程注入；返回 1 成功 */
int cb_inject_dll(unsigned long pid, const char *dll_path);

/* 从目标进程卸载已加载的 DLL（远程 FreeLibrary）；返回 1 成功 */
int cb_eject_dll(unsigned long pid, const char *module_name);

/* 取本程序同目录下的文件名，写入 out（UTF-8） */
void cb_sibling_path(const char *file_name, char *out, int outlen);

/* 从注册表 DisplayIcon 定位极域安装位置并写日志（仅用于诊断） */
void cb_log_jiyu_location(void);

#ifdef __cplusplus
}
#endif
#endif /* CB_INJECT_H */