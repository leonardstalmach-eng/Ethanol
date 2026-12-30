#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

/*
 * vodka_eb_launch.exe
 *
 * Launches vodka.exe suspended and redirects its main-thread entry point (ctx.Rcx)
 * to a small x86_64 stub that calls LoadLibraryW(d3d12_eb_shim.dll) ON THE REAL MAIN
 * THREAD after LdrInitializeThunk and before mainCRTStartup, then jumps to the
 * original entry point.
 *
 * Why main-thread entry hijack instead of CreateRemoteThread?
 * Creating a remote thread in a CREATE_SUSPENDED process runs mimalloc's process init
 * on the remote thread, and when that remote thread exits, mimalloc tears down
 * _mi_heap_main->tld (NULL + 0x18 crash on worker threads). Running LoadLibraryW on
 * the real main thread avoids extra threads completely.
 */

static void append_quoted_arg(wchar_t *dst, size_t cap, const wchar_t *arg) {
    size_t len = wcslen(dst);
    int need_quotes = (*arg == L'\0' || wcschr(arg, L' ') != NULL || wcschr(arg, L'\t') != NULL || wcschr(arg, L'"') != NULL);
    if (len > 0 && len + 1 < cap) {
        dst[len++] = L' ';
        dst[len] = L'\0';
    }
    if (!need_quotes) {
        wcsncat(dst, arg, cap - len - 1);
        return;
    }
    if (len + 1 < cap) dst[len++] = L'"';
    for (const wchar_t *p = arg; *p && len + 2 < cap; ++p) {
        if (*p == L'"') {
            if (len + 2 < cap) {
                dst[len++] = L'\\';
                dst[len++] = L'"';
            }
        } else {
            dst[len++] = *p;
        }
    }
    if (len + 1 < cap) dst[len++] = L'"';
    dst[len] = L'\0';
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fwprintf(stderr, L"Usage: vodka_eb_launch.exe <target.exe> [args...]\n");
        return 2;
    }

    wchar_t self_path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, self_path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        fwprintf(stderr, L"[vodka_eb_launch] GetModuleFileNameW failed: %lu\n", GetLastError());
        return 3;
    }
    wchar_t *slash = wcsrchr(self_path, L'\\');
    if (!slash) slash = wcsrchr(self_path, L'/');
    if (slash) *(slash + 1) = L'\0';

    wchar_t dll_path[MAX_PATH];
    _snwprintf(dll_path, MAX_PATH, L"%lsd3d12_eb_shim.dll", self_path);
    dll_path[MAX_PATH - 1] = L'\0';

    if (GetFileAttributesW(dll_path) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"[vodka_eb_launch] Missing shim DLL: %ls\n", dll_path);
        return 4;
    }

    wchar_t cmdline[32768];
    cmdline[0] = L'\0';
    for (int i = 1; i < argc; ++i) {
        append_quoted_arg(cmdline, sizeof(cmdline) / sizeof(cmdline[0]), argv[i]);
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);

    if (!CreateProcessW(argv[1], cmdline, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        fwprintf(stderr, L"[vodka_eb_launch] CreateProcessW('%ls') failed: %lu\n", argv[1], GetLastError());
        return 5;
    }

    CONTEXT ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(pi.hThread, &ctx)) {
        fwprintf(stderr, L"[vodka_eb_launch] GetThreadContext failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 6);
        return 6;
    }

    uint64_t orig_entry = ctx.Rcx;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    uint64_t load_lib_w = (uint64_t)(uintptr_t)GetProcAddress(k32, "LoadLibraryW");

    /* Allocate 4096 bytes RWX in child: [0..255] = stub code, [256..] = UTF-16 DLL path */
    BYTE *remote = (BYTE *)VirtualAllocEx(pi.hProcess, NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        fwprintf(stderr, L"[vodka_eb_launch] VirtualAllocEx failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 7);
        return 7;
    }

    uint64_t remote_dll_str = (uint64_t)(uintptr_t)(remote + 256);
    BYTE stub[64];
    size_t pos = 0;

    /* push rbp; mov rbp, rsp; push rcx; push rdx; and rsp, -16; sub rsp, 0x20 */
    const BYTE prolog[] = {
        0x55,                         /* push rbp */
        0x48, 0x89, 0xE5,             /* mov rbp, rsp */
        0x51,                         /* push rcx */
        0x52,                         /* push rdx */
        0x48, 0x83, 0xE4, 0xF0,       /* and rsp, -16 */
        0x48, 0x83, 0xEC, 0x20        /* sub rsp, 0x20 */
    };
    memcpy(stub + pos, prolog, sizeof(prolog));
    pos += sizeof(prolog);

    /* mov rcx, remote_dll_str */
    stub[pos++] = 0x48; stub[pos++] = 0xB9;
    memcpy(stub + pos, &remote_dll_str, 8); pos += 8;

    /* mov rax, LoadLibraryW; call rax */
    stub[pos++] = 0x48; stub[pos++] = 0xB8;
    memcpy(stub + pos, &load_lib_w, 8); pos += 8;
    stub[pos++] = 0xFF; stub[pos++] = 0xD0;

    /* lea rsp, [rbp - 16]; pop rdx; pop rcx; pop rbp */
    const BYTE epilog[] = {
        0x48, 0x8D, 0x65, 0xF0,       /* lea rsp, [rbp - 16] */
        0x5A,                         /* pop rdx */
        0x59,                         /* pop rcx */
        0x5D                          /* pop rbp */
    };
    memcpy(stub + pos, epilog, sizeof(epilog));
    pos += sizeof(epilog);

    /* mov rax, orig_entry; jmp rax */
    stub[pos++] = 0x48; stub[pos++] = 0xB8;
    memcpy(stub + pos, &orig_entry, 8); pos += 8;
    stub[pos++] = 0xFF; stub[pos++] = 0xE0;

    SIZE_T dll_bytes = (wcslen(dll_path) + 1) * sizeof(wchar_t);
    if (!WriteProcessMemory(pi.hProcess, remote, stub, pos, NULL) ||
        !WriteProcessMemory(pi.hProcess, remote + 256, dll_path, dll_bytes, NULL)) {
        fwprintf(stderr, L"[vodka_eb_launch] WriteProcessMemory failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 8);
        return 8;
    }

    ctx.Rcx = (uint64_t)(uintptr_t)remote;
    if (!SetThreadContext(pi.hThread, &ctx)) {
        fwprintf(stderr, L"[vodka_eb_launch] SetThreadContext failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 9);
        return 9;
    }

    fwprintf(stderr, L"[vodka_eb_launch] Main-thread stub=%p orig_entry=0x%llx dll='%ls'\n",
             (void *)remote, (unsigned long long)orig_entry, dll_path);
    fflush(stderr);

    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);

    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)exit_code;
}
