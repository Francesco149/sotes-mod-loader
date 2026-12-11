// core/verfwd.c — the 17 version.dll exports, forwarded at run time to the SYSTEM's version.dll.
//
// Up to 0.1.x they were static forwards to `realver.dll`, a copy of the system DLL the installer put beside us: a
// missing copy was a "realver.dll was not found" box before the game, and one left by an older tool (the 2026 voice
// patch, another proxy) ran inside the game with us.  Now nothing beside the game is needed; `realver.dll` is only the
// fallback when the system DLL can't be loaded (a Proton prefix without one).
//
// Each export is a thunk: resolve on the first call, then a tail jump (the stack and registers as the caller left them).
// Unresolvable = return 0 with the callee's stack cleanup (every function here fails with 0).
#include "loader_internal.h"
#include <stdio.h>
#include <stdint.h>

#define EXPORTS(X) \
    X(0, "GetFileVersionInfoA", 16)     X(1, "GetFileVersionInfoByHandle", 16) X(2, "GetFileVersionInfoExA", 20) \
    X(3, "GetFileVersionInfoExW", 20)   X(4, "GetFileVersionInfoSizeA", 8)     X(5, "GetFileVersionInfoSizeExA", 12) \
    X(6, "GetFileVersionInfoSizeExW", 12) X(7, "GetFileVersionInfoSizeW", 8)   X(8, "GetFileVersionInfoW", 16) \
    X(9, "VerFindFileA", 32)            X(10, "VerFindFileW", 32)              X(11, "VerInstallFileA", 32) \
    X(12, "VerInstallFileW", 32)        X(13, "VerLanguageNameA", 12)          X(14, "VerLanguageNameW", 12) \
    X(15, "VerQueryValueA", 16)         X(16, "VerQueryValueW", 16)

#define NAME(i, n, b) n,
static const char *const g_name[] = { EXPORTS(NAME) };
void *g_ver_fn[17] asm("oss_ver_fn");

void ver_resolve(int i) asm("oss_ver_resolve");
__attribute__((force_align_arg_pointer)) void ver_resolve(int i) {
    static HMODULE real; static volatile LONG tried;
    DWORD err = GetLastError();
    if (!InterlockedExchange(&tried, 1) || !real) {
        char p[MAX_PATH];
        UINT n = GetSystemDirectoryA(p, MAX_PATH - 16);       // a 32-bit process: SysWOW64, through the redirector
        HMODULE self = NULL, m = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)g_name, &self);
        if (n) { lstrcpyA(p + n, "\\version.dll"); m = LoadLibraryA(p); }
        if (!m || m == self) {
            _snprintf(p, sizeof p, "%srealver.dll", g_gamedir); p[sizeof p - 1] = 0;
            m = LoadLibraryA(p);
            ml_log("[loader] the system version.dll did not load — realver.dll %s", m && m != self ? "used instead" : "isn't there either (file version queries fail)");
        }
        if (m != self) real = m;
    }
    if (real) g_ver_fn[i] = (void *)GetProcAddress(real, g_name[i]);
    SetLastError(err);
}

#define THUNK(i, n, b) __asm__( \
    ".text\n.globl _oss_ver_" #i "\n_oss_ver_" #i ":\n" \
    "  cmpl $0, oss_ver_fn+4*" #i "\n  jne 1f\n" \
    "  pushal\n  pushl $" #i "\n  call oss_ver_resolve\n  addl $4, %esp\n  popal\n" \
    "  cmpl $0, oss_ver_fn+4*" #i "\n  jne 1f\n" \
    "  xorl %eax, %eax\n  ret $" #b "\n" \
    "1:\n  jmp *oss_ver_fn+4*" #i "\n");
EXPORTS(THUNK)
#undef THUNK
