#ifndef SPLIT_OPTIONS_H
#define SPLIT_OPTIONS_H
#include <windows.h>

enum { SPLIT_NAME_BYTES = 16, PORT_KEYBOARD = -1, PORT_RAW_KEYBOARD = -2, PORT_UNAVAILABLE = -3 };
const char *split_nickname(int seat);
int split_vibration_enabled(int seat);
void split_assign_devices(int ports[2]);
BYTE split_key(int seat, int port, unsigned vk);
void split_device_tick(void);
void split_log_menu_ports(void);
int install_split_race_names(int direct, int apply);
int install_split_options(int apply);
#endif
