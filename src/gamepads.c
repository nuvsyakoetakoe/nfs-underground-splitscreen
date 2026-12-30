#include <SDL3/SDL.h>
#include "gamepads.h"
#include "diagnostics.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef struct {
    char id[32], name[96];
    SDL_Joystick *stick;
    SDL_Gamepad *mapped;
    SDL_JoystickID instance;
    int family;
} Pad;
static Pad slots[PAD_PORTS];
static int initialized;
static unsigned revision;

unsigned gamepads_revision(void) { return revision; }

int pad_family(int port) { return slots[port].family; }
int pad_present(int port) { return slots[port].stick!=NULL; }
const char *pad_name(int port) { return slots[port].name; }
const char *pad_id(int port) {
    static const char *legacy[]={"Pad1","Pad2","Pad3","Pad4"};
    return port<XINPUT_PORTS ? legacy[port] : slots[port].id;
}

static void close_pad(Pad *p) {
    if (p->mapped) SDL_CloseGamepad(p->mapped);
    else if (p->stick) SDL_CloseJoystick(p->stick);
    p->mapped=NULL;
    p->stick=NULL;
}

/* Keep the IDs saved by the USB DualSense build, including the original
   letter case of the Windows path. SDL normalizes that path to lowercase. */
static int legacy_id(const wchar_t *path,const RAWINPUTDEVICELIST *list,UINT count,char id[32]) {
    for (UINT i=0;i<count;++i) {
        if (list[i].dwType!=RIM_TYPEHID) continue;
        wchar_t raw[1024];
        UINT length=1024;
        if (GetRawInputDeviceInfoW(list[i].hDevice,RIDI_DEVICENAME,raw,&length)!=(UINT)-1 &&
            !_wcsicmp(raw,path) && wcsstr(raw,L"&MI_")) {
            snprintf(id,32,"DS%016llx",(unsigned long long)path_hash(raw));
            return 1;
        }
    }
    return 0;
}

