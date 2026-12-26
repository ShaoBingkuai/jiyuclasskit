/* hookengine.c - 自写 inline hook 引擎（32 位 x86）
 *
 * 加固点：
 *   1. 改写代码前挂起本进程其它线程，避免别的线程正好执行被覆盖的指令；
 *   2. 指令长度解码只接受能确定的情况，遇到未知 opcode 直接拒绝安装，
 *      绝不冒险按错误长度覆盖（否则跳板会跳到指令中间导致崩溃）。
 */
#include "hookengine.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <string.h>

/* ---------------- 指令长度 ---------------- */

/* 解析 ModRM/SIB/disp，返回字节数（不含操作码） */
static int modrm_len(const unsigned char *p) {
    unsigned char modrm = p[0];
    int mod = (modrm >> 6) & 3;
    int rm = modrm & 7;
    int i = 1;
    if (mod == 3) return i;
    if (rm == 4) {
        unsigned char sib = p[i++];
        int base = sib & 7;
        if (mod == 0 && base == 5) i += 4;
        else if (mod == 1) i += 1;
        else if (mod == 2) i += 4;
    } else {
        if (mod == 0 && rm == 5) i += 4;
        else if (mod == 1) i += 1;
        else if (mod == 2) i += 4;
    }
    return i;
}

/* 返回值：指令长度；0 表示无法安全解码；-1 表示含相对跳转（不搬迁） */
int cb_instr_len(const unsigned char *c) {
    int i = 0;
    int opsize16 = 0;
    unsigned char op;

    for (int n = 0; n < 4; n++) {
        unsigned char p = c[i];
        if (p == 0x66) { opsize16 = 1; i++; }
        else if (p == 0x67 || p == 0xF0 || p == 0xF2 || p == 0xF3 ||
                 p == 0x2E || p == 0x36 || p == 0x3E || p == 0x26 ||
                 p == 0x64 || p == 0x65) i++;
        else break;
    }

    op = c[i++];

    if (op >= 0x40 && op <= 0x4F) return i;                     /* inc/dec reg */
    if (op >= 0x50 && op <= 0x5F) return i;                     /* push/pop reg */
    if (op >= 0x90 && op <= 0x97) return i;                     /* nop/xchg */
    if (op >= 0xB0 && op <= 0xB7) return i + 1;                 /* mov r8, imm8 */
    if (op >= 0xB8 && op <= 0xBF) return i + (opsize16 ? 2 : 4);/* mov r32, imm32 */
    if (op >= 0x70 && op <= 0x7F) return -1;                    /* Jcc rel8 */
    if (op >= 0xE0 && op <= 0xE3) return -1;                    /* loop/jcxz */

    switch (op) {
    /* 常见“无立即数、带 ModRM”的算术/逻辑/移位指令 */
    case 0x00: case 0x01: case 0x02: case 0x03:
    case 0x08: case 0x09: case 0x0A: case 0x0B:
    case 0x10: case 0x11: case 0x12: case 0x13:
    case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x20: case 0x21: case 0x22: case 0x23:
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x38: case 0x39: case 0x3A: case 0x3B:
    case 0x84: case 0x85: case 0x86: case 0x87:
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0x8D: case 0x8F: case 0x63:
    case 0xD0: case 0xD1: case 0xD2: case 0xD3:
    case 0xFE: case 0xFF:
        return i + modrm_len(c + i);

    /* ModRM + imm8 */
    case 0x6B: case 0x80: case 0x82: case 0x83:
    case 0xC0: case 0xC1: case 0xC6:
        return i + modrm_len(c + i) + 1;

    /* ModRM + imm32/16 */
    case 0x69: case 0x81: case 0xC7:
        return i + modrm_len(c + i) + (opsize16 ? 2 : 4);

    /* 无 ModRM + 立即数 */
    case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C:
    case 0x34: case 0x3C: case 0x6A: case 0xA8: case 0xCD:
        return i + 1;
    case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D:
    case 0x35: case 0x3D: case 0x68: case 0xA9:
        return i + (opsize16 ? 2 : 4);

    /* 无操作数 */
    case 0xC3: case 0xCB: case 0x90: case 0xC9: case 0xCC:
        return i;
    case 0xC2: case 0xCA:
        return i + 2;

    /* 相对跳转：不搬迁 */
    case 0xE8: case 0xE9: case 0xEB: case 0xEA:
        return -1;

    /* F6/F7：只有 test 形式带立即数 */
    case 0xF6: {
        int l = modrm_len(c + i);
        unsigned char modrm = c[i];
        int reg = (modrm >> 3) & 7;
        return i + l + ((reg <= 1) ? 1 : 0);
    }
    case 0xF7: {
        int l = modrm_len(c + i);
        unsigned char modrm = c[i];
        int reg = (modrm >> 3) & 7;
        return i + l + ((reg <= 1) ? (opsize16 ? 2 : 4) : 0);
    }

    case 0x0F: {
        unsigned char op2 = c[i++];
        if (op2 >= 0x80 && op2 <= 0x8F) return -1;      /* Jcc rel32 */
        switch (op2) {
        case 0x10: case 0x11: case 0x28: case 0x29:
        case 0x2E: case 0x2F: case 0xAF:
        case 0xB6: case 0xB7: case 0xBE: case 0xBF:
        case 0x1F:
            return i + modrm_len(c + i);
        case 0x70: case 0xC6: case 0xA4: case 0xAC: case 0xBA:
            return i + modrm_len(c + i) + 1;
        default:
            return 0;                                   /* 未知，拒绝安装 */
        }
    }

    default:
        return 0;                                       /* 未知，拒绝安装 */
    }
}

