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
#include "diagnostics.h"
#include "rumble.h"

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

/* The bundled Widescreen Fix indexes a 32-bit pointer with an offset that
   the game has already converted to bytes. Fix the scale before either
   slot reaches its callback, without touching graphics or files on disk. */
static BYTE *wsf;
static void check_widescreen(void) {
    static int checked;
    if (checked) return;
    BYTE *m=(BYTE*)GetModuleHandleW(L"NFSUnderground.WidescreenFix.asi");
    if (!m) return;
    checked=1;
    IMAGE_NT_HEADERS *pe=(IMAGE_NT_HEADERS*)(m+((IMAGE_DOS_HEADER*)m)->e_lfanew);
    if (pe->FileHeader.TimeDateStamp!=0x6aa9b331 || pe->OptionalHeader.SizeOfImage!=0x1b6000 ||
        m[0x2fb7b]!=0xa1 || *(int**)(m+0x2fb7c)!=(int*)(m+0x170b7c) ||
        *(BYTE**)(m+0x2db06)!=m+0x170b08) {
        split_log("Unknown Widescreen Fix build, input correction unavailable");
        return;
    }
    BYTE *lea=m+0x2d9f8;
    if (!memcmp(lea,"\x8d\x1c\x88\x33\xc9\x8b\x33",7)) {
        DWORD old;
        if (VirtualProtect(lea,3,PAGE_EXECUTE_READWRITE,&old)) {
            lea[2]=0x08; /* lea ebx,[eax+ecx] */
            FlushInstructionCache(GetCurrentProcess(),lea,3);
            VirtualProtect(lea,3,old,&old);
        }
    }
    if (memcmp(lea,"\x8d\x1c\x08",3)) {
        split_log("Widescreen Fix joystick offset correction failed");
        return;
    }
    wsf=m;
    split_log("Widescreen Fix joystick byte offset verified");
}

static void prompt_family(int port) {
    if (!wsf) return;
    int *mode=(int*)(wsf+0x170b7c);
    if (*mode==1 || *mode==2) {
        *mode=pad_family(port);
        wsf[0x170b08]=1;
    }
}

/* The game still enumerates DirectInput devices. Let its wheel path run,
   but do not feed a second copy of any gamepad to the game or WSFix. */
static HRESULT __stdcall read_native_pad(IDirectInputDevice8A *device,DIJOYSTATE2 *state) {
    static IDirectInputDevice8A *devices[2];
    static int passthrough[2];
    int slot=(uintptr_t)state==0x71d9b8;
    check_widescreen();
    if (devices[slot]!=device) {
        DIDEVICEINSTANCEA info={.dwSize=sizeof(info)};
        device->lpVtbl->GetDeviceInfo(device,&info);
        int type=GET_DIDEVICE_TYPE(info.dwDevType);
        devices[slot]=device;
        passthrough[slot]=type==DI8DEVTYPE_DRIVING || type==DI8DEVTYPE_FLIGHT ||
            type==DI8DEVTYPE_SUPPLEMENTAL;
        split_log("DirectInput slot=%d type=%d product=%08lx %s",slot+1,type,
            info.guidProduct.Data1,passthrough[slot]?"native":"suppressed for SDL3");
    }
    if (passthrough[slot]) return device->lpVtbl->GetDeviceState(device,sizeof(*state),state);
    memset(state,0,sizeof *state);
    memset(state->rgdwPOV,0xff,sizeof state->rgdwPOV);
    return DI_OK;
}

static int active_pad=-1;
static XINPUT_STATE samples[PAD_PORTS];
static int responding[PAD_PORTS];

static void menu_shortcut(WORD b, WORD pressed);

