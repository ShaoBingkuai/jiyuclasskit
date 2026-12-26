/* inject.c - 进程/模块枚举与 DLL 注入 */
#include "inject.h"
#include "util.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>

int cb_enable_debug_privilege(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        return 0;
    }
    LUID luid;
    if (!LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &luid)) {
        CloseHandle(tok);
        return 0;
    }
    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL);
    DWORD err = GetLastError();
    CloseHandle(tok);
    return ok && err == ERROR_SUCCESS;
}

/* ---------------- 打开目标进程 ----------------
 * JiYuTrainer 用 NtOpenProcess(PROCESS_ALL_ACCESS) 打开 StudentMain，
 * 这里保持一致：优先 NtOpenProcess，失败再退回 OpenProcess。
 */
typedef LONG CB_NTSTATUS;
typedef CB_NTSTATUS(NTAPI *PfnNtOpenProcess)(PHANDLE, ACCESS_MASK, PVOID, PVOID);

typedef struct {
    ULONG Length;
    HANDLE RootDirectory;
    PVOID ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} CB_OBJECT_ATTRIBUTES;

typedef struct {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} CB_CLIENT_ID;

static PfnNtOpenProcess g_nt_open = NULL;
static int g_nt_looked = 0;

static HANDLE open_process_any(DWORD pid) {
    if (!g_nt_looked) {
        g_nt_looked = 1;
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll) g_nt_open = (PfnNtOpenProcess)GetProcAddress(ntdll, "NtOpenProcess");
    }
    if (g_nt_open) {
        CB_OBJECT_ATTRIBUTES oa;
        CB_CLIENT_ID cid;
        HANDLE h = NULL;
        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        memset(&cid, 0, sizeof(cid));
        cid.UniqueProcess = (HANDLE)(ULONG_PTR)pid;
        CB_NTSTATUS st = g_nt_open(&h, PROCESS_ALL_ACCESS, &oa, &cid);
        if (st >= 0 && h) return h;
        cb_log("NtOpenProcess(pid=%lu) 失败 0x%08lX，改用 OpenProcess",
               (unsigned long)pid, (unsigned long)st);
    }
    HANDLE h = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (h) return h;
    return OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                           PROCESS_VM_OPERATION | PROCESS_VM_WRITE,
                       FALSE, pid);
}

/* 判断目标进程位数：仅 64 位系统上才有意义 */
typedef BOOL(WINAPI *PfnIsWow64)(HANDLE, PBOOL);

static int os_is_wow64(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    PfnIsWow64 fn = k32 ? (PfnIsWow64)GetProcAddress(k32, "IsWow64Process") : NULL;
    BOOL b = FALSE;
    cached = (fn && fn(GetCurrentProcess(), &b) && b) ? 1 : 0;
    return cached;
}

static int proc_is_wow64(HANDLE proc) {
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    PfnIsWow64 fn = k32 ? (PfnIsWow64)GetProcAddress(k32, "IsWow64Process") : NULL;
    BOOL b = FALSE;
    if (!fn || !fn(proc, &b)) return -1;
    return b ? 1 : 0;
}

/* 记录目标模块路径，并按 JiYuTrainer 的做法检查同目录 LibTDMaster.dll */
typedef BOOL(WINAPI *PfnQueryFullProcessImageNameW)(HANDLE, DWORD, LPWSTR, PDWORD);

