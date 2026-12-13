// AC Evo server-browser ping pacing control.
//
// v2: the game now ships its own lobby-ping pacing flags
//     (lobby_ping_batch_size / lobby_ping_batch_delay_ms and friends).
//     We locate those flag globals by signature and write the user's
//     requested rate into them. That gives an exact, game-native pacing
//     rate without intercepting sockets.
//
//     If the flags cannot be found (older builds), we fall back to the
//     original ws2_32!sendto IAT shim.
//
// Build: x64 DLL only.

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <winnt.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "user32.lib")

static HMODULE g_Self;

// ---------------------------------------------------------------------------
// logging
// ---------------------------------------------------------------------------
static void LogRaw(const char *s) {
    char path[MAX_PATH], line[640]; DWORD n;
    GetTempPathA(MAX_PATH, path); lstrcatA(path, "acevo-udp-pacer.log");
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        int len = wsprintfA(line, "%lu %s\r\n", GetTickCount(), s);
        WriteFile(h, line, (DWORD)len, &n, NULL);
        CloseHandle(h);
    }
}
static void Logf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);
    LogRaw(buf);
}

// ---------------------------------------------------------------------------
// settings
// ---------------------------------------------------------------------------
typedef struct {
    int  batchSize;
    int  batchDelayMs;
    int  artificialPayload;   // -1 = leave alone
    int  groupTargetIps;      // -1 = leave alone
    int  hasArtificial;
    int  hasGroup;
    int  mode;                // 0=auto 1=native 2=hook
} Settings;

static Settings g_Cfg;
static char     g_IniPath[MAX_PATH];
static FILETIME g_IniWriteTime;
static int      g_HasWriteTime;

static char *g_Ini;
static DWORD g_IniLen;

static void *g_FlagSize, *g_FlagDelay, *g_FlagPad, *g_FlagGroup;
static int   g_AppliedMode;   // 0 = none, 1 = native flags, 2 = sendto hook, 3 = failed

static const char kDefaultIni[] =
"# AC Evo server-browser ping pacing.\r\n"
"#\r\n"
"# This file is created automatically on first inject. Edit it and save while\r\n"
"# the game is running: the new rate is applied automatically, no restart.\r\n"
"#\r\n"
"# The game's own default is 25 pings / 10 ms = 2500 pings/second.\r\n"
"# The default here is 1000 pings/second, which is slower and safer.\r\n"
"#\r\n"
"# rate = pings/second = batch_size * 1000 / batch_delay_ms\r\n"
"#   2500 = game default     1500 = mild\r\n"
"#   1000 = default here      500 = aggressive\r\n"
"rate=1000\r\n"
"\r\n"
"# Advanced: set the two knobs directly instead of rate.\r\n"
"# batch_size=25\r\n"
"# batch_delay_ms=25\r\n"
"\r\n"
"# auto | native | hook\r\n"
"mode=auto\r\n"
"\r\n"
"# Extra zero bytes appended to each ping (0 = plain 10-byte packet).\r\n"
"# artificial_payload=0\r\n"
"\r\n"
"# Collapse servers that share an IP (1/0).\r\n"
"# group_target_ips=1\r\n";

static int FileExists(const char *p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int GetWriteTime(const char *p, FILETIME *ft) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(p, GetFileExInfoStandard, &d)) return 0;
    *ft = d.ftLastWriteTime;
    return 1;
}

static int WriteDefaultIni(const char *path) {
    HANDLE h; DWORD n;
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, kDefaultIni, (DWORD)(sizeof(kDefaultIni) - 1), &n, NULL);
    CloseHandle(h);
    return 1;
}

