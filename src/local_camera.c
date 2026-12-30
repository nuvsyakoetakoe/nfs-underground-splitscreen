#include "game_layout.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "local_camera.h"

typedef struct {
    float yaw, pitch, stick_x, stick_y;
    LARGE_INTEGER last_update;
    float idle;
    void *owner;
    int mode;
} Orbit;
static Orbit orbit[2];
static int active;
enum { CLOSE_CHASE = 1 };
static void *closer_mover[2];

/* Insert one selection after the native close chase view. Keep the mover in
   its native mode so damping, collision response and look-back still run. */
int camera_cycle_closer(int seat) {
    char *player=((char **)UG_DATA(0x7361bc, 8))[seat];
    char *mover=player ? *(char **)(player+0x27c) : NULL;
    if (active && mover && *(int*)(mover+0x40)==CLOSE_CHASE && closer_mover[seat]!=mover) {
        closer_mover[seat]=mover;
        return 1;
    }
    closer_mover[seat]=NULL;
    return 0;
}
static int mouse_seat;
static int mouse_enabled, mouse_x, mouse_y;
static float frequency, mouse_speed, stick_speed, timeout, return_speed;
static int enabled, invert, horizontal;

/* Observe the relative DirectInput sample before the game clamps its menu cursor. */
__attribute__((used)) static void mouse_sample(const int *mouse) {
    if (mouse_enabled) {
        mouse_x += mouse[3];
        mouse_y += mouse[4];
    }
}

__attribute__((naked)) static void observe_mouse(void) {
    __asm__ volatile("pushal; pushl %ebx; call _mouse_sample; addl $4,%esp; popal;"
                     "pushl $0x4131a0; ret");
}

static float stick_axis(short v) {
    const int dead = XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE;
    int length = abs(v);
    if (length <= dead) return 0;
    return copysignf((length-dead) / (float)((v < 0 ? 32768 : 32767)-dead), v);
}

void camera_stick(int seat, short x, short y) {
    orbit[seat].stick_x = stick_axis(x);
    orbit[seat].stick_y = horizontal ? 0 : stick_axis(y);
}

/* Keep the outgoing pose relative to the moving car. A quick second press
   starts the next transition from the pose that was actually displayed. */
typedef struct {
    void *owner;
    int selected;
    float elapsed;
    float last_eye[3], last_target[3];
    float start_eye[3], start_target[3];
} ChaseTransition;
static ChaseTransition chase[2];

static void update_chase(int seat, void *mover, char *car, int selected,
                         float dt, float *eye, float *target) {
    ChaseTransition *t=&chase[seat];
    const float duration=0.60f;
    if (!car || *((BYTE *)mover+0x45)) {
        t->owner=NULL;
        return;
    }
    const float *position=(const float *)(car+0x50);
    if (t->owner!=mover) {
        t->owner=mover;
        t->selected=selected;
        t->elapsed=duration;
    } else if (t->selected!=selected) {
        memcpy(t->start_eye,t->last_eye,sizeof t->start_eye);
        memcpy(t->start_target,t->last_target,sizeof t->start_target);
        t->selected=selected;
        t->elapsed=0;
    }
    t->elapsed=fminf(duration,t->elapsed+dt);
    float u=t->elapsed/duration;
    float remaining=1-u*u*(3-2*u);
    for (int axis=0;axis<3;++axis) {
        if (selected) eye[axis]=target[axis]+0.80f*(eye[axis]-target[axis]);
        if (t->elapsed<duration) {
            eye[axis]+=remaining*(position[axis]+t->start_eye[axis]-eye[axis]);
            target[axis]+=remaining*(position[axis]+t->start_target[axis]-target[axis]);
        }
        t->last_eye[axis]=eye[axis]-position[axis];
        t->last_target[axis]=target[axis]-position[axis];
    }
}

/* Called at the chase camera's final eye/target calculation. Returning zero
   hands the original call (including Widescreen Fix) its untouched registers. */
__attribute__((used)) static int orbit_camera(void *mover, float *target, float *eye) {
    if (!active) return 0;
    for (int seat = 0; seat < 2 && seat < *(int*)UG_DATA(0x78a320,16); ++seat) {
        char *player = ((char **)UG_DATA(0x7361bc, 8))[seat];
        if (!player || *(void **)(player + 0x27c) != mover) continue;
        Orbit *o = &orbit[seat];
        int mode = *(int *)((char *)mover + 0x40);
        int mx = 0, my = 0;
        if (seat == mouse_seat && mouse_enabled) {
            mx = mouse_x; my = mouse_y;
            mouse_x = mouse_y = 0;
        }
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        float dt = o->last_update.QuadPart ? fminf(0.05f, (now.QuadPart-o->last_update.QuadPart)/frequency) : 0;
        o->last_update = now;
        if (o->owner != mover || o->mode != mode || *((BYTE *)mover + 0x45)) {
            o->owner = mover; o->mode = mode;
            o->yaw = o->pitch = o->idle = 0;
        }
        char *car = *(char **)(player + 4);
        int selected = closer_mover[seat]==mover && mode==CLOSE_CHASE;
        if (!enabled || (mode != 0 && mode != 1) || *((BYTE *)mover + 0x45)) {
            update_chase(seat,mover,car,selected,dt,eye,target);
            break;
        }

        float dx = -mouse_speed * mx - stick_speed * o->stick_x * dt;
        float dy = mouse_speed * my - stick_speed * o->stick_y * dt;
        if (dx || dy) {
            o->yaw = remainderf(o->yaw + dx, 6.2831853f);
            o->pitch = fminf(1.0472f, fmaxf(-0.3491f, o->pitch + (invert ? -dy : dy)));
            o->idle = 0;
        } else {
            o->idle += dt;
            if (o->idle >= timeout && car && fabsf(*(float *)(car + 0x3d0)) > 0.5f) {
                float decay = expf(-return_speed * dt);
                o->yaw *= decay; o->pitch *= decay;
                if (fabsf(o->yaw) + fabsf(o->pitch) < 0.001f) o->yaw = o->pitch = 0;
            }
        }
        if (o->yaw || o->pitch) {
            float x = eye[0]-target[0], y = eye[1]-target[1], z = eye[2]-target[2];
            float planar = hypotf(x,y), radius = hypotf(planar,z);
            float yaw = atan2f(y,x) + o->yaw;
            float pitch = fmaxf(-1.3963f, fminf(1.3963f, atan2f(z,planar) + o->pitch));
            eye[0] = target[0] + radius*cosf(pitch)*cosf(yaw);
            eye[1] = target[1] + radius*cosf(pitch)*sinf(yaw);
            eye[2] = target[2] + radius*sinf(pitch);
        }
        update_chase(seat,mover,car,selected,dt,eye,target);
        break;
    }
    return 1;
}

