// AC Evo UDP server-browser pacing shim.  Build: x64 DLL only.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <winnt.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")
typedef int (WSAAPI *sendto_fn)(SOCKET,const char*,int,int,const struct sockaddr*,int);
static sendto_fn RealSendTo;
static SRWLOCK QueueLock = SRWLOCK_INIT;
static HANDLE QueueEvent;
static INIT_ONCE InitOnce = INIT_ONCE_STATIC_INIT;
static volatile LONG QueueCount;

typedef struct Packet {
    struct Packet *next;
    SOCKET sock; int len, flags, tolen;
    struct sockaddr_storage to;
    char data[10];
} Packet;
static Packet *Head, *Tail;

static void Log(const char *s) {
    char path[MAX_PATH], line[256]; DWORD n;
    GetTempPathA(MAX_PATH,path); lstrcatA(path,"acevo-udp-pacer.log");
    HANDLE h=CreateFileA(path,FILE_APPEND_DATA,FILE_SHARE_READ,NULL,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h!=INVALID_HANDLE_VALUE) { wsprintfA(line,"%lu %s\r\n",GetTickCount(),s); WriteFile(h,line,(DWORD)lstrlenA(line),&n,NULL); CloseHandle(h); }
}
static Packet *Pop(void) {
    Packet *p;
    AcquireSRWLockExclusive(&QueueLock);
    p=Head; if(p) { Head=p->next; if(!Head) Tail=NULL; InterlockedDecrement(&QueueCount); }
    ReleaseSRWLockExclusive(&QueueLock);
    return p;
}
static DWORD WINAPI Worker(void *unused) {
    (void)unused; Log("worker started; pacing 25 query datagrams / 10 ms");
    for(;;) {
        WaitForSingleObject(QueueEvent,INFINITE);
        for(;;) {
            int sent=0; Packet *p;
            while(sent<25 && (p=Pop())!=NULL) {
                RealSendTo(p->sock,p->data,p->len,p->flags,(const struct sockaddr*)&p->to,p->tolen);
                HeapFree(GetProcessHeap(),0,p); sent++;
            }
            if(!sent) break;
            if(sent==25) Sleep(10); else break;
        }
    }
}
static BOOL CALLBACK Init(PINIT_ONCE once,PVOID param,PVOID *ctx) {
    (void)once;(void)param;(void)ctx;
    QueueEvent=CreateEventW(NULL,FALSE,FALSE,NULL); // auto-reset
    if(!QueueEvent) return FALSE;
    HANDLE t=CreateThread(NULL,0,Worker,NULL,0,NULL); if(t) CloseHandle(t);
    return t!=NULL;
}
static int WSAAPI HookSendTo(SOCKET s,const char *buf,int len,int flags,const struct sockaddr *to,int tolen) {
    // Deliberately exact: this is AC Evo's 10-byte server-browser ping only.
    if(RealSendTo && len==10 && buf && (unsigned char)buf[0]==0x05 && (unsigned char)buf[1]==0x00 && to && tolen>0 && tolen<=sizeof(struct sockaddr_storage)) {
        InitOnceExecuteOnce(&InitOnce,Init,NULL,NULL);
        if(QueueEvent && InterlockedIncrement(&QueueCount)<=4096) {
            Packet *p=(Packet*)HeapAlloc(GetProcessHeap(),0,sizeof(Packet));
            if(p) {
                p->next=NULL;p->sock=s;p->len=len;p->flags=flags;p->tolen=tolen;
                memcpy(&p->to,to,tolen);memcpy(p->data,buf,10);
                AcquireSRWLockExclusive(&QueueLock);
                if(Tail) Tail->next=p; else Head=p; Tail=p;
                ReleaseSRWLockExclusive(&QueueLock);
                SetEvent(QueueEvent);
                return len; // preserve successful UDP sendto semantics for caller
            }
        }
        InterlockedDecrement(&QueueCount);
    }
    return RealSendTo ? RealSendTo(s,buf,len,flags,to,tolen) : SOCKET_ERROR;
}
static BOOL PatchIAT(void) {
    HMODULE m=GetModuleHandleW(NULL); BYTE *base=(BYTE*)m;
    IMAGE_DOS_HEADER *dos=(IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS64 *nt=(IMAGE_NT_HEADERS64*)(base+dos->e_lfanew);
    IMAGE_DATA_DIRECTORY dir=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *d=(IMAGE_IMPORT_DESCRIPTOR*)(base+dir.VirtualAddress);
    for(;d->Name;d++) {
        const char *dll=(const char*)(base+d->Name);
        if(_stricmp(dll,"WS2_32.dll")) continue;
        // Locate the *loaded* sendto IAT value rather than relying on the
        // on-disk name thunk; this also works if the loader bound the import.
        FARPROC liveSendTo=GetProcAddress(GetModuleHandleW(L"WS2_32.dll"),"sendto");
        IMAGE_THUNK_DATA64 *iat=(IMAGE_THUNK_DATA64*)(base+d->FirstThunk);
        for(;iat->u1.Function;iat++) {
            if((FARPROC)(ULONG_PTR)iat->u1.Function != liveSendTo) continue;
            DWORD old;
            if(!VirtualProtect(&iat->u1.Function,sizeof(ULONGLONG),PAGE_READWRITE,&old)) return FALSE;
            RealSendTo=(sendto_fn)(ULONG_PTR)iat->u1.Function;
            iat->u1.Function=(ULONGLONG)(ULONG_PTR)HookSendTo;
            VirtualProtect(&iat->u1.Function,sizeof(ULONGLONG),old,&old);
            FlushInstructionCache(GetCurrentProcess(),&iat->u1.Function,sizeof(ULONGLONG));
            Log("IAT hook installed for WS2_32!sendto"); return TRUE;
        }
    }
    return FALSE;
}
BOOL WINAPI DllMain(HINSTANCE h,DWORD reason,LPVOID reserved) {
    (void)h;(void)reserved;
    if(reason==DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); if(!PatchIAT()) Log("ERROR: sendto IAT hook was not installed"); }
    return TRUE;
}
