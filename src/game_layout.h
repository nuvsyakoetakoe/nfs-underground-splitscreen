/* The EU 1.4 linker moved two groups of globals relative to the US build.
   Deltas are specified only at verified references, including instruction operands. */
#pragma once
#ifdef NFSU_EU_LAYOUT
#define UG_LAYOUT(us, eu) eu
#define UG_DATA(us, delta) ((us) - (delta))
#define UG_ASM(us, delta) "(" #us "-" #delta ")"
#else
#define UG_LAYOUT(us, eu) us
#define UG_DATA(us, delta) (us)
#define UG_ASM(us, delta) #us
#endif
