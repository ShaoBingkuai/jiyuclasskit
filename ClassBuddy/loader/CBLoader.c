/* CBLoader.c - 独立注入器
 *
 * 用法：
 *   CBLoader.exe                       注入 StudentMain.exe，DLL 取同目录
 *   CBLoader.exe StudentMain.exe       同上（可换成其它进程名）
 *   CBLoader.exe 1234                  按 PID 注入
 *   CBLoader.exe <目标> <DLL 完整路径>
 *
 * 退出码：0 成功；1 未找到进程；2 注入失败
 */
#include "../agent/inject.h"
#include "../agent/util.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    const char *target = (argc > 1) ? argv[1] : "StudentMain.exe";
    char dll[MAX_PATH * 4];

    if (argc > 2) {
        snprintf(dll, sizeof(dll), "%s", argv[2]);
    } else {
        cb_sibling_path("ClassBuddyHook.dll", dll, sizeof(dll));
    }

    printf("CBLoader  by 烧饼块\n");
    printf("目标: %s\nDLL : %s\n", target, dll);

    wchar_t *wdll = cb_wide_from_u8(dll);
    DWORD attr = wdll ? GetFileAttributesW(wdll) : INVALID_FILE_ATTRIBUTES;
    if (wdll) free(wdll);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        printf("错误: DLL 不存在\n");
        return 2;
    }

    cb_enable_debug_privilege();

    unsigned long pid = 0;
    int is_num = 1;
    for (const char *p = target; *p; p++) {
        if (*p < '0' || *p > '9') { is_num = 0; break; }
    }
    if (is_num) pid = (unsigned long)strtoul(target, NULL, 10);
    else pid = cb_find_process(target);

    if (!pid) {
        printf("错误: 找不到进程 %s（极域是否正在运行？）\n", target);
        return 1;
    }
    printf("PID : %lu\n", pid);

    if (cb_is_module_loaded(pid, "ClassBuddyHook.dll")) {
        printf("提示: 该进程已加载 ClassBuddyHook.dll，无需重复注入\n");
        return 0;
    }

    if (!cb_inject_dll(pid, dll)) {
        printf("错误: 注入失败（请以管理员身份运行）\n");
        return 2;
    }
    printf("成功: 已注入\n");
    return 0;
}