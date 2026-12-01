// Phase 1 (60 FPS, docs/ABOVE_60_FPS.md): divert of sys::Time (main+0x43ea30).
//
// ROOT of the double speed at 60 fps: sys::Time's update function imposes a MINIMUM OF 2 FRAMES
// per present (w = max(w, 2), where w counts units of 1/59.94 s).
// At 30 fps each present is worth 2 game frames (dt=33.3 ms); at 60 fps it is also worth 2
// (the minimum) -> 60 presents/s x 33.3 ms = 2 s of world per second of clock.
//
// The game's function is called by recompiled code (eowgame.dll) with direct C calls,
// so hle_override (which hooks the dispatch) does NOT reach it: the prologue of the host code has
// to be diverted (jmp [rip] to our function). Only with EOWRECOMP_FPS > 30.
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "hle.h"
#include "rt.h"

#define TIME_UPDATE  0x700043EA30ull  // sys::Time::update (x0 = object at *(u64*)0x184a020)
#define PROG_ACTIVE  0x7000987DC0ull  // nn::oe::GetProgramTotalActiveTime (1st BL; ignores x0)
#define TICK_CONV    0x7000986D80ull  // nn::os::ConvertToTick (2nd BL; x0 = result of the 1st)
#define SPAN_CONV    0x7000986530ull  // nn::os::ConvertToTimeSpan (3rd BL; x0 = dt in ticks)
#define CLOCK_UPDATE 0x700043E8D0ull  // clock::update (x0 = t+0x20/0x58/0x90/0xc8)
#define PROLOGO      0xf81e0ff3ull    // first ARM64 word of the 0x43ea30 prologue
#define G(T, base, off) (*(T *)((uint8_t *)(uintptr_t)(base) + (off)))  // guest read/write

#include "../settings.h"

// Reimplementation of main+0x43ea30 (same maths, different minimum per mode).
// 60 fps: integer w with a minimum of 1.  >60 or 0 (no limit): smoothed fractional delta (mean of 4),
// minimum 0.2. The rest (max cap, reset after a stall) is kept from the original.
double g_fps_units;   // game time so far, in units of 1/59.94 s (the sum of w), and what this frame added: the scripts' gate
float g_fps_w = 2.0f;  // (fps60_scripts.c)
static void time_update(Cpu *c) {
    static _Atomic long trace;
    long k = atomic_fetch_add(&trace, 1);
    uint64_t t = c->x[0];
    if (fps60_log_on() && (k < 5 || (k % 300) == 0))
        LOG("[fps60-time] call #%ld x0=%llx\n", k, (unsigned long long)t);
    if (!t) return;
    guest_call(c, PROG_ACTIVE);  // x0 = the program's active time (nn::oe)
    guest_call(c, TICK_CONV);    // x0 = tick
    uint64_t tick = c->x[0];
    uint64_t dt = tick - G(uint64_t, t, 0x10);
    G(uint64_t, t, 8) = dt;
    G(uint64_t, t, 0x10) = tick;
    G(uint64_t, t, 0x18) += dt;
    c->x[0] = dt;
    guest_call(c, SPAN_CONV);    // x0 = ns de dt
    double us = (double)c->x[0] / 1000.0;
    int fps = fps_cfg();
    float maxr = (float)G(int32_t, t, 0x100);  // object cap (4)
    float w;
    if (fps > 60 || fps == 0) {
        static float anillo[4];
        static int ri, rin;
        anillo[ri++ & 3] = (float)(us / 16683.35);
        if (rin < 4) rin++;
        float s = 0.0f;
        for (int i = 0; i < rin; i++) s += anillo[i];
        w = s / rin;
    } else {  // 60: like the original but with a minimum of 1 instead of 2
        w = (float)(int)(us / 16683.35f + 0.1f);
        if (w < 1.0f) w = 1.0f;
    }
    if (w > maxr + 10.0f) w = 2.0f;  // stall: back to the minimum step
    else if (w > maxr) w = maxr;
    G(float, t, 0x44) = w;
    g_fps_w = w;
    g_fps_units += w;
    if (fps60_log_on() && (k % 300) == 0)
        LOG("[fps60-time] #%ld us=%.0f w=%.3f maxr=%.1f fps=%d\n", k, us, w, maxr, fps);
    static const uint64_t reloj_off[4] = {0x20, 0x58, 0x90, 0xc8};
    for (int i = 0; i < 4; i++) {
        c->x[0] = t + reloj_off[i];
        guest_call(c, CLOCK_UPDATE);
    }
}

static void detour_install(void) {
    GuestFn f = dispatch_lookup(TIME_UPDATE);
    if (!f) {
        LOG("[fps60-time] dispatch_lookup(main+0x43ea30) empty; no divert\n");
        return;
    }
    uint32_t w0 = G(uint32_t, TIME_UPDATE, 0);  // guest ARM64 prologue
    if (w0 != PROLOGO) {
        LOG("[fps60-time] unexpected prologue %08x (expected %08llx); no divert\n", w0,
            (unsigned long long)PROLOGO);
        return;
    }
#ifdef _WIN32
    void *code = (void *)(uintptr_t)f;
    DWORD old;
    if (!VirtualProtect(code, 16, PAGE_EXECUTE_READWRITE, &old)) {
        LOG("[fps60-time] VirtualProtect failed (%lu); no divert\n", (unsigned long)GetLastError());
        return;
    }
    unsigned char jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};  // jmp [rip+0]; the pointer follows
    *(uint64_t *)(jmp + 6) = (uint64_t)(uintptr_t)time_update;
    memcpy(code, jmp, sizeof jmp);
    FlushInstructionCache(GetCurrentProcess(), code, sizeof jmp);
    VirtualProtect(code, 16, old, &old);
    LOG("[fps60-time] divert installed at %p (main+0x43ea30), EOWRECOMP_FPS=%d\n", f, fps_cfg());
#else
    (void)f;
    LOG("[fps60-time] no divert on this platform\n");
#endif
}

void fps60_time_install(void) {
    int fps = fps_cfg();
    if (fps <= 30) {
        LOG("[fps60-time] EOWRECOMP_FPS=%d: no divert (30 = original)\n", fps);
        return;
    }
    detour_install();
}
