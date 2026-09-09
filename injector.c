// Minimal x64 LoadLibrary injector for udp_pacer.dll.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
int wmain(int argc,wchar_t **argv) {
    if(argc!=3) { fwprintf(stderr,L"Usage: %s <pid> <absolute-dll-path>\n",argv[0]); return 2; }
    DWORD pid=wcstoul(argv[1],NULL,10), n; wchar_t full[MAX_PATH];
    if(!GetFullPathNameW(argv[2],MAX_PATH,full,NULL)) { fputs("Invalid DLL path\n",stderr);return 3; }
    HANDLE p=OpenProcess(PROCESS_CREATE_THREAD|PROCESS_QUERY_INFORMATION|PROCESS_VM_OPERATION|PROCESS_VM_WRITE|PROCESS_VM_READ,FALSE,pid);
    if(!p) { fprintf(stderr,"OpenProcess: %lu\n",GetLastError());return 4; }
    SIZE_T bytes=(wcslen(full)+1)*sizeof(wchar_t);
    void *remote=VirtualAllocEx(p,NULL,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!remote || !WriteProcessMemory(p,remote,full,bytes,NULL)) { fprintf(stderr,"remote memory: %lu\n",GetLastError());CloseHandle(p);return 5; }
    HANDLE t=CreateRemoteThread(p,NULL,0,(LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW"),remote,0,NULL);
    if(!t) { fprintf(stderr,"CreateRemoteThread: %lu\n",GetLastError());VirtualFreeEx(p,remote,0,MEM_RELEASE);CloseHandle(p);return 6; }
    WaitForSingleObject(t,10000); DWORD result=0;GetExitCodeThread(t,&result);
    wprintf(L"LoadLibrary remote result: 0x%08lx\n",result);
    CloseHandle(t);VirtualFreeEx(p,remote,0,MEM_RELEASE);CloseHandle(p);
    return result?0:7;
}