/* ---------------- 线程挂起 ---------------- */

#define CB_MAX_SUSPEND 128

static int suspend_others(HANDLE *hs) {
    DWORD pid = GetCurrentProcessId();
    DWORD me = GetCurrentThreadId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    THREADENTRY32 te;
    memset(&te, 0, sizeof(te));
    te.dwSize = sizeof(te);
    int n = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
            if (n >= CB_MAX_SUSPEND) break;
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
            if (!h) continue;
            if (SuspendThread(h) == (DWORD)-1) {
                CloseHandle(h);
                continue;
            }
            hs[n++] = h;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}

static void resume_others(HANDLE *hs, int n) {
    for (int i = 0; i < n; i++) {
        ResumeThread(hs[i]);
        CloseHandle(hs[i]);
    }
}

/* ---------------- 安装/卸载 ---------------- */

static void write_jmp(void *target, void *detour, int len) {
    DWORD old = 0;
    VirtualProtect(target, (SIZE_T)len, PAGE_EXECUTE_READWRITE, &old);
    unsigned char *p = (unsigned char *)target;
    p[0] = 0xE9;
    *(int *)(p + 1) = (int)((unsigned char *)detour - (p + 5));
    for (int i = 5; i < len; i++) p[i] = 0x90;
    FlushInstructionCache(GetCurrentProcess(), target, (SIZE_T)len);
    VirtualProtect(target, (SIZE_T)len, old, &old);
}

/* 跟随函数开头的跳转（Win10 起 kernel32/user32 大量导出是 jmp kernelbase 的跳板） */
static void *follow_jumps(void *target) {
    unsigned char *p = (unsigned char *)target;
    for (int i = 0; i < 8; i++) {
        if (p[0] == 0xE9) {
            p = p + 5 + *(int *)(p + 1);
        } else if (p[0] == 0xEB) {
            p = p + 2 + *(signed char *)(p + 1);
        } else {
            break;
        }
    }
    return p;
}

int cb_hook_install(CbHook *h, void *target, void *detour) {
    if (!h || !target || !detour) return 0;
    memset(h, 0, sizeof(*h));
    target = follow_jumps(target);
    h->target = target;
    h->detour = detour;

    const unsigned char *code = (const unsigned char *)target;
    int need = 0;
    while (need < 5) {
        int l = cb_instr_len(code + need);
        if (l <= 0) return 0;            /* 解不了或含相对跳转：不装 */
        need += l;
        if (need > (int)sizeof(h->backup)) return 0;
    }
    h->backup_len = need;
    memcpy(h->backup, code, (SIZE_T)need);

    unsigned char *tr = (unsigned char *)VirtualAlloc(
        NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) return 0;
    memcpy(tr, code, (SIZE_T)need);
    tr[need] = 0xE9;
    *(int *)(tr + need + 1) =
        (int)((unsigned char *)target + need - (tr + need + 5));
    h->trampoline = tr;

    HANDLE hs[CB_MAX_SUSPEND];
    int n = suspend_others(hs);
    write_jmp(target, detour, need);
    resume_others(hs, n);

    h->active = 1;
    return 1;
}

int cb_hook_remove(CbHook *h) {
    if (!h || !h->active) return 0;
    DWORD old = 0;

    HANDLE hs[CB_MAX_SUSPEND];
    int n = suspend_others(hs);
    VirtualProtect(h->target, (SIZE_T)h->backup_len, PAGE_EXECUTE_READWRITE, &old);
    memcpy(h->target, h->backup, (SIZE_T)h->backup_len);
    FlushInstructionCache(GetCurrentProcess(), h->target, (SIZE_T)h->backup_len);
    VirtualProtect(h->target, (SIZE_T)h->backup_len, old, &old);
    resume_others(hs, n);

    if (h->trampoline) VirtualFree(h->trampoline, 0, MEM_RELEASE);
    h->trampoline = NULL;
    h->active = 0;
    return 1;
}