static void poll_controls(int focused,int flow,int stage) {
    static WORD previous_buttons[PAD_PORTS];
    static unsigned moving[PAD_PORTS];
    static DWORD logged[PAD_PORTS];
    split_poll_devices();
    if (!focused || (active_pad>=0 && !pad_present(active_pad))) active_pad=-1;
    for (int port=0;port<PAD_PORTS;++port) {
        XINPUT_GAMEPAD *g=&samples[port].Gamepad;
        responding[port]=focused && split_pad_state(port,&samples[port]);
        if (!responding[port]) {
            memset(g,0,sizeof *g);
            if (active_pad==port) active_pad=-1;
        }
        unsigned motion=0;
        if (abs(g->sThumbLX)>XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE ||
            abs(g->sThumbLY)>XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) motion|=1;
        if (abs(g->sThumbRX)>XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE ||
            abs(g->sThumbRY)>XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE) motion|=2;
        if (g->bLeftTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) motion|=4;
        if (g->bRightTrigger>XINPUT_GAMEPAD_TRIGGER_THRESHOLD) motion|=8;
        WORD pressed=g->wButtons & ~previous_buttons[port];
        if (pressed || (motion & ~moving[port])) {
            DWORD now=GetTickCount();
            if (active_pad!=port || !logged[port] || now-logged[port]>=1000) {
                split_log("SDL3 activity id=%s port=%d flow=%d stage=%d buttons=%04x LS=%d RS=%d LT=%u RT=%u",
                    pad_id(port),port,flow,stage,pressed,!!(motion&1),!!(motion&2),
                    g->bLeftTrigger,g->bRightTrigger);
                logged[port]=now;
            }
            active_pad=port;
            prompt_family(port);
        }
        if (flow==3) menu_shortcut(g->wButtons,pressed);
        previous_buttons[port]=g->wButtons;
        moving[port]=motion;
    }
    if (active_pad<0)
        for (int i=0;i<PAD_PORTS;++i) if (responding[i]) {active_pad=i;break;}
}

/* Keep the PC shortcuts used by the bundled button prompts. FEng consumes
   this character once, on the next front-end tick. Never send OS keystrokes
   or replace a pending keyboard character. */
static void menu_shortcut(WORD b, WORD pressed) {
    BYTE *pending=(BYTE*)UG_DATA(0x7363b1,8);
    if (!pressed || *pending) return;
    const WORD thumbs=XINPUT_GAMEPAD_LEFT_THUMB|XINPUT_GAMEPAD_RIGHT_THUMB;
    if ((pressed&thumbs) && (b&thumbs)==thumbs) *pending='Q';
    else if (pressed&XINPUT_GAMEPAD_BACK) *pending='C';
    else if (pressed&XINPUT_GAMEPAD_X) *pending='P';
    else if (pressed&XINPUT_GAMEPAD_Y) *pending='Z';
    else if (pressed&XINPUT_GAMEPAD_LEFT_THUMB) *pending='T';
    else if (pressed&XINPUT_GAMEPAD_RIGHT_THUMB) *pending='D';
}

/* The two devices share one front-end cursor. Keep the aggregate pressed
   until the last device releases it, including on loss of focus. */
