#ifndef GAMEPADS_H
#define GAMEPADS_H
#include <windows.h>
#include <xinput.h>
#include <stdint.h>

enum { XINPUT_PORTS = 4, EXTRA_PADS = 16, PAD_PORTS = XINPUT_PORTS + EXTRA_PADS };
uint64_t path_hash(const wchar_t *path);
int gamepads_scan(const RAWINPUTDEVICELIST *list, UINT count);
int gamepads_update(int devices_changed);
unsigned gamepads_revision(void);
int pad_family(int port);
const char *pad_id(int port);
const char *pad_name(int port);
int pad_present(int port);
int split_pad_state(int port, XINPUT_STATE *state);
int split_pad_rumble(int port, WORD low, WORD high, DWORD duration);
#endif
