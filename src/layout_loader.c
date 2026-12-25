#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include "game_layout.h"
#include "diagnostics.h"

enum Layout { UNSUPPORTED, US, EU };

/* Match the instructions around an absolute 32-bit operand. All five
   operands must agree on one data layout before either backend runs. */
static BYTE *find_reference(BYTE *code, size_t size, const char *prefix, size_t before,
                            const char *suffix, size_t after, DWORD us_address, DWORD delta,
                            enum Layout *layout) {
    const size_t length = before + sizeof(DWORD) + after;
    if (size < length) return NULL;
    BYTE *last = code + size - length;
    BYTE *match = NULL;
    for (BYTE *p = code; p <= last; ++p) {
        p = memchr(p, (unsigned char)prefix[0], (size_t)(last - p) + 1);
        if (!p) break;
        if (memcmp(p, prefix, before) || memcmp(p + before + sizeof(DWORD), suffix, after))
            continue;
        if (match) return NULL;
        match = p;
    }
    if (!match) return NULL;
    DWORD address;
    memcpy(&address, match + before, sizeof address);
    enum Layout candidate;
    if (address == us_address) candidate = US;
    else if (address == us_address - delta) candidate = EU;
    else return NULL;
    if (*layout != UNSUPPORTED && *layout != candidate) return NULL;
    *layout = candidate;
    return match;
}

static enum Layout scan_code(BYTE *code, size_t size, GameSites *sites) {
    enum Layout layout = UNSUPPORTED;
#define REFERENCE(prefix, suffix, address, delta) \
    find_reference(code, size, prefix, sizeof(prefix)-1, suffix, sizeof(suffix)-1, address, delta, &layout)
    sites->scenery = REFERENCE("\x83\x3d", "\x02\x75\x3b\x33\xf6\x85\xff\x7e\x35\x8d\xa4\x24", 0x78a320, 16);
    sites->driver = REFERENCE("\xa1", "\xba\x02\x00\x00\x00\x3b\xc2\x89\x7b\x14\x75\x1c\xa1", 0x7361c4, 8);
    sites->input = REFERENCE("\xa1", "\x33\xff\x3b\xc3\x7e\x50\xbe", 0x73b578, 16);
    sites->reflection = REFERENCE("\x8b\x46\x04\x8b\x3d", "\x33\xc9\x83\xf8\x04\x0f\x95\xc1\x83\xf8\x04\x8b\x1c\x8d", 0x78a410, 16);
    sites->detail = REFERENCE("\x83\x3d", "\x03\x89\x44\x24\x24\x75\x0f\xdb\x44\x24\x24\xd8\x0d", 0x7364a0, 8);
#undef REFERENCE
    if (!sites->scenery || !sites->driver || !sites->input || !sites->reflection || !sites->detail)
        return UNSUPPORTED;
    return layout;
}

/* Remaining native calls and continuations use the PC 1.4 address map.
   Require readable mapped ranges even if the file has extra PE sections. */
static int readable_image(BYTE *base, DWORD start, DWORD end) {
    BYTE *p = base + start;
    while (p < base + end) {
        MEMORY_BASIC_INFORMATION region;
        if (!VirtualQuery(p, &region, sizeof region) || region.AllocationBase != base ||
            region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return 0;
        p = (BYTE *)region.BaseAddress + region.RegionSize;
    }
    return 1;
}

static enum Layout executable_layout(GameSites *sites) {
    BYTE *game = (BYTE *)GetModuleHandleW(NULL);
    if ((uintptr_t)game != 0x400000) return UNSUPPORTED;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)game;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(game + dos->e_lfanew);
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        nt->OptionalHeader.SizeOfImage < 0x394348 ||
        !readable_image(game, 0x1000, 0x394348)) return UNSUPPORTED;
    IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (section[i].VirtualAddress != 0x1000 ||
            !(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        DWORD size = section[i].Misc.VirtualSize;
        if (size < 0x295000 || size > 0x296000) return UNSUPPORTED;
        return scan_code(game + 0x1000, size, sites);
    }
    return UNSUPPORTED;
}

void start_matched_racing(const GameSites *sites);
__declspec(dllexport) void InitializeASI(void) {
    static LONG started;
    if (InterlockedExchange(&started,1)) return;
    split_log("=== Split Screen session started (build %s %s) ===",__DATE__,__TIME__);
    split_log_executable();
    GameSites sites;
    enum Layout layout = executable_layout(&sites);
    split_log("Executable layout: %s", layout == US ? "US 1.4" : layout == EU ? "EU 1.4" : "unsupported");
    if (layout == US) {
        start_matched_racing(&sites);
    } else if (layout == EU) {
        HMODULE self=NULL;
        WCHAR path[32768];
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)&InitializeASI,&self)) { split_log("Cannot locate EU backend"); return; }
        DWORD len=GetModuleFileNameW(self,path,32768);
        if (!len || len>=32768) { split_log("Cannot resolve EU backend directory"); return; }
        WCHAR *name=wcsrchr(path,L'\\');
        const WCHAR eu[]=L"NFSU.LocalCircuit.EU.dll";
        if (!name || name+1-path+sizeof(eu)/sizeof(*eu)>32768) { split_log("Invalid EU backend path"); return; }
        memcpy(name+1,eu,sizeof eu);
        HMODULE module=LoadLibraryExW(path,NULL,LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module) {
            void (*start)(const GameSites *) = (void (*)(const GameSites *))
                GetProcAddress(module, "start_matched_racing");
            if (start) start(&sites);
            else { split_log("EU backend entry point missing"); FreeLibrary(module); }
        } else split_log("EU backend load failed (Windows error %lu)", GetLastError());
    }
}