static void log_target_path(HANDLE proc) {
    static PfnQueryFullProcessImageNameW fn = NULL;
    static int looked = 0;
    if (!looked) {
        looked = 1;
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (k32)
            fn = (PfnQueryFullProcessImageNameW)GetProcAddress(
                k32, "QueryFullProcessImageNameW");
    }
    if (!fn) return;
    wchar_t path[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    if (!fn(proc, 0, path, &n)) return;

    char u8[MAX_PATH * 3] = "";
    WideCharToMultiByte(CP_UTF8, 0, path, -1, u8, sizeof(u8), NULL, NULL);

    wchar_t dir[MAX_PATH * 2];
    wcsncpy(dir, path, MAX_PATH * 2 - 1);
    dir[MAX_PATH * 2 - 1] = 0;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    wchar_t master[MAX_PATH * 2];
    _snwprintf(master, MAX_PATH * 2, L"%s\\LibTDMaster.dll", dir);

    cb_log("目标路径：%s（LibTDMaster.dll %s）", u8,
           GetFileAttributesW(master) != INVALID_FILE_ATTRIBUTES ? "存在" : "缺失");
}

unsigned long cb_find_process(const char *exe_name) {
    if (!exe_name || !exe_name[0]) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32 pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    unsigned long found = 0;
    if (Process32First(snap, &pe)) {
        do {
            if (!_stricmp(pe.szExeFile, exe_name)) {
                found = pe.th32ProcessID;
                break;
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

int cb_is_module_loaded(unsigned long pid, const char *module_name) {
    if (!pid || !module_name) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, (DWORD)pid);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32 me;
    memset(&me, 0, sizeof(me));
    me.dwSize = sizeof(me);
    int found = 0;
    if (Module32First(snap, &me)) {
        do {
            if (!_stricmp(me.szModule, module_name)) {
                found = 1;
                break;
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

int cb_inject_dll(unsigned long pid, const char *dll_path) {
    if (!pid || !dll_path || !dll_path[0]) return 0;

    wchar_t *wpath = cb_wide_from_u8(dll_path);
    if (!wpath) return 0;

    HANDLE proc = open_process_any((DWORD)pid);
    if (!proc) {
        cb_log("注入失败：NtOpenProcess/OpenProcess 错误 %lu",
               (unsigned long)GetLastError());
        free(wpath);
        return 0;
    }

    log_target_path(proc);
    if (os_is_wow64() && proc_is_wow64(proc) == 0) {
        cb_log("注入失败：目标是 64 位进程，当前 Hook DLL 为 32 位，需改用 64 位版本");
        CloseHandle(proc);
        free(wpath);
        return 0;
    }
    cb_log("开始注入：pid=%lu DLL=%s", (unsigned long)pid, dll_path);

    SIZE_T bytes = (wcslen(wpath) + 1) * sizeof(wchar_t);
    void *remote = VirtualAllocEx(proc, NULL, bytes, MEM_COMMIT | MEM_RESERVE,
                                  PAGE_READWRITE);
    if (!remote) {
        cb_log("注入失败：VirtualAllocEx 错误 %lu", (unsigned long)GetLastError());
        CloseHandle(proc);
        free(wpath);
        return 0;
    }

    if (!WriteProcessMemory(proc, remote, wpath, bytes, NULL)) {
        cb_log("注入失败：WriteProcessMemory 错误 %lu", (unsigned long)GetLastError());
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
        CloseHandle(proc);
        free(wpath);
        return 0;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC load_lib = GetProcAddress(k32, "LoadLibraryW");
    HANDLE th = CreateRemoteThread(proc, NULL, 0,
                                   (LPTHREAD_START_ROUTINE)load_lib, remote, 0, NULL);
    int ok = 0;
    if (!th) {
        cb_log("注入失败：CreateRemoteThread 错误 %lu", (unsigned long)GetLastError());
    } else {
        WaitForSingleObject(th, 8000);
        DWORD code = 0;
        GetExitCodeThread(th, &code);
        /* LoadLibraryW 返回模块句柄；0 表示失败 */
        ok = (code != 0);
        CloseHandle(th);
        if (ok) cb_log("注入成功 pid=%lu", pid);
        else cb_log("注入失败：LoadLibraryW 返回 0（目标可能已加载或被杀软拦截）");
    }

    VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    CloseHandle(proc);
    free(wpath);
    return ok;
}

/* 分离（卸载）目标进程里的 DLL —— 与 JiYuTrainer::UnInjectDll 一致：
 *   1. 在目标进程分配内存写入模块名；
 *   2. 远端线程调用 GetModuleHandleW(模块名) 拿到 HMODULE（线程退出码）；
 *   3. 远端线程调用 FreeLibrary(HMODULE)，触发 DllMain(DLL_PROCESS_DETACH) 并释放模块。
 * 这样不依赖基址猜测，且模块被真实卸载后目标进程恢复正常。 */
int cb_eject_dll(unsigned long pid, const char *module_name) {
    if (!pid || !module_name || !module_name[0]) return 0;
    wchar_t *wname = cb_wide_from_u8(module_name);
    if (!wname) return 0;

    HANDLE proc = open_process_any((DWORD)pid);
    if (!proc) {
        cb_log("分离 %s 失败：打开进程失败 %lu", module_name,
               (unsigned long)GetLastError());
        free(wname);
        return 0;
    }

    SIZE_T bytes = (wcslen(wname) + 1) * sizeof(wchar_t);
    void *remote = VirtualAllocEx(proc, NULL, bytes, MEM_COMMIT | MEM_RESERVE,
                                  PAGE_READWRITE);
    if (!remote) {
        cb_log("分离 %s 失败：VirtualAllocEx 错误 %lu", module_name,
               (unsigned long)GetLastError());
        CloseHandle(proc);
        free(wname);
        return 0;
    }

    int ok = 0;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (WriteProcessMemory(proc, remote, wname, bytes, NULL)) {
        FARPROC get_mod = GetProcAddress(k32, "GetModuleHandleW");
        HANDLE th = CreateRemoteThread(proc, NULL, 0,
                                       (LPTHREAD_START_ROUTINE)get_mod, remote,
                                       0, NULL);
        DWORD base = 0;
        if (th) {
            WaitForSingleObject(th, 5000);
            GetExitCodeThread(th, &base);
            CloseHandle(th);
        }
        if (base) {
            FARPROC free_lib = GetProcAddress(k32, "FreeLibrary");
            th = CreateRemoteThread(proc, NULL, 0,
                                    (LPTHREAD_START_ROUTINE)free_lib,
                                    (LPVOID)(ULONG_PTR)base, 0, NULL);
            if (th) {
                WaitForSingleObject(th, 5000);
                DWORD code = 0;
                GetExitCodeThread(th, &code);
                ok = (code != 0);
                CloseHandle(th);
            }
        } else {
            cb_log("分离 %s 失败：GetModuleHandleW 返回 0", module_name);
        }
    }
    VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    CloseHandle(proc);
    free(wname);

    if (ok && cb_is_module_loaded(pid, module_name)) {
        cb_log("分离 %s：FreeLibrary 返回成功但模块仍在列表中，判定失败", module_name);
        ok = 0;
    }
    cb_log("分离模块 %s -> %s", module_name, ok ? "成功" : "失败");
    return ok;
}

void cb_log_jiyu_location(void) {
    static int done = 0;
    if (done) return;
    done = 1;

    static const wchar_t *keys[] = {
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\e-Learning Class V6.0",
        L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\e-Learning Class V6.0",
    };
    for (int i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++) {
        HKEY k = NULL;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keys[i], 0, KEY_READ, &k) != ERROR_SUCCESS)
            continue;
        wchar_t buf[MAX_PATH * 2] = {0};
        DWORD size = sizeof(buf);
        DWORD type = 0;
        LONG r = RegQueryValueExW(k, L"DisplayIcon", NULL, &type,
                                  (BYTE *)buf, &size);
        RegCloseKey(k);
        if (r != ERROR_SUCCESS || !buf[0]) continue;

        char u8[MAX_PATH * 3] = "";
        WideCharToMultiByte(CP_UTF8, 0, buf, -1, u8, sizeof(u8), NULL, NULL);
        cb_log("注册表定位极域：%s", u8);
        return;
    }
    cb_log("注册表未找到极域安装项（不影响按进程注入）");
}

void cb_sibling_path(const char *file_name, char *out, int outlen) {
    /* 输出 UTF-8：用户名/临时目录含中文时必须用宽字符取路径再转 UTF-8，
       否则后续 cb_wide_from_u8 会按 UTF-8 误解码导致注入失败 */
    wchar_t self[MAX_PATH * 4] = {0};
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH * 4);
    char dir_u8[MAX_PATH * 4] = "";
    if (n == 0 || n >= MAX_PATH * 4) {
        dir_u8[0] = 0;
    } else {
        WideCharToMultiByte(CP_UTF8, 0, self, -1, dir_u8, sizeof(dir_u8), NULL, NULL);
    }
    char *slash = dir_u8[0] ? strrchr(dir_u8, '\\') : NULL;
    if (slash) *(slash + 1) = 0;
    else dir_u8[0] = 0;
    snprintf(out, (size_t)outlen, "%s%s", dir_u8, file_name ? file_name : "");
}