__attribute__((naked)) static void per_view_look_at(void) {
    __asm__ volatile("leal 0xd4(%esp),%esi; pushal; pushl %edi; pushl %eax; pushl %ebx;"
                     "call _orbit_camera; addl $12,%esp; testl %eax,%eax; popal; jz 1f;"
                     "pushl $0x48c171; pushl $0x40b780; ret;"
                     "1: pushl $0x48c16c; ret");
}

static int replace_branch(BYTE *site, const BYTE *expected, size_t size, BYTE opcode, void (*fn)(void)) {
    DWORD old;
    if (memcmp(site, expected, size) || !VirtualProtect(site,size,PAGE_EXECUTE_READWRITE,&old)) return 0;
    int32_t relative = (uintptr_t)fn - (uintptr_t)site - 5;
    site[0] = opcode;
    memcpy(site+1,&relative,4);
    memset(site+5,0x90,size-5);
    FlushInstructionCache(GetCurrentProcess(),site,size);
    VirtualProtect(site,size,old,&old);
    return 1;
}

static float setting(const char *ini, const char *key, const char *fallback) {
    char value[64];
    GetPrivateProfileStringA("CAMERA",key,fallback,value,sizeof value,ini);
    return strtof(value,NULL);
}

int camera_sites_match(void) {
    return !memcmp((void *)0x48c171, "\x8b\x43\x10\x50", 4) &&
           !memcmp((void *)0x413187, "\xe8\x14\x00\x00\x00", 5) &&
           !memcmp((void *)0x48c165, "\x8d\xb4\x24\xd4\x00\x00\x00", 7);
}

static int install_camera(void) {
    char ini[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL,ini,sizeof ini);
    if (!len || len >= sizeof ini) return 0;
    char *name = strrchr(ini,'\\');
    const char suffix[] = "scripts\\NFSUnderground.WidescreenFix.ini";
    if (!name || (size_t)(name+1-ini) + sizeof suffix > sizeof ini) return 0;
    memcpy(name+1,suffix,sizeof suffix);
    enabled = setting(ini,"Enable","1") != 0;
    invert = setting(ini,"InvertLook","0") != 0;
    horizontal = setting(ini,"OnlyAllowHorizontalStickMovement","0") != 0;
    mouse_speed = setting(ini,"MouseLookSensitivity","1") * 0.002618f;
    stick_speed = setting(ini,"StickLookSensitivity","1") * 1.0472f;
    timeout = setting(ini,"CameraReturnTimeout","3");
    return_speed = setting(ini,"CameraReturnSpeed","2");
    LARGE_INTEGER ticks;
    QueryPerformanceFrequency(&ticks);
    frequency = (float)ticks.QuadPart;
    /* Leave the Widescreen Fix hooks intact outside active driving. */
    if (memcmp((void *)0x48c171,"\x8b\x43\x10\x50",4)) return 0;
    if (!replace_branch((BYTE *)0x413187,(const BYTE *)"\xe8\x14\x00\x00\x00",5,0xe8,observe_mouse)) return 0;
    return replace_branch((BYTE *)0x48c165,(const BYTE *)"\x8d\xb4\x24\xd4\x00\x00\x00",7,0xe9,per_view_look_at);
}

void camera_begin_input(int focused, int keyboard_seat) {
    static int installed = -1;
    if (installed < 0) installed = install_camera();
    active = installed;
    mouse_seat = keyboard_seat;
    mouse_enabled = active && enabled && focused && keyboard_seat >= 0;
    if (!mouse_enabled) mouse_x = mouse_y = 0;
}

void camera_end_input(void) {
    const int *race=*(int**)UG_DATA(0x7361f0, 8);
    if (*(int*)UG_DATA(0x77a920, 16)!=6 || !race || *race!=5) {
        memset(closer_mover,0,sizeof closer_mover);
        memset(chase,0,sizeof chase);
    }
    if (!active) return;
    active = mouse_enabled = mouse_x = mouse_y = 0;
    memset(orbit,0,sizeof orbit);
}