static void open_pad(SDL_JoystickID instance,const RAWINPUTDEVICELIST *list,UINT count) {
    for (int i=0;i<PAD_PORTS;++i)
        if (slots[i].stick && slots[i].instance==instance) return;
    const char *path=SDL_GetJoystickPathForID(instance);
    SDL_GUID guid=SDL_GetJoystickGUIDForID(instance);
    /* SDL's XInput backend publishes the Windows user slot in the path.
       Reserve those four identities even if a HID device opens first. */
    int native=-1;
    if (path && !strncmp(path,"XInput#",7) && path[7]>='0' && path[7]<='3')
        native=path[7]-'0';
    else if (guid.data[14]=='x') native=SDL_GetJoystickPlayerIndexForID(instance);
    if (native>=XINPUT_PORTS || (native>=0 && slots[native].stick)) return;
    SDL_JoystickType type=SDL_GetJoystickTypeForID(instance);
    int known=SDL_IsGamepad(instance);
    if (type==SDL_JOYSTICK_TYPE_WHEEL || type==SDL_JOYSTICK_TYPE_FLIGHT_STICK) return;
    if (!known && type!=SDL_JOYSTICK_TYPE_GAMEPAD && type!=SDL_JOYSTICK_TYPE_UNKNOWN) return;
    SDL_Gamepad *mapped=known ? SDL_OpenGamepad(instance):NULL;
    SDL_Joystick *stick=mapped ? SDL_GetGamepadJoystick(mapped):SDL_OpenJoystick(instance);
    if (!stick) return;
    Pad next={.stick=stick,.mapped=mapped,.instance=instance};
    if (!mapped && (SDL_GetNumJoystickAxes(stick)<2 || SDL_GetNumJoystickButtons(stick)<4)) {
        close_pad(&next);
        return;
    }
    SDL_GamepadType family=mapped ? SDL_GetGamepadType(mapped) : SDL_GAMEPAD_TYPE_UNKNOWN;
    next.family=(family==SDL_GAMEPAD_TYPE_PS3 || family==SDL_GAMEPAD_TYPE_PS4 ||
                 family==SDL_GAMEPAD_TYPE_PS5 || SDL_GetJoystickVendor(stick)==0x054c) ? 2 : 1;
    if (native>=0) strcpy(next.id,pad_id(native));
    else {
        wchar_t key[1024];
        if (!path || !*path || !MultiByteToWideChar(CP_UTF8,0,path,-1,key,1024)) {
            char guid_text[33];
            SDL_GUIDToString(guid,guid_text,sizeof guid_text);
            const char *serial=SDL_GetJoystickSerial(stick);
            wchar_t serial_text[256];
            if (serial && *serial && MultiByteToWideChar(CP_UTF8,0,serial,-1,serial_text,256))
                swprintf(key,1024,L"%hs-%ls",guid_text,serial_text);
            else
                swprintf(key,1024,L"%hs",guid_text);
        }
        if (!(SDL_GetJoystickVendor(stick)==0x054c && SDL_GetJoystickProduct(stick)==0x0ce6 &&
              legacy_id(key,list,count,next.id)))
        {
            /* Some drivers expose the same identifier for identical controllers.
               Reuse the first unoccupied identity, including after a reconnect. */
            const unsigned long long hash=path_hash(key);
            for (int ordinal=0;ordinal<=EXTRA_PADS;++ordinal) {
                if (ordinal) snprintf(next.id,sizeof next.id,"GP%016llx-%d",hash,ordinal);
                else snprintf(next.id,sizeof next.id,"GP%016llx",hash);
                int occupied=0;
                for (int i=0;i<PAD_PORTS;++i)
                    if (slots[i].stick && !strcmp(slots[i].id,next.id)) occupied=1;
                if (!occupied) break;
            }
        }
    }
    const char *model=SDL_GetJoystickName(stick);
    snprintf(next.name,sizeof next.name,"%s",!strncmp(next.id,"DS",2)?"DualSense USB":
             model && *model ? model:"Gamepad");
    int free_slot=native, disconnected=-1;
    for (int i=XINPUT_PORTS;native<0 && i<PAD_PORTS;++i) {
        if (!strcmp(slots[i].id,next.id)) {
            if (slots[i].stick) {close_pad(&next);return;}
            free_slot=i;break;
        }
        if (!slots[i].stick && disconnected<0) disconnected=i;
        if (!slots[i].id[0] && free_slot<0) free_slot=i;
    }
    if (free_slot<0) free_slot=disconnected;
    if (free_slot>=0) {
        slots[free_slot]=next;
        ++revision;
        split_log("SDL3 connected port=%d id=%s name=%s vid=%04x pid=%04x mapped=%d rumble=%d",
            free_slot, next.id, next.name, SDL_GetJoystickVendor(stick),
            SDL_GetJoystickProduct(stick), mapped!=NULL,
            SDL_GetBooleanProperty(SDL_GetJoystickProperties(stick), SDL_PROP_JOYSTICK_CAP_RUMBLE_BOOLEAN, false));
    }
    else close_pad(&next);
}

static int drain_changes(Uint32 first,Uint32 last) {
    SDL_Event events[16];
    int changed=0, n;
    do {
        n=SDL_PeepEvents(events,16,SDL_GETEVENT,first,last);
        if (n>0) changed=1;
    } while (n==16);
    return changed;
}

/* The game runs its own Win32 message loop. Update the SDL drivers without
   pumping window messages or turning buttons and axes into queued input. */
