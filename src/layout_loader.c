#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* Ignore the filename, outer header timestamp, checksum and trailing data.
   All three loaded sections must have the verified contents and layout. */
static int executable_layout(void) {
    HMODULE game=GetModuleHandleW(NULL);
    if ((uintptr_t)game!=0x400000) return 0;
    IMAGE_DOS_HEADER *dos=(IMAGE_DOS_HEADER *)game;
    IMAGE_NT_HEADERS32 *nt=(IMAGE_NT_HEADERS32 *)((BYTE *)game+dos->e_lfanew);
    if (nt->FileHeader.NumberOfSections!=3 || nt->OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        return 0;
    const DWORD rva[]={0x1000,0x297000,0x2d4000}, length[]={0x296000,0x3d000,0x34000};
    IMAGE_SECTION_HEADER *section=IMAGE_FIRST_SECTION(nt);
    for (int i=0;i<3;i++)
        if (section[i].VirtualAddress!=rva[i] || section[i].PointerToRawData!=rva[i] ||
            section[i].SizeOfRawData!=length[i]) return 0;
    WCHAR path[32768];
    DWORD size=GetModuleFileNameW(game,path,32768);
    if (!size || size>=32768) return 0;
    HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
    if (file==INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER bytes;
    DWORD end=rva[2]+length[2];
    HANDLE mapping=NULL;
    if (GetFileSizeEx(file,&bytes) && bytes.QuadPart>=end)
        mapping=CreateFileMappingW(file,NULL,PAGE_READONLY,0,end,NULL);
    CloseHandle(file);
    if (!mapping) return 0;
    BYTE *data=MapViewOfFile(mapping,FILE_MAP_READ,0,0,end);
    BYTE digest[32];
    BCRYPT_ALG_HANDLE alg=NULL;
    BCRYPT_HASH_HANDLE hash=NULL;
    int ok=data && BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,0)==0 &&
           BCryptCreateHash(alg,&hash,NULL,0,NULL,0,0)==0 &&
           BCryptHashData(hash,data+rva[0],end-rva[0],0)==0 &&
           BCryptFinishHash(hash,digest,sizeof digest,0)==0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg,0);
    if (data) UnmapViewOfFile(data);
    CloseHandle(mapping);
    if (!ok) return 0;
    char hex[65];
    for (int i=0;i<32;++i) snprintf(hex+2*i,3,"%02x",(unsigned)digest[i]);
    /* Both tested US executables use the same menu, renderer and player data layout. */
    if ((!strcmp(hex,"3fdc4007e6d5a4c99022dbdc5ad94f7cc377698dcd74d1d3d947d7dfcdc33707") ||
         !strcmp(hex,"6128ce222238e8dd6203d427e339c697753cb26ca674cb3ddf6d13da8ab3cfff")) &&
        section[2].Misc.VirtualSize==0xc0368 && nt->OptionalHeader.SizeOfImage==0x394368) return 1;
    if (!strcmp(hex,"078e00e00128dc85bf67a666d76c92d8da80af1d7bcb33f95edb7f94fb122b9d") &&
        section[2].Misc.VirtualSize==0xc0348 && nt->OptionalHeader.SizeOfImage==0x394348) return 2;
    return 0;
}

void start_local_racing(void);
__declspec(dllexport) void InitializeASI(void) {
    static LONG started;
    if (InterlockedExchange(&started,1)) return;
    int layout=executable_layout();
    if (layout==1) {
        start_local_racing();
    } else if (layout==2) {
        HMODULE self=NULL;
        WCHAR path[32768];
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)&InitializeASI,&self)) return;
        DWORD len=GetModuleFileNameW(self,path,32768);
        if (!len || len>=32768) return;
        WCHAR *name=wcsrchr(path,L'\\');
        const WCHAR eu[]=L"NFSU.LocalCircuit.EU.dll";
        if (!name || name+1-path+sizeof(eu)/sizeof(*eu)>32768) return;
        memcpy(name+1,eu,sizeof eu);
        HMODULE module=LoadLibraryExW(path,NULL,LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module) {
            void (*start)(void)=(void(*)(void))GetProcAddress(module,"start_local_racing");
            if (start) start();
        }
    }
}
