// Diagnostic build: hooks all outbound UDP send paths in every loaded module
// and logs what the AC Evo server-browser actually emits.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "psapi.lib")

typedef int  (WSAAPI *sendto_fn)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int  (WSAAPI *send_fn)(SOCKET, const char *, int, int);
typedef int  (WSAAPI *wsasend_fn)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);

static sendto_fn  RealSendTo;
static send_fn    RealSend;
static wsasend_fn RealWSASend;
static SRWLOCK    LogLock = SRWLOCK_INIT;
static INIT_ONCE  Once = INIT_ONCE_STATIC_INIT;
static volatile LONG TotalLogged;

static void LogLine(const char *s) {
    char path[MAX_PATH], line[512]; DWORD n;
    GetTempPathA(MAX_PATH, path);
    lstrcatA(path, "acevo-diag.log");
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        int len = wsprintfA(line, "%lu %s\r\n", GetTickCount(), s);
        WriteFile(h, line, (DWORD)len, &n, NULL);
        CloseHandle(h);
    }
}

static void HexInto(char *out, const unsigned char *d, int n) {
    static const char *hx = "0123456789abcdef";
    int i;
    for (i = 0; i < n && i < 24; i++) {
        out[i * 2]     = hx[(d[i] >> 4) & 0xF];
        out[i * 2 + 1] = hx[d[i] & 0xF];
    }
    out[i * 2] = 0;
}

static void FmtAddr(const struct sockaddr *sa, char *out) {
    if (!sa) { lstrcpyA(out, "?"); return; }
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        const unsigned char *b = (const unsigned char *)&in->sin_addr;
        wsprintfA(out, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], (unsigned)ntohs(in->sin_port));
    } else if (sa->sa_family == AF_INET6) {
        lstrcpyA(out, "[ipv6]");
    } else {
        wsprintfA(out, "af=%d", (int)sa->sa_family);
    }
}

static void LogPacket(const char *fn, int len, const char *data, const struct sockaddr *to) {
    char hex[64], addr[64], line[512];
    if (InterlockedIncrement(&TotalLogged) > 20000) return;
    HexInto(hex, (const unsigned char *)data, len < 0 ? 0 : len);
    FmtAddr(to, addr);
    wsprintfA(line, "%s len=%d dst=%s data=%s", fn, len, addr, hex);
    AcquireSRWLockExclusive(&LogLock);
    LogLine(line);
    ReleaseSRWLockExclusive(&LogLock);
}

static int WSAAPI HookSendTo(SOCKET s, const char *buf, int len, int flags,
                             const struct sockaddr *to, int tolen) {
    LogPacket("sendto", len, buf, to);
    return RealSendTo ? RealSendTo(s, buf, len, flags, to, tolen) : SOCKET_ERROR;
}
static int WSAAPI HookSend(SOCKET s, const char *buf, int len, int flags) {
    LogPacket("send", len, buf, NULL);
    return RealSend ? RealSend(s, buf, len, flags) : SOCKET_ERROR;
}
static int WSAAPI HookWSASend(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD sent,
                              DWORD flags, LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr) {
    if (count > 0 && bufs) {
        LogPacket("WSASend", (int)bufs[0].len, bufs[0].buf, NULL);
    }
    return RealWSASend ? RealWSASend(s, bufs, count, sent, flags, ov, cr) : SOCKET_ERROR;
}

// Walk the import table of one module and hook sendto/send/WSASend.
static int PatchModule(HMODULE mod, const char *modname) {
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress);
    int patched = 0;
    for (; d->Name; d++) {
        IMAGE_THUNK_DATA64 *iat = (IMAGE_THUNK_DATA64 *)(base + d->FirstThunk);
        for (; iat->u1.Function; iat++) {
            FARPROC cur = (FARPROC)(ULONG_PTR)iat->u1.Function;
            void *hook = NULL;
            if (RealSendTo && cur == (FARPROC)RealSendTo) hook = HookSendTo;
            else if (RealSend && cur == (FARPROC)RealSend) hook = HookSend;
            else if (RealWSASend && cur == (FARPROC)RealWSASend) hook = HookWSASend;
            if (!hook) continue;
            DWORD old;
            if (VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), PAGE_READWRITE, &old)) {
                iat->u1.Function = (ULONGLONG)(ULONG_PTR)hook;
                VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), old, &old);
                FlushInstructionCache(GetCurrentProcess(), &iat->u1.Function, sizeof(ULONGLONG));
                patched++;
            }
        }
    }
    if (patched) {
        char line[256];
        wsprintfA(line, "patched %d slot(s) in %s", patched, modname);
        LogLine(line);
    }
    return patched;
}

static BOOL CALLBACK InitProc(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE ws2 = LoadLibraryW(L"ws2_32.dll");
    if (!ws2) { LogLine("ERROR: cannot load ws2_32"); return TRUE; }
    RealSendTo  = (sendto_fn) GetProcAddress(ws2, "sendto");
    RealSend    = (send_fn)   GetProcAddress(ws2, "send");
    RealWSASend = (wsasend_fn)GetProcAddress(ws2, "WSASend");
    if (!RealSendTo || !RealSend || !RealWSASend) { LogLine("ERROR: missing real pointers"); return TRUE; }
    LogLine("=== diag loaded, patching all modules ===");

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me; me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me)) {
            do {
                char nm[MAX_PATH];
                WideCharToMultiByte(CP_ACP, 0, me.szModule, -1, nm, MAX_PATH, NULL, NULL);
                PatchModule((HMODULE)me.modBaseAddr, nm);
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
    } else {
        LogLine("ERROR: module snapshot failed");
    }
    LogLine("=== patching complete ===");
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved) {
    (void)h; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        InitOnceExecuteOnce(&Once, InitProc, NULL, NULL);
    }
    return TRUE;
}