static void menu_controls(JoyQueue *q,int flow,int stage) {
    static const struct { WORD mask; BYTE event; } map[]={
        {XINPUT_GAMEPAD_A,0x1d},{XINPUT_GAMEPAD_B,0x1f},{XINPUT_GAMEPAD_START,0x16},
        {XINPUT_GAMEPAD_LEFT_SHOULDER,0x1a},{XINPUT_GAMEPAD_RIGHT_SHOULDER,0x19},
        {XINPUT_GAMEPAD_DPAD_UP,0x22},{XINPUT_GAMEPAD_DPAD_DOWN,0x23},
        {XINPUT_GAMEPAD_DPAD_LEFT,0x24},{XINPUT_GAMEPAD_DPAD_RIGHT,0x25},
        {0x400,0x1b},{0x800,0x1c}
    };
    static WORD held, sent;
    WORD buttons=0;
    for (int i=0;i<PAD_PORTS;++i) {
        const XINPUT_GAMEPAD *s=&samples[i].Gamepad;
        buttons|=s->wButtons;
        if (s->sThumbLX>16000) buttons|=XINPUT_GAMEPAD_DPAD_RIGHT;
        if (s->sThumbLX<-16000) buttons|=XINPUT_GAMEPAD_DPAD_LEFT;
        if (s->sThumbLY>16000) buttons|=XINPUT_GAMEPAD_DPAD_UP;
        if (s->sThumbLY<-16000) buttons|=XINPUT_GAMEPAD_DPAD_DOWN;
        if (s->bLeftTrigger>100) buttons|=0x400;
        if (s->bRightTrigger>100) buttons|=0x800;
    }
    int menu=flow==1 || flow==3 || (flow==6 && stage!=4);
    WORD next=menu ? buttons & (sent | ~held) : 0;
    for (unsigned i=0;i<sizeof map/sizeof map[0];++i) {
        WORD bit=map[i].mask;
        if ((sent^next)&bit)
            ((QueueEvent)0x573c30)(map[i].event | (next&bit ? 0x100 : 0),q);
    }
    sent=next;
    held=buttons;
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
    static int last_flow=-1, last_racing=-1, last_stage=-1, last_players=-1;
    int flow=*(int *)UG_DATA(0x77a920, 16), racing=split_racing();
    int players=*(int *)UG_DATA(0x78a320, 16);
    const int *race=*(int **)UG_DATA(0x7361f0, 8);
    int stage=flow==6 && race ? *race : -1;
    if (flow!=last_flow || racing!=last_racing || stage!=last_stage || players!=last_players) {
        split_log("Game flow=%d split race active=%d stage=%d local players=%d",flow,racing,stage,players);
        last_flow=flow; last_racing=racing; last_stage=stage; last_players=players;
    }
    DWORD pid=0;
    GetWindowThreadProcessId(GetForegroundWindow(),&pid);
    int focused=pid==GetCurrentProcessId();
    int solo=players==1 && stage==4;
    static unsigned revision;
    static int was_solo;
    check_widescreen();
    poll_controls(focused,flow,stage);
    menu_controls(q,flow,stage);
    if (revision!=gamepads_revision()) {
        revision=gamepads_revision();
        assigned=0;
        split_rumble_stop();
    }
    /* Keep the last axes across a pause so a trigger released in the
       pause menu sends its neutral sample when driving resumes. */
    if (!(flow==6 && players==1 && stage==7) && solo!=was_solo) {
        memset(previous,0,sizeof previous);
        previous[0][0]=previous[1][0]=128;
        memset(last_context,0,sizeof last_context);
        memset(start_released,0,sizeof start_released);
        assigned=0;
        was_solo=solo;
    }
    if (!racing && !solo) {
        split_rumble_stop();
        memset(start_released, 0, sizeof start_released);
        camera_end_input();
        if (assigned && *(int *)UG_DATA(0x77a920, 16) != 6) {
            assigned = 0;
            ports[0] = ports[1] = -1;
        }
        memset(last_context, 0, sizeof last_context);
        return q->count;
    }
    if (solo) {
        if (ports[0]!=active_pad || !assigned) {
            split_log("Solo SDL3 pad=%s",active_pad>=0 ? pad_id(active_pad) : "none");
            split_rumble_stop();
            ports[0]=active_pad;
            ports[1]=PORT_UNAVAILABLE;
            assigned=1;
        }
    } else {
        if (!assigned) assign_devices();
        int n=0;
        for (int i=0;i<q->count;++i)
            if (!owns_event(q->events[i].event)) q->events[n++]=q->events[i];
        q->count=n;
    }
    int kept=q->count;
    int pause_seat = -1;
    static int last_connected[2]={-1,-1};
    camera_begin_input(focused,solo || ports[0]==PORT_KEYBOARD || ports[0]==PORT_RAW_KEYBOARD ? 0 :
        ports[1]==PORT_KEYBOARD || ports[1]==PORT_RAW_KEYBOARD ? 1 : -1);
    for (int p=0; p<players; ++p) {
        Controls c={{128}};
        XINPUT_STATE s={0};
        int pad_connected=ports[p]>=0 && responding[ports[p]];
        if (pad_connected) {
            s=samples[ports[p]];
            c=gamepad(&s.Gamepad);
        } else if (focused && !solo && (ports[p]==PORT_KEYBOARD || ports[p]==PORT_RAW_KEYBOARD))
            c=keyboard(p,ports[p]);
        int start = (s.Gamepad.wButtons & XINPUT_GAMEPAD_START) != 0;
        if (pad_connected!=last_connected[p] && ports[p]>=0 && pid==GetCurrentProcessId()) {
            split_log("P%d race pad port=%d %s",p+1,ports[p],pad_connected ? "responding" : "not responding");
            last_connected[p]=pad_connected;
        }
        split_rumble_update(p,ports[p],pad_connected && split_vibration_enabled(p) &&
            (p==0 || ports[p]!=ports[0]));
        if (pad_connected && start && start_released[p] && pause_seat < 0) pause_seat = p;
        start_released[p] = pad_connected && !start;
        camera_stick(p, s.Gamepad.sThumbRX, s.Gamepad.sThumbRY);
        for (unsigned i = 0; i < ACTION_COUNT; ++i) {
            unsigned a = i;
            /* Both Drag directions share one native latch. Release the old
               direction before pressing the new one on a direct reversal. */
            if (i >= ACTION_COUNT - 2 && c.value[ACTION_COUNT - 2])
                a = i == ACTION_COUNT - 2 ? ACTION_COUNT - 1 : ACTION_COUNT - 2;
            /* Solo keeps the original keyboard and steering wheel input.
               Send a single release, then leave neutral axes alone. */
            if (solo && c.value[a]==(a==0 ? 128 : 0) && previous[p][a]==c.value[a]) continue;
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
        split_rumble_stop();
        /* A simultaneous keyboard press already queued the shared pause. */
        for (int i = 0; i < kept; ++i)
            if (q->events[i].event == PAUSE) return q->count;
        /* Pause belongs to the shared front-end cursor. If it is opened
           on port 1 the game rejects resume commands sent on port 0. */
        split_log("P%d requested shared pause",pause_seat+1);
        ((QueueEvent)0x573c30)(0xff00 | PAUSE, q);
    }
    return q->count;
}

static void write_call(BYTE *site, const void *target) {
    int32_t relative = (uintptr_t)target - (uintptr_t)site - 5;
    site[0] = 0xe8;
    memcpy(site + 1, &relative, sizeof relative);
}

int install_local_input(int apply) {
    BYTE *site = game_sites.input;
    BYTE *pad = (BYTE *)0x4074d0;
    if (memcmp(site, UG_LAYOUT("\xa1\x78\xb5\x73\x00", "\xa1\x68\xb5\x73\x00"), 5) ||
        memcmp(pad, "\x8a\x86\x64\x02\x00\x00", 6)) return 0;
    if (memcmp((void*)0x4e6f04,"\x8a\x1d",2) ||
        *(BYTE**)0x4e6f06!=(BYTE*)UG_DATA(0x7363b1,8)) return 0;
    BYTE *read=(BYTE*)0x4193ab;
    if (memcmp(read,"\x68\x10\x01\x00\x00\x50\xff\x51\x24",9)) return 0;
    if (!apply) return 1;
    check_widescreen();
    DWORD old, pad_old, read_old;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return 0;
    if (!VirtualProtect(pad, 6, PAGE_EXECUTE_READWRITE, &pad_old)) {
        VirtualProtect(site, 5, old, &old);
        return 0;
    }
    SIZE_T span=9;
    if (!VirtualProtect(read,span,PAGE_EXECUTE_READWRITE,&read_old)) {
        VirtualProtect(pad,6,pad_old,&pad_old);
        VirtualProtect(site,5,old,&old);
        return 0;
    }
    /* The destination is already on the stack, EAX holds the device. */
    read[0]=0x50;
    write_call(read+1,read_native_pad);
    memset(read+6,0x90,3);
    FlushInstructionCache(GetCurrentProcess(),read,span);
    VirtualProtect(read,span,read_old,&read_old);
    write_call(pad, finish_pad_buttons);
    pad[5] = 0x90;
    write_call(site, route_input);
    FlushInstructionCache(GetCurrentProcess(), pad, 6);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    VirtualProtect(pad, 6, pad_old, &pad_old);
    VirtualProtect(site, 5, old, &old);
    return 1;
}