static void EnsureIni(void) {
    char self[MAX_PATH], dllPath[MAX_PATH], tmpPath[MAX_PATH];
    dllPath[0] = tmpPath[0] = 0;
    g_IniPath[0] = 0;

    if (GetModuleFileNameA((HMODULE)g_Self, self, MAX_PATH)) {
        char *slash = strrchr(self, '\\');
        if (slash) {
            *(slash + 1) = 0;
            lstrcpynA(dllPath, self, MAX_PATH);
            lstrcatA(dllPath, "udp_pacer.ini");
        }
    }
    GetTempPathA(MAX_PATH, tmpPath);
    lstrcatA(tmpPath, "acevo-udp-pacer.ini");

    if (dllPath[0] && FileExists(dllPath)) { lstrcpynA(g_IniPath, dllPath, MAX_PATH); return; }
    if (FileExists(tmpPath))              { lstrcpynA(g_IniPath, tmpPath, MAX_PATH); return; }

    // none yet: create one with sane defaults
    if (dllPath[0] && WriteDefaultIni(dllPath)) {
        lstrcpynA(g_IniPath, dllPath, MAX_PATH);
        Logf("created default config: %s", dllPath);
        return;
    }
    if (WriteDefaultIni(tmpPath)) {
        lstrcpynA(g_IniPath, tmpPath, MAX_PATH);
        Logf("created default config: %s", tmpPath);
    }
}

static void FreeIni(void) {
    if (g_Ini) { HeapFree(GetProcessHeap(), 0, g_Ini); g_Ini = NULL; }
    g_IniLen = 0;
}