int gamepads_update(int devices_changed) {
    int changed=0;
    if (!initialized || (initialized<0 && devices_changed)) {
        /* Request enhanced Bluetooth reports only when an effect needs them. */
        SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS,"auto");
        SDL_SetHint(SDL_HINT_XINPUT_ENABLED,"1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
        SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT,"0");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT,"0");
        SDL_SetHint(SDL_HINT_JOYSTICK_WGI,"0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX,"0");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            split_log("SDL3 initialization failed: %s", SDL_GetError());
            initialized=-1;
            return 0;
        }
        /* The group toggles leave UPDATE_COMPLETE and duplicate gamepad
           notifications queued. There is no SDL event loop to drain them. */
        for (Uint32 e=SDL_EVENT_GAMEPAD_AXIS_MOTION;e<=SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED;++e)
            SDL_SetEventEnabled(e,false);
        for (Uint32 e=SDL_EVENT_JOYSTICK_AXIS_MOTION;e<=SDL_EVENT_JOYSTICK_UPDATE_COMPLETE;++e)
            SDL_SetEventEnabled(e,e==SDL_EVENT_JOYSTICK_ADDED || e==SDL_EVENT_JOYSTICK_REMOVED);
        initialized=1;
        changed=1;
        split_log("SDL3 gamepad subsystem initialized");
    }
    if (initialized<0) return 0;
    SDL_UpdateJoysticks();
    /* SDL 3.4 also queues mapped companions for joystick add/remove even
       with the gamepad group disabled. Coalesce both sources. */
    changed |= drain_changes(SDL_EVENT_JOYSTICK_ADDED,SDL_EVENT_JOYSTICK_REMOVED);
    changed |= drain_changes(SDL_EVENT_GAMEPAD_ADDED,SDL_EVENT_GAMEPAD_REMOVED);
    return changed;
}

/* Reconcile one snapshot per batch, including devices that failed our
   axis/button checks. A replug gets a new instance ID, even for the same path. */
int gamepads_scan(const RAWINPUTDEVICELIST *list,UINT count) {
    static SDL_JoystickID *previous;
    int n=0;
    SDL_JoystickID *ids=SDL_GetJoysticks(&n);
    if (!ids) return 0;
    for (int i=0;i<PAD_PORTS;++i)
        if (slots[i].stick && !SDL_JoystickConnected(slots[i].stick)) {
            split_log("SDL3 disconnected id=%s name=%s", slots[i].id, slots[i].name);
            close_pad(&slots[i]);
            ++revision;
        }
    for (int i=0;i<n;++i) {
        const SDL_JoystickID *old=previous;
        while (old && *old && *old!=ids[i]) ++old;
        if (!old || !*old) open_pad(ids[i],list,count);
    }
    SDL_free(previous);
    previous=ids;
    return 1;
}

static BYTE trigger(Sint16 value) { return value>0 ? (BYTE)((unsigned)value*255/32767):0; }

/* Unmapped DirectInput pads commonly expose a hat and digital triggers in
   the 12-button layout. SDL's mapping takes precedence whenever available. */
