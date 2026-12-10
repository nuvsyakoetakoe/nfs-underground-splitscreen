#include "game_layout.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "local_camera.h"
#include "gamepads.h"
#include "split_options.h"

/* Event layout used by Underground 1.4 between scanning and dispatch. */
typedef struct {
    BYTE event, value, port, binding;
    void *callback, *context;
} JoyEvent;
typedef struct { int count; JoyEvent events[256]; } JoyQueue;
_Static_assert(sizeof(JoyEvent) == 12, "32-bit joy queue");

enum { CAMERA = 0x75, LOOK_BACK = 0x76, STEER = 0x87, GAS = 0x89, BRAKE = 0x8c, HANDBRAKE = 0x91,
       SHIFT_UP = 0x93, SHIFT_DOWN = 0x94, RESET = 0x99, HORN = 0x9a, NOS = 0x9b,
       LANE_LEFT = 0xa6, LANE_RIGHT = 0xa7, LANE_RIGHT_ANALOG = 0xa9, PAUSE = 0xab };
static const BYTE actions[] = {STEER, GAS, BRAKE, HANDBRAKE, SHIFT_UP, SHIFT_DOWN, RESET, NOS,
                               CAMERA, LOOK_BACK, HORN, LANE_LEFT, LANE_RIGHT};
enum { ACTION_COUNT = sizeof(actions) };
typedef struct { BYTE value[ACTION_COUNT]; } Controls;
static BYTE previous[2][ACTION_COUNT];
static void *last_context[2][ACTION_COUNT];
static int ports[2] = {-1, -1};
static int assigned;
static int start_released[2];
typedef void (*QueueEvent)(unsigned, JoyQueue *);

static int split_racing(void) {
    const int *race = *(int **)UG_DATA(0x7361f0, 8);
    return *(int *)UG_DATA(0x77a920, 16) == 6 && *(int *)UG_DATA(0x78a320, 16) == 2 && race && *race == 4;
}

/* The game merges active-low DirectInput button maps before it scans PAUSE.
   Remove action 12 from the pad map while its origin is still known. The
   keyboard has a separate map, including the user's configured pause key. */
__attribute__((used)) static void filter_pad_pause(DWORD *buttons) {
    if (split_racing()) *buttons |= 1u << 12;
}

__attribute__((naked)) static void finish_pad_buttons(void) {
    __asm__ volatile("pushal; leal 8(%esi),%eax; pushl %eax; call _filter_pad_pause;"
                     "addl $4,%esp; popal; movb 0x264(%esi),%al; ret");
}

static Controls keyboard(int seat, int port) {
    int left = split_key(seat, port, 'A') || split_key(seat, port, VK_LEFT), right = split_key(seat, port, 'D') || split_key(seat, port, VK_RIGHT);
    Controls c = {{(BYTE)(128 + (right - left) * 127),
        split_key(seat, port, 'W') | split_key(seat, port, VK_UP), split_key(seat, port, 'S') | split_key(seat, port, VK_DOWN), split_key(seat, port, VK_SPACE),
        split_key(seat, port, VK_LSHIFT), split_key(seat, port, VK_LCONTROL), split_key(seat, port, 'R') | split_key(seat, port, VK_HOME), split_key(seat, port, VK_LMENU) | split_key(seat, port, 'N'),
        split_key(seat, port, 'C') | split_key(seat, port, VK_RETURN), split_key(seat, port, 'B') | split_key(seat, port, VK_RCONTROL),
        split_key(seat, port, 'H'), left && !right ? 255 : 0, right && !left ? 255 : 0}};
    return c;
}

static Controls gamepad(const XINPUT_GAMEPAD *p) {
    int x = p->sThumbLX;
    int magnitude = abs(x) - XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE;
    int delta = magnitude > 0 ? magnitude * 127 / (32767 - XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) : 0;
    WORD b = p->wButtons;
    int left = delta > 0 && x < 0, right = delta > 0 && x > 0;
    left |= !!(b & XINPUT_GAMEPAD_DPAD_LEFT);
    right |= !!(b & XINPUT_GAMEPAD_DPAD_RIGHT);
    Controls c = {{(BYTE)(128 + (x < 0 ? -delta : delta)),
        p->bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? p->bRightTrigger : 0,
        p->bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? p->bLeftTrigger : 0,
        b & XINPUT_GAMEPAD_A ? 255 : 0, b & XINPUT_GAMEPAD_RIGHT_SHOULDER ? 255 : 0,
        b & XINPUT_GAMEPAD_LEFT_SHOULDER ? 255 : 0, b & XINPUT_GAMEPAD_X ? 255 : 0,
        b & XINPUT_GAMEPAD_B ? 255 : 0, b & XINPUT_GAMEPAD_Y ? 255 : 0,
        b & XINPUT_GAMEPAD_RIGHT_THUMB ? 255 : 0, b & XINPUT_GAMEPAD_LEFT_THUMB ? 255 : 0, left && !right ? 255 : 0, right && !left ? 255 : 0}};
    return c;
}

