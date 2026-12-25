#include "game_layout.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <string.h>
#include "diagnostics.h"
#include "gamepads.h"
#include "rumble.h"

typedef struct {
    const void *car;
    float velocity[3];
    float impact;
    DWORD sampled, refreshed;
    WORD low, high;
    int port, active, failed;
} Rumble;

static Rumble seats[2];

static void stop_seat(Rumble *r) {
    if (r->active && (r->low || r->high))
        split_pad_rumble(r->port, 0, 0, 0);
    memset(r, 0, sizeof *r);
}

void split_rumble_stop(void) {
    for (int seat=0; seat<2; ++seat) stop_seat(&seats[seat]);
}

static float unit(float value) {
    return fminf(1.0f,fmaxf(0.0f,value));
}

void split_rumble_update(int seat, int port, int active) {
    Rumble *r=&seats[seat];
    if (!active || port<0 || port>=PAD_PORTS) { stop_seat(r); return; }
    if (r->active && r->port!=port) stop_seat(r);
    if (!r->active) { r->active=1; r->port=port; }

    /* The car stores its world velocity at +0x70 and signed forward speed
       at +0x3d0. Use the same live driver array as the camera hooks. */
    const BYTE *player=((const BYTE **)UG_DATA(0x7361bc, 8))[seat];
    const BYTE *car=player ? *(const BYTE *const *)(player+4) : NULL;
    if (!car) { stop_seat(r); return; }
    DWORD now=GetTickCount();
    DWORD elapsed=now-r->sampled;
    if (r->car==car && elapsed<30) return;
    const float *velocity=(const float *)(car+0x70);
    float forward=*(const float *)(car+0x3d0);
    if (!isfinite(forward) || fabsf(forward)>300 ||
        !isfinite(velocity[0]) || !isfinite(velocity[1]) || !isfinite(velocity[2])) {
        stop_seat(r);
        return;
    }
    float speed2=velocity[0]*velocity[0]+velocity[1]*velocity[1]+velocity[2]*velocity[2];
    if (!isfinite(speed2) || speed2>90000) { stop_seat(r); return; }
    if (r->car!=car || elapsed>200) {
        if (r->low || r->high) split_pad_rumble(port,0,0,0);
        r->low=r->high=0;
        r->impact=0;
        memcpy(r->velocity,velocity,sizeof r->velocity);
        r->car=car;
        r->sampled=now;
        return;
    }
    r->sampled=now;
    float dt=elapsed*0.001f;
    float dx=velocity[0]-r->velocity[0], dy=velocity[1]-r->velocity[1], dz=velocity[2]-r->velocity[2];
    float change=sqrtf(dx*dx+dy*dy+dz*dz);
    memcpy(r->velocity,velocity,sizeof r->velocity);
    /* Collisions and hard landings produce a short kick. Ordinary braking and
       cornering are below the acceleration threshold. Decay is time based. */
    r->impact=fmaxf(0,r->impact-dt*4.5f);
    if (change>2.5f) r->impact=fmaxf(r->impact,unit((change/dt-35.0f)/130.0f));

    /* Sustained sideways motion produces a lighter, high-frequency skid. */
    float sideways=sqrtf(fmaxf(0,speed2-forward*forward-velocity[2]*velocity[2]));
    float skid=speed2>64.0f ? unit((sideways-3.0f)/10.0f) : 0;
    WORD low=(WORD)(r->impact*65535.0f);
    WORD high=(WORD)(fmaxf(r->impact*0.73f,skid*0.27f)*65535.0f);
    /* Quantize small changes and renew SDL's short effects only when needed. */
    low &= 0xff00;
    high &= 0xff00;
    if (r->failed) return;
    if (low==r->low && high==r->high && (!(low || high) || now-r->refreshed<75)) return;
    if (!split_pad_rumble(port,low,high,120)) {
        split_log("P%d rumble unavailable on port=%d",seat+1,port);
        r->failed=1;
        split_pad_rumble(port,0,0,0);
        r->low=r->high=0;
        return;
    }
    if (!(r->low || r->high) && (low || high) && !r->refreshed)
        split_log("P%d rumble started on port=%d",seat+1,port);
    r->low=low;
    r->high=high;
    r->refreshed=now;
}