static void read_generic(SDL_Joystick *j,XINPUT_GAMEPAD *s) {
    static const WORD first[]={XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_B,XINPUT_GAMEPAD_X,XINPUT_GAMEPAD_Y,
                               XINPUT_GAMEPAD_LEFT_SHOULDER,XINPUT_GAMEPAD_RIGHT_SHOULDER};
    int buttons=SDL_GetNumJoystickButtons(j), axes=SDL_GetNumJoystickAxes(j);
    int brake=-1, gas=-1;
    if (buttons>=10) {brake=6;gas=7;}
    else if (axes<6 && buttons>=6) {brake=4;gas=5;}
    else if (axes<6) {brake=1;gas=0;}
    for (int b=0;b<buttons && b<6;++b) if (b!=brake && b!=gas)
        if (SDL_GetJoystickButton(j,b)) s->wButtons|=first[b];
    int menu=buttons>=10 ? 8:6;
    if (menu<buttons && SDL_GetJoystickButton(j,menu)) s->wButtons|=XINPUT_GAMEPAD_BACK;
    if (menu+1<buttons && SDL_GetJoystickButton(j,menu+1)) s->wButtons|=XINPUT_GAMEPAD_START;
    if (menu+2<buttons && SDL_GetJoystickButton(j,menu+2)) s->wButtons|=XINPUT_GAMEPAD_LEFT_THUMB;
    if (menu+3<buttons && SDL_GetJoystickButton(j,menu+3)) s->wButtons|=XINPUT_GAMEPAD_RIGHT_THUMB;
    s->sThumbLX=SDL_GetJoystickAxis(j,0);s->sThumbLY=~SDL_GetJoystickAxis(j,1);
    if (axes>=4) {s->sThumbRX=SDL_GetJoystickAxis(j,2);s->sThumbRY=~SDL_GetJoystickAxis(j,3);}
    if (axes>=6) {
        s->bLeftTrigger=trigger(SDL_GetJoystickAxis(j,4));
        s->bRightTrigger=trigger(SDL_GetJoystickAxis(j,5));
    }
    /* Keep accept/back available even on a four-button joystick. */
    if (brake==1) {
        if (SDL_GetJoystickButton(j,0)) s->wButtons|=XINPUT_GAMEPAD_A;
        if (SDL_GetJoystickButton(j,1)) s->wButtons|=XINPUT_GAMEPAD_B;
    }
    if (brake>=0 && SDL_GetJoystickButton(j,brake)) s->bLeftTrigger=255;
    if (gas>=0 && SDL_GetJoystickButton(j,gas)) s->bRightTrigger=255;
    Uint8 hat=SDL_GetNumJoystickHats(j)>0 ? SDL_GetJoystickHat(j,0) : 0;
    if (hat&SDL_HAT_UP) s->wButtons|=XINPUT_GAMEPAD_DPAD_UP;
    if (hat&SDL_HAT_DOWN) s->wButtons|=XINPUT_GAMEPAD_DPAD_DOWN;
    if (hat&SDL_HAT_LEFT) s->wButtons|=XINPUT_GAMEPAD_DPAD_LEFT;
    if (hat&SDL_HAT_RIGHT) s->wButtons|=XINPUT_GAMEPAD_DPAD_RIGHT;
}

int split_pad_state(int port,XINPUT_STATE *state) {
    if (port<0 || port>=PAD_PORTS) return 0;
    Pad *p=&slots[port];
    if (!p->stick) return 0;
    if (!SDL_JoystickConnected(p->stick)) return 0;
    memset(state,0,sizeof *state);
    XINPUT_GAMEPAD *s=&state->Gamepad;
    SDL_Gamepad *g=p->mapped;
    if (!g) {read_generic(p->stick,s);return 1;}
    static const WORD bits[]={XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_B,XINPUT_GAMEPAD_X,XINPUT_GAMEPAD_Y,
        XINPUT_GAMEPAD_BACK,0,XINPUT_GAMEPAD_START,XINPUT_GAMEPAD_LEFT_THUMB,XINPUT_GAMEPAD_RIGHT_THUMB,
        XINPUT_GAMEPAD_LEFT_SHOULDER,XINPUT_GAMEPAD_RIGHT_SHOULDER,XINPUT_GAMEPAD_DPAD_UP,
        XINPUT_GAMEPAD_DPAD_DOWN,XINPUT_GAMEPAD_DPAD_LEFT,XINPUT_GAMEPAD_DPAD_RIGHT};
    for (unsigned i=0;i<sizeof bits/sizeof bits[0];++i)
        if (SDL_GetGamepadButton(g,(SDL_GamepadButton)i)) s->wButtons|=bits[i];
    s->sThumbLX=SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTX);
    s->sThumbLY=~SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY);
    s->sThumbRX=SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTX);
    s->sThumbRY=~SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTY);
    s->bLeftTrigger=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    s->bRightTrigger=trigger(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    return 1;
}

int split_pad_rumble(int port, WORD low, WORD high, DWORD duration) {
    if (port<0 || port>=PAD_PORTS) return 0;
    Pad *p=&slots[port];
    if (!p->stick || !SDL_JoystickConnected(p->stick)) return 0;
    int ok=p->mapped ? SDL_RumbleGamepad(p->mapped,low,high,duration) :
                       SDL_RumbleJoystick(p->stick,low,high,duration);
    if (!ok && (low || high)) split_log("SDL3 rumble failed id=%s: %s",p->id,SDL_GetError());
    return ok;
}