static int owns_event(BYTE e) {
    return e == CAMERA || e == LOOK_BACK || (e >= STEER && e <= 0x96) || e == RESET || e == HORN || e == NOS || e == NOS + 1 ||
           (e >= LANE_LEFT && e <= LANE_RIGHT_ANALOG);
}

static void assign_devices(void) {
    split_assign_devices(ports);
    assigned = 1;
}

/* At this point the engine has scanned both ports and hasn't run callbacks.
   Resolve driving and camera commands through each driver's
   live registrations, even when DirectInput hasn't detected a second stick. */
static int route_input(void) {
    JoyQueue *q = (JoyQueue *)UG_DATA(0x73b578, 16);
    if (!split_racing()) {
        memset(start_released, 0, sizeof start_released);
        camera_end_input();
        if (assigned && *(int *)UG_DATA(0x77a920, 16) != 6) {
            assigned = 0;
            ports[0] = ports[1] = -1;
        }
        memset(last_context, 0, sizeof last_context);
        return q->count;
    }
    if (!assigned) assign_devices();
    int kept = 0;
    for (int i = 0; i < q->count; ++i)
        if (!owns_event(q->events[i].event)) q->events[kept++] = q->events[i];
    q->count = kept;
    int pause_seat = -1;
    HWND focused = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(focused, &pid);
    camera_begin_input(pid == GetCurrentProcessId(), ports[0] < 0 ? 0 : ports[1] < 0 ? 1 : -1);
    for (int p = 0; p < 2; ++p) {
        Controls c = {{128}};
        XINPUT_STATE s = {0};
        int pad_connected = 0;
        if (pid == GetCurrentProcessId()) {
            if (ports[p] == PORT_KEYBOARD || ports[p] == PORT_RAW_KEYBOARD) c = keyboard(p, ports[p]);
            else if (ports[p] >= 0 && split_pad_state(ports[p], &s)) {
                pad_connected = 1;
                c = gamepad(&s.Gamepad);
            }
        }
        int start = (s.Gamepad.wButtons & XINPUT_GAMEPAD_START) != 0;
        if (pad_connected && start && start_released[p] && pause_seat < 0) pause_seat = p;
        start_released[p] = pad_connected && !start;
        camera_stick(p, s.Gamepad.sThumbRX, s.Gamepad.sThumbRY);
        for (unsigned i = 0; i < ACTION_COUNT; ++i) {
            unsigned a = i;
            /* Both Drag directions share one native latch. Release the old
               direction before pressing the new one on a direct reversal. */
            if (i >= ACTION_COUNT - 2 && c.value[ACTION_COUNT - 2])
                a = i == ACTION_COUNT - 2 ? ACTION_COUNT - 1 : ACTION_COUNT - 2;
            int before = q->count;
            ((QueueEvent)0x573c30)((p << 16) | (c.value[a] << 8) | actions[a], q);
            if (before == q->count) { last_context[p][a] = NULL; continue; }
            JoyEvent *event = &q->events[before];
            /* The stock POV callback cycles even on a zero-valued event. */
            if ((actions[a] == CAMERA && !c.value[a]) ||
                (a >= 4 && previous[p][a] == c.value[a] && last_context[p][a] == event->context))
                q->count = before;
            else if (actions[a]==CAMERA && camera_cycle_closer(p))
                q->count = before;
            previous[p][a] = c.value[a];
            last_context[p][a] = event->context;
        }
    }
    if (pause_seat >= 0) {
        /* A simultaneous keyboard press already queued the shared pause. */
        for (int i = 0; i < kept; ++i)
            if (q->events[i].event == PAUSE) return q->count;
        ((QueueEvent)0x573c30)((pause_seat << 16) | 0xff00 | PAUSE, q);
    }
    return q->count;
}

static void write_call(BYTE *site, const void *target) {
    int32_t relative = (uintptr_t)target - (uintptr_t)site - 5;
    site[0] = 0xe8;
    memcpy(site + 1, &relative, sizeof relative);
}

/* The bundled Widescreen Fix already selects keyboard vs. gamepad. Change
   only its in-memory gamepad family, using the checked 1.4 bundle ABI. */
static void prompt_family(int family) {
    static int *mode;
    if (!mode) {
        BYTE *module=(BYTE*)GetModuleHandleW(L"NFSUnderground.WidescreenFix.asi");
        if (!module) return;
        IMAGE_NT_HEADERS *pe=(IMAGE_NT_HEADERS*)(module+((IMAGE_DOS_HEADER*)module)->e_lfanew);
        if (pe->FileHeader.TimeDateStamp!=0x6aa9b331 || pe->OptionalHeader.SizeOfImage!=0x1b6000)
            return;
        /* The glyph lookup reads its selected family with MOV EAX,[addr]. */
        if (module[0x2fb7b]!=0xa1 || *(int**)(module+0x2fb7c)!=(int*)(module+0x170b7c))
            return;
        mode=(int*)(module+0x170b7c);
    }
    if (*mode==1 || *mode==2) *mode=family;
}

