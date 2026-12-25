#include "game_layout.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "split_options.h"
#include "diagnostics.h"

/* Addresses refer only to the Underground 1.4 PC image used by this project. */
#define GAME_INT(va) (*(volatile int *)(uintptr_t)(va))
GameSites game_sites;
int install_world_views(int apply);
int install_local_input(int apply);
int install_local_menu(int apply);
int camera_sites_match(void);

/* PC track bundles contain the 2500-series scenery assets. The two-player
   streamer adds 50 to those IDs, requesting absent console variants. */
static int use_pc_scenery(int apply) {
    BYTE *branch = game_sites.scenery + 7;
    if (memcmp(branch-7, UG_LAYOUT("\x83\x3d\x20\xa3\x78\x00\x02\x75\x3b", "\x83\x3d\x10\xa3\x78\x00\x02\x75\x3b"), 9)) return 0;
    if (!apply) return 1;
    DWORD original;
    if (!VirtualProtect(branch, 1, PAGE_EXECUTE_READWRITE, &original)) return 0;
    *branch = 0xeb;
    FlushInstructionCache(GetCurrentProcess(), branch, 1);
    VirtualProtect(branch, 1, original, &original);
    return 1;
}

/* The race loader stores the two-player flag as its minimum vehicle asset
   LOD. Request the same geometry set used by a solo race for both seats. */
static int use_full_car_assets(int apply) {
    BYTE *set_minimum = (BYTE *)0x448fa7;
    if (memcmp(set_minimum - 3, "\x83\xfa\x02\x0f\x94\xc0\x33\xed", 8)) return 0;
    if (!apply) return 1;
    DWORD original;
    if (!VirtualProtect(set_minimum, 3, PAGE_EXECUTE_READWRITE, &original)) return 0;
    memcpy(set_minimum, "\x31\xc0\x90", 3);
    FlushInstructionCache(GetCurrentProcess(), set_minimum, 3);
    VirtualProtect(set_minimum, 3, original, &original);
    return 1;
}

static DWORD WINAPI record_race(void *unused) {
    (void)unused;
    FILE *log = fopen("SplitScreen-test.log", "w");
    if (!log) return 0;
    int previous_players = -1, previous_track = -1, previous_entries = -1;
    unsigned previous_state = ~0u;
    for (;;) {
        int players = GAME_INT(UG_DATA(0x78a320, 16));
        int track = GAME_INT(UG_DATA(0x78a2f0, 16));
        unsigned state = (unsigned)GAME_INT(UG_DATA(0x77a920, 16));
        int entries = GAME_INT(UG_DATA(0x78a41c, 16));
        if (players != previous_players || track != previous_track || state != previous_state ||
            entries != previous_entries) {
            fprintf(log, "time=%lu flow=%u local_slots=%d track=%d entries=%d ids=%d,%d\n",
                    GetTickCount(), state, players, track, entries,
                    GAME_INT(UG_DATA(0x78a410, 16)), GAME_INT(UG_DATA(0x78a414, 16)));
            fflush(log);
            previous_players = players;
            previous_track = track;
            previous_state = state;
            previous_entries = entries;
        }
        Sleep(50);
    }
}

#ifdef NFSU_EU_LAYOUT
__declspec(dllexport)
#endif
void start_matched_racing(const GameSites *sites) {
    static LONG started;
    char enabled[2];
    int direct = GetEnvironmentVariableA("NFSU_SPLIT_TEST", enabled, sizeof enabled) == 1 &&
                 enabled[0] == '1';
    if (InterlockedExchange(&started, 1)) return;
    HMODULE game = GetModuleHandleW(NULL);
    if ((uintptr_t)game != 0x400000) { split_log("Unexpected game image base"); return; }
    if (memcmp((void *)0x4b6390, "\x55\x8b\xec\x83\xe4\xf0\x81\xec\x74\x0e\x00\x00", 12)) {
        split_log("Game entry signature mismatch"); return;
    }
    /* The built-in SkipFE startup constructs a car entry for every local slot. */
    char solo[2];
    int players = GetEnvironmentVariableA("NFSU_SOLO_CONTROL", solo, sizeof solo) == 1 &&
                  solo[0] == '1' ? 1 : 2;
    game_sites = *sites;
    /* Check every required instruction before making the first edit. */
    if (!camera_sites_match()) { split_log("Camera signature mismatch"); return; }
    for (int apply = 0; apply <= 1; ++apply) {
        const char *phase = apply ? "install" : "validate";
#define CHECK(feature) if (!(feature)) { split_log("%s failed: %s", phase, #feature); return; }
        CHECK(install_world_views(apply))
        CHECK(install_local_input(apply))
        if (players == 2) {
            CHECK(use_pc_scenery(apply))
            CHECK(use_full_car_assets(apply))
            CHECK(install_split_race_names(direct, apply))
        }
        if (!direct) { CHECK(install_local_menu(apply)) }
#undef CHECK
        split_log("Runtime %s completed (players=%d, direct=%d)", phase, players, direct);
    }
    if (!direct) return;
    GAME_INT(0x70095c) = 1001;
    GAME_INT(0x6f1d48) = players;
    GAME_INT(0x734660) = 0;  /* AI starters; local starting positions follow them */
    GAME_INT(0x73465c) = 1;
    HANDLE logger = CreateThread(NULL, 0, record_race, NULL, 0, NULL);
    if (logger) CloseHandle(logger);
}