static int LoadIni(void) {
    HANDLE h; DWORD got = 0, size;
    FreeIni();
    if (!g_IniPath[0]) return 0;
    h = CreateFileA(g_IniPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    size = GetFileSize(h, NULL);
    if (size > 0 && size < 65536) {
        g_Ini = (char *)HeapAlloc(GetProcessHeap(), 0, size + 1);
        if (g_Ini && ReadFile(h, g_Ini, size, &got, NULL)) {
            g_Ini[got] = 0;
            g_IniLen = got;
        } else {
            FreeIni();
        }
    }
    CloseHandle(h);
    return g_Ini != NULL;
}

// returns 1 if key was present
static int IniGet(const char *key, char *out, int outLen) {
    char *p, *end;
    int klen = lstrlenA(key);
    if (!g_Ini) return 0;
    p = g_Ini;
    end = g_Ini + g_IniLen;
    while (p < end) {
        char *lineEnd = p;
        char *eq;
        while (lineEnd < end && *lineEnd != '\n' && *lineEnd != '\r') lineEnd++;
        // trim leading spaces
        while (p < lineEnd && (*p == ' ' || *p == '\t')) p++;
        if (p < lineEnd && *p != '#' && *p != ';') {
            eq = p;
            while (eq < lineEnd && *eq != '=') eq++;
            if (eq < lineEnd) {
                char *ks = p, *ke = eq, *vs = eq + 1, *ve = lineEnd;
                while (ke > ks && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                while (vs < ve && (*vs == ' ' || *vs == '\t')) vs++;
                while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
                if ((int)(ke - ks) == klen && _strnicmp(ks, key, klen) == 0) {
                    int n = (int)(ve - vs);
                    if (n >= outLen) n = outLen - 1;
                    memcpy(out, vs, n);
                    out[n] = 0;
                    return 1;
                }
            }
        }
        p = lineEnd;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
    return 0;
}

static int IniInt(const char *key, int def) {
    char buf[64];
    if (!IniGet(key, buf, sizeof(buf))) return def;
    return (int)strtol(buf, NULL, 10);
}

static void IniStr(const char *key, char *out, int n) {
    if (!IniGet(key, out, n)) out[0] = 0;
}

static void ParseConfig(void) {
    char buf[64];
    int rate;

    g_Cfg.batchSize = 25;
    g_Cfg.batchDelayMs = 25;   // 1000 pings/s sane default
    g_Cfg.mode = 0;
    g_Cfg.artificialPayload = -1;
    g_Cfg.groupTargetIps = -1;
    g_Cfg.hasArtificial = 0;
    g_Cfg.hasGroup = 0;

    IniStr("mode", buf, sizeof(buf));
    if (_stricmp(buf, "native") == 0) g_Cfg.mode = 1;
    else if (_stricmp(buf, "hook") == 0) g_Cfg.mode = 2;

    g_Cfg.batchSize    = IniInt("batch_size", g_Cfg.batchSize);
    g_Cfg.batchDelayMs = IniInt("batch_delay_ms", g_Cfg.batchDelayMs);
    rate = IniInt("rate", 0);
    if (rate > 0) {
        long long d = ((long long)g_Cfg.batchSize * 1000 + rate / 2) / rate;
        if (d < 1) d = 1;
        g_Cfg.batchDelayMs = (int)d;
    }
    if (IniGet("artificial_payload", buf, sizeof(buf))) {
        g_Cfg.artificialPayload = (int)strtol(buf, NULL, 10);
        g_Cfg.hasArtificial = 1;
    }
    if (IniGet("group_target_ips", buf, sizeof(buf))) {
        g_Cfg.groupTargetIps = (int)strtol(buf, NULL, 10);
        g_Cfg.hasGroup = 1;
    }

    if (g_Cfg.batchSize < 1) g_Cfg.batchSize = 1;
    if (g_Cfg.batchSize > 5000) g_Cfg.batchSize = 5000;
    if (g_Cfg.batchDelayMs < 1) g_Cfg.batchDelayMs = 1;
    if (g_Cfg.batchDelayMs > 60000) g_Cfg.batchDelayMs = 60000;
}

// ---------------------------------------------------------------------------
// PE helpers
// ---------------------------------------------------------------------------
static IMAGE_NT_HEADERS64 *NtHeaders(HMODULE m) {
    BYTE *b = (BYTE *)m;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)b;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(b + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;
    return nt;
}

static IMAGE_SECTION_HEADER *FindSection(HMODULE m, const char *name) {
    IMAGE_NT_HEADERS64 *nt = NtHeaders(m);
    IMAGE_SECTION_HEADER *s;
    int i, n;
    if (!nt) return NULL;
    s = IMAGE_FIRST_SECTION(nt);
    n = nt->FileHeader.NumberOfSections;
    for (i = 0; i < n; i++, s++)
        if (_strnicmp((const char *)s->Name, name, 8) == 0) return s;
    return NULL;
}

static int InImage(BYTE *base, size_t imageSize, void *p, size_t len) {
    return (BYTE *)p >= base && (BYTE *)p + len <= base + imageSize;
}

static int IsWritableVa(HMODULE m, void *p, size_t len) {
    IMAGE_NT_HEADERS64 *nt = NtHeaders(m);
    IMAGE_SECTION_HEADER *s;
    int i;
    BYTE *base = (BYTE *)m;
    if (!nt) return 0;
    if (!InImage(base, nt->OptionalHeader.SizeOfImage, p, len)) return 0;
    s = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        BYTE *start = base + s->VirtualAddress;
        BYTE *end = start + (s->Misc.VirtualSize ? s->Misc.VirtualSize : s->SizeOfRawData);
        if ((BYTE *)p >= start && (BYTE *)p + len <= end)
            return (s->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    }
    return 0;
}

static int PrintableName(const char *s, size_t max) {
    size_t i;
    for (i = 0; i < max; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0) return i > 0;
        if (c < 32 || c > 126) return 0;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// locate a gflags int32 variable by scanning the registration stub.
//
// The MSVC code generated for a DEFINE/Register of an int32 flag looks like:
//   lea rax,[rip+meta]; mov [rsp+28h],rax
//   lea r9,[rip+file]
//   lea rax,[rip+value]          <-- the variable we want
//   lea r8,[rip+description]
//   mov [rsp+20h],rax
//   lea rdx,[rip+name]
//   lea rcx,[rip+registry]
//   call gflags_register
//
// We match that shape, read the name string, and return the value pointer.
// ---------------------------------------------------------------------------
static void *FindFlagValue(const char *wantedName) {
    HMODULE m = GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS64 *nt = NtHeaders(m);
    IMAGE_SECTION_HEADER *text = FindSection(m, ".text");
    BYTE *base = (BYTE *)m;
    BYTE *scan, *scanEnd;
    size_t span;
    if (!nt || !text) return NULL;

    scan = base + text->VirtualAddress;
    span = text->Misc.VirtualSize;
    if (span > nt->OptionalHeader.SizeOfImage - text->VirtualAddress)
        span = nt->OptionalHeader.SizeOfImage - text->VirtualAddress;
    scanEnd = scan + span;

    static const unsigned char pat[57] = {
        0x48,0x8D,0x05,0,0,0,0,
        0x48,0x89,0x44,0x24,0x28,
        0x4C,0x8D,0x0D,0,0,0,0,
        0x48,0x8D,0x05,0,0,0,0,
        0x4C,0x8D,0x05,0,0,0,0,
        0x48,0x89,0x44,0x24,0x20,
        0x48,0x8D,0x15,0,0,0,0,
        0x48,0x8D,0x0D,0,0,0,0,
        0xE8,0,0,0,0
    };
    static const unsigned char mask[57] = {
        1,1,1,0,0,0,0,
        1,1,1,1,1,
        1,1,1,0,0,0,0,
        1,1,1,0,0,0,0,
        1,1,1,0,0,0,0,
        1,1,1,1,1,
        1,1,1,0,0,0,0,
        1,1,1,0,0,0,0,
        1,0,0,0,0
    };

    while (scan + 57 <= scanEnd) {
        int ok = 1, i;
        if (scan[0] != 0x48 || scan[1] != 0x8D || scan[2] != 0x05) { scan++; continue; }
        for (i = 0; i < 57; i++) {
            if (mask[i] && scan[i] != pat[i]) { ok = 0; break; }
        }
        if (ok) {
            int dispVal  = *(int *)(scan + 22);
            int dispName = *(int *)(scan + 41);
            BYTE *namePtr = (scan + 45) + dispName;
            BYTE *valPtr  = (scan + 26) + dispVal;
            if (InImage(base, nt->OptionalHeader.SizeOfImage, namePtr, 1) &&
                PrintableName((const char *)namePtr, 200)) {
                if (lstrcmpA((const char *)namePtr, wantedName) == 0 &&
                    IsWritableVa(m, valPtr, sizeof(int))) {
                    return valPtr;
                }
            }
        }
        scan++;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// fallback: original ws2_32!sendto IAT shim
// ---------------------------------------------------------------------------
typedef int (WSAAPI *sendto_fn)(SOCKET, const char *, int, int, const struct sockaddr *, int);
static sendto_fn RealSendTo;
static SRWLOCK   QueueLock = SRWLOCK_INIT;
static HANDLE    QueueEvent;
static volatile LONG QueueCount;
static int       g_HookBatch = 25;
static int       g_HookDelay = 10;

#define MAX_DATAGRAM 512

typedef struct Packet {
    struct Packet *next;
    SOCKET sock; int len, flags, tolen;
    struct sockaddr_storage to;
    char data[MAX_DATAGRAM];
} Packet;
static Packet *Head, *Tail;

static Packet *Pop(void) {
    Packet *p;
    AcquireSRWLockExclusive(&QueueLock);
    p = Head;
    if (p) { Head = p->next; if (!Head) Tail = NULL; InterlockedDecrement(&QueueCount); }
    ReleaseSRWLockExclusive(&QueueLock);
    return p;
}

static DWORD WINAPI Worker(void *unused) {
    (void)unused;
    Logf("worker started; pacing %d query datagrams / %d ms", g_HookBatch, g_HookDelay);
    for (;;) {
        WaitForSingleObject(QueueEvent, INFINITE);
        for (;;) {
            int sent = 0; Packet *p;
            while (sent < g_HookBatch && (p = Pop()) != NULL) {
                RealSendTo(p->sock, p->data, p->len, p->flags,
                           (const struct sockaddr *)&p->to, p->tolen);
                HeapFree(GetProcessHeap(), 0, p);
                sent++;
            }
            if (!sent) break;
            if (sent == g_HookBatch) Sleep((DWORD)g_HookDelay);
            else break;
        }
    }
}

static int WSAAPI HookSendTo(SOCKET s, const char *buf, int len, int flags,
                             const struct sockaddr *to, int tolen) {
    // AC Evo server-browser ping: UDP, starts 05 00, 10 bytes plus optional
    // lobby_ping_batch_artificial_paket_payload padding.
    if (RealSendTo && buf && to && len >= 10 && len <= MAX_DATAGRAM &&
        (unsigned char)buf[0] == 0x05 && (unsigned char)buf[1] == 0x00 &&
        (to->sa_family == AF_INET || to->sa_family == AF_INET6) &&
        tolen > 0 && tolen <= (int)sizeof(struct sockaddr_storage)) {
        if (QueueEvent && InterlockedIncrement(&QueueCount) <= 8192) {
            Packet *p = (Packet *)HeapAlloc(GetProcessHeap(), 0, sizeof(Packet));
            if (p) {
                p->next = NULL; p->sock = s; p->len = len; p->flags = flags; p->tolen = tolen;
                memcpy(&p->to, to, tolen);
                memcpy(p->data, buf, len);
                AcquireSRWLockExclusive(&QueueLock);
                if (Tail) Tail->next = p; else Head = p;
                Tail = p;
                ReleaseSRWLockExclusive(&QueueLock);
                SetEvent(QueueEvent);
                return len;
            }
        }
        InterlockedDecrement(&QueueCount);
    }
    return RealSendTo ? RealSendTo(s, buf, len, flags, to, tolen) : SOCKET_ERROR;
}

static BOOL InstallHook(void) {
    HMODULE m = GetModuleHandleW(NULL);
    BYTE *base = (BYTE *)m;
    IMAGE_NT_HEADERS64 *nt = NtHeaders(m);
    IMAGE_DATA_DIRECTORY dir;
    IMAGE_IMPORT_DESCRIPTOR *d;
    FARPROC liveSendTo;

    if (!nt) return FALSE;
    dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return FALSE;
    d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress);
    liveSendTo = GetProcAddress(GetModuleHandleW(L"WS2_32.dll"), "sendto");
    if (!liveSendTo) return FALSE;

    for (; d->Name; d++) {
        IMAGE_THUNK_DATA64 *iat;
        if (_stricmp((const char *)(base + d->Name), "WS2_32.dll") != 0) continue;
        iat = (IMAGE_THUNK_DATA64 *)(base + d->FirstThunk);
        for (; iat->u1.Function; iat++) {
            DWORD old;
            if ((FARPROC)(ULONG_PTR)iat->u1.Function != liveSendTo) continue;
            if (!VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), PAGE_READWRITE, &old))
                return FALSE;
            RealSendTo = (sendto_fn)(ULONG_PTR)iat->u1.Function;
            iat->u1.Function = (ULONGLONG)(ULONG_PTR)HookSendTo;
            VirtualProtect(&iat->u1.Function, sizeof(ULONGLONG), old, &old);
            FlushInstructionCache(GetCurrentProcess(), &iat->u1.Function, sizeof(ULONGLONG));
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL StartHook(int batch, int delay) {
    g_HookBatch = batch  > 0 ? batch : 25;
    g_HookDelay = delay  > 0 ? delay : 10;
    QueueEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!QueueEvent) return FALSE;
    {
        HANDLE t = CreateThread(NULL, 0, Worker, NULL, 0, NULL);
        if (t) CloseHandle(t);
        if (!t) return FALSE;
    }
    if (!InstallHook()) { LogRaw("ERROR: sendto IAT hook was not installed"); return FALSE; }
    LogRaw("IAT hook installed for WS2_32!sendto");
    return TRUE;
}

// ---------------------------------------------------------------------------
// setup (runs on its own thread, outside the loader lock)
// ---------------------------------------------------------------------------
static void ApplyConfig(int reload) {
    if (!g_FlagSize || !g_FlagDelay) {
        g_FlagSize  = FindFlagValue("lobby_ping_batch_size");
        g_FlagDelay = FindFlagValue("lobby_ping_batch_delay_ms");
        g_FlagPad   = FindFlagValue("lobby_ping_batch_artificial_paket_payload");
        g_FlagGroup = FindFlagValue("lobby_ping_group_target_ips");
        if (g_FlagSize)  Logf("found lobby_ping_batch_size @ 0x%x (now %d)", (unsigned)(ULONG_PTR)g_FlagSize, *(int *)g_FlagSize);
        if (g_FlagDelay) Logf("found lobby_ping_batch_delay_ms @ 0x%x (now %d)", (unsigned)(ULONG_PTR)g_FlagDelay, *(int *)g_FlagDelay);
        if (g_FlagPad)   Logf("found lobby_ping_batch_artificial_paket_payload @ 0x%x (now %d)", (unsigned)(ULONG_PTR)g_FlagPad, *(int *)g_FlagPad);
        if (g_FlagGroup) Logf("found lobby_ping_group_target_ips @ 0x%x (now %d)", (unsigned)(ULONG_PTR)g_FlagGroup, (int)*(unsigned char *)g_FlagGroup);
    }

    if (g_AppliedMode == 0) {
        if (g_Cfg.mode == 1 && (!g_FlagSize || !g_FlagDelay)) {
            LogRaw("ERROR: native pacing flags not found (mode=native); nothing applied");
            g_AppliedMode = 3;
            return;
        }
        if (g_Cfg.mode == 2 || !g_FlagSize || !g_FlagDelay) {
            if (g_FlagSize) *(int *)g_FlagSize = 0;   // disable the game's own batching
            if (g_FlagPad)  *(int *)g_FlagPad = g_Cfg.hasArtificial ? g_Cfg.artificialPayload : 0;
            if (g_FlagGroup && g_Cfg.hasGroup)
                *(unsigned char *)g_FlagGroup = (unsigned char)(g_Cfg.groupTargetIps ? 1 : 0);
            if (StartHook(g_Cfg.batchSize, g_Cfg.batchDelayMs)) {
                g_AppliedMode = 2;
                Logf("hook pacing active: %d pings / %d ms (~%d pings/s)",
                     g_Cfg.batchSize, g_Cfg.batchDelayMs,
                     (int)((long long)g_Cfg.batchSize * 1000 / g_Cfg.batchDelayMs));
            } else {
                g_AppliedMode = 3;
                LogRaw("ERROR: hook pacing could not be started");
            }
            return;
        }
        g_AppliedMode = 1;
    }

    if (g_AppliedMode == 2) {
        g_HookBatch = g_Cfg.batchSize;
        g_HookDelay = g_Cfg.batchDelayMs;
        if (g_FlagSize) *(int *)g_FlagSize = 0;
        if (g_FlagPad)  *(int *)g_FlagPad = g_Cfg.hasArtificial ? g_Cfg.artificialPayload : 0;
        if (g_FlagGroup && g_Cfg.hasGroup)
            *(unsigned char *)g_FlagGroup = (unsigned char)(g_Cfg.groupTargetIps ? 1 : 0);
    } else if (g_AppliedMode == 1) {
        if (g_FlagPad && g_Cfg.hasArtificial) *(int *)g_FlagPad = g_Cfg.artificialPayload;
        if (g_FlagGroup && g_Cfg.hasGroup)    *(unsigned char *)g_FlagGroup = (unsigned char)(g_Cfg.groupTargetIps ? 1 : 0);
        *(int *)g_FlagSize  = g_Cfg.batchSize;
        *(int *)g_FlagDelay = g_Cfg.batchDelayMs;
    } else {
        return;
    }

    Logf("%s: %d pings / %d ms (~%d pings/s)",
         reload ? "config reloaded" : (g_AppliedMode == 1 ? "native pacing set" : "hook pacing active"),
         g_Cfg.batchSize, g_Cfg.batchDelayMs,
         (int)((long long)g_Cfg.batchSize * 1000 / g_Cfg.batchDelayMs));
    if (!reload) LogRaw("edit udp_pacer.ini and save to change the rate; no restart needed");
}

static DWORD WINAPI WatchThread(void *unused) {
    (void)unused;
    for (;;) {
        FILETIME ft;
        Sleep(1000);
        if (!g_IniPath[0]) continue;
        if (!GetWriteTime(g_IniPath, &ft)) continue;
        if (g_HasWriteTime && CompareFileTime(&ft, &g_IniWriteTime) == 0) continue;
        g_IniWriteTime = ft;
        g_HasWriteTime = 1;
        if (!LoadIni()) continue;
        ParseConfig();
        ApplyConfig(1);
    }
}

static DWORD WINAPI SetupThread(void *unused) {
    (void)unused;
    LogRaw("=== udp_pacer v2 starting ===");

    EnsureIni();
    if (g_IniPath[0]) {
        Logf("using config: %s", g_IniPath);
        g_HasWriteTime = GetWriteTime(g_IniPath, &g_IniWriteTime);
    } else {
        LogRaw("could not create a config file; using built-in default 1000 pings/s");
    }
    LoadIni();
    ParseConfig();
    ApplyConfig(0);

    {
        HANDLE t = CreateThread(NULL, 0, WatchThread, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return 0;
}

// ---------------------------------------------------------------------------
BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE t;
        g_Self = h;
        DisableThreadLibraryCalls(h);
        // Do the real work off the loader lock.
        t = CreateThread(NULL, 0, SetupThread, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