typedef struct {
    IDirectInputDevice8A *device;
    DWORD product;
    BYTE previous[12];
    DWORD pov;
    LONG x,y;
} MenuPad;

static DWORD product_id(IDirectInputDevice8A *device) {
    DIPROPDWORD prop={.diph={sizeof(prop),sizeof(prop.diph),0,DIPH_DEVICE}};
    if (SUCCEEDED(device->lpVtbl->GetProperty(device,DIPROP_VIDPID,&prop.diph)))
        return prop.dwData;
    DIDEVICEINSTANCEA info={.dwSize=sizeof(info)};
    if (SUCCEEDED(device->lpVtbl->GetDeviceInfo(device,&info))) return info.guidProduct.Data1;
    return 0;
}

static void menu_buttons(BYTE *buttons) {
    /* DirectInput lists Sony face buttons west, south, east, north.
       Widescreen Fix consumes south, east, west, north, LB/RB, View/Start, L3/R3. */
    BYTE raw[12];
    memcpy(raw,buttons,sizeof raw);
    static const BYTE source[]={1,2,0,3,4,5,8,9,10,11};
    for (unsigned i=0;i<sizeof source;++i) buttons[i]=raw[source[i]];
    buttons[10]=buttons[11]=0;
}

static HRESULT __stdcall read_menu_pad(IDirectInputDevice8A *device,DIJOYSTATE2 *state) {
    HRESULT hr=device->lpVtbl->GetDeviceState(device,sizeof(*state),state);
    if (FAILED(hr)) return hr;
    static MenuPad pads[2];
    MenuPad *pad=&pads[(uintptr_t)state==0x71d9b8];
    if (pad->device!=device) {
        *pad=(MenuPad){.device=device,.product=product_id(device),.pov=0xffffffff};
    }
    int sony=LOWORD(pad->product)==0x054c;
    int activity=state->rgdwPOV[0]!=pad->pov && LOWORD(state->rgdwPOV[0])!=0xffff;
    for (unsigned i=0;i<sizeof pad->previous;++i)
        if ((state->rgbButtons[i] & ~pad->previous[i]) & 0x80) activity=1;
    if ((abs(state->lX)>4500 && abs(pad->x)<=4500) ||
        (abs(state->lY)>4500 && abs(pad->y)<=4500)) activity=1;
    if (activity) prompt_family(sony ? 2 : 1);
    memcpy(pad->previous,state->rgbButtons,sizeof pad->previous);
    pad->pov=state->rgdwPOV[0]; pad->x=state->lX; pad->y=state->lY;
    int flow=*(int*)UG_DATA(0x77a920, 16);
    const int *race=*(int**)UG_DATA(0x7361f0, 8);
    if (sony && (HIWORD(pad->product)==0x0ce6 || HIWORD(pad->product)==0x0df2) &&
        (flow==3 || (flow==6 && race && *race==5)))
        menu_buttons(state->rgbButtons);
    return hr;
}

int install_local_input(void) {
    BYTE *site = (BYTE *)0x573fb4;
    BYTE *pad = (BYTE *)0x4074d0;
    if (memcmp(site, UG_LAYOUT("\xa1\x78\xb5\x73\x00", "\xa1\x68\xb5\x73\x00"), 5) ||
        memcmp(pad, "\x8a\x86\x64\x02\x00\x00", 6)) return 0;
    BYTE *read=(BYTE*)0x4193ab;
    if (memcmp(read,"\x68\x10\x01\x00\x00\x50\xff\x51\x24",9)) return 0;
    DWORD old, pad_old, read_old;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
    if (!VirtualProtect(pad, 6, PAGE_EXECUTE_READWRITE, &pad_old)) {
        VirtualProtect(site, 5, old, &old);
        return 0;
    }
    if (!VirtualProtect(read,9,PAGE_EXECUTE_READWRITE,&read_old)) {
        VirtualProtect(pad,6,pad_old,&pad_old);
        VirtualProtect(site,5,old,&old);
        return 0;
    }
    /* The destination is already on the stack, EAX holds the device. */
    read[0]=0x50;
    write_call(read+1,read_menu_pad);
    memset(read+6,0x90,3);
    FlushInstructionCache(GetCurrentProcess(),read,9);
    VirtualProtect(read,9,read_old,&read_old);
    write_call(pad, finish_pad_buttons);
    pad[5] = 0x90;
    write_call(site, route_input);
    FlushInstructionCache(GetCurrentProcess(), pad, 6);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    VirtualProtect(pad, 6, pad_old, &pad_old);
    VirtualProtect(site, 5, old, &old);
    return 1;
}
