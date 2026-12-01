// Phase 2-B (60 FPS): script pacing. The script VM advances once per next_frame
// (main+0x5c5db0): at 60 FPS every wait lasts 16.7 ms instead of 33.4 and everything timed by
// script runs twice as fast.
//
// Gate (4th version): a GLOBAL 30 Hz PHASE, with no per-script state (there are many at once and the waiting functions do not block:
// they only mark the context and return). u = game time in units of 1/59.94 s, the sum of what every frame added (fps60_time.c): +1 a
// frame at 60, +0.5 at 120. The boundaries are the even units; a frame within half a frame of one counts as being on it.
//  - next_frame: FPS <= 30, or the boundary is the next frame -> the original. Otherwise the script stays suspended and calls it again
//    on the next frame, what the original does when the script's clock is stopped.
//  - wait_frame(n) and wait_msec(ms) take the frame's time off what is left of the wait, and end on the first frame that finds nothing
//    left. On the console that is a whole number of 1/30 s steps: wait_frame(1) lasts 2 frames of 1/60, wait_frame(15) lasts 16. With
//    more frames they would end on the odd ones, up to 1/60 s early every time. They end on a boundary: in between, the time goes on
//    being taken off and the script goes on waiting.
// So every script resumes together: exactly 30 Hz at any frame rate.
// (The 2nd version read u as a float at +0x18 of sys::Time, which is a 64-bit tick counter: fine for the first 50 s, when those bits
// are a tiny float; after that the scripts ran at double speed for about 45 s out of every 224. The 3rd version waited for the boundary
// by calling wait_frame, taken for wait_msec, with a number of milliseconds: harmless only because next_frame was asked again every
// frame.)
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "hle.h"
#include "rt.h"
#include "../settings.h"

extern double g_fps_units;  // fps60_time.c
extern float g_fps_w;

#define NEXT_FRAME 0x70005C5DB0ull   // natives of the script VM: void next_frame(),
#define WAIT_FRAME 0x70005C5F50ull   // void wait_frame(float frames) (of 1/60 s)
#define WAIT_MSEC  0x70005C6400ull   // and void wait_msec(float msec)
#define CURRENT_THREAD 0x7000987510ull  // nn::os::GetCurrentThread
#define MANAGER    0x7001841BA0ull   // -> as::Manager

// The running unit (as::Context): +0x18 the script context, whose +0x230 tells the VM what to do when the native returns (0: suspend and
// call it again, 1: done, 2: suspend and go on after it) and +0x234 whether this is the first call; +0x510 a value kept for the native
// between calls, of the type at +0x530 (3: float); +0x9b0 its clock.
#define CTX_RESUME 0x230
#define CTX_FIRST  0x234

static long n_call, n_chain, n_last_log;
static long hist[5];        // frames between two CONSECUTIVE next_frame calls OF THE SAME context
static uint64_t ult_ctx;
static double ult_u_ctx;
static long n_deltas;

// The manager keeps two running units: the thread that builds scripts in the background (+0x240, only while +0x252 is set) has its own
// at +0x228, everyone else +0x220 (as in next_frame itself).
static uint64_t running_unit(Cpu *c) {
    uint64_t mgr = LD64(MANAGER);
    if (!mgr) return 0;
    uint64_t unit = LD64(mgr + 0x220);
    if (LD8(mgr + 0x252)) {
        Cpu saved = *c;
        guest_call(c, CURRENT_THREAD);
        if (c->x[0] == LD64(mgr + 0x240)) unit = LD64(mgr + 0x228);
        *c = saved;
    }
    return unit;
}

// What a unit's clock advances this frame. A unit without a clock of its own goes by the second one of sys::Time.
static float unit_dt(uint64_t unit) {
    uint64_t clk = LD64(unit + 0x9b0), t = LD64(0x700184A020ull);
    return clk ? *(float *)(uintptr_t)(clk + 0x10) : t ? *(float *)(uintptr_t)(t + 0x68) : 0.0f;
}

static double frame_units(void) { return g_fps_w > 0.0f ? g_fps_w : 1.0; }

static double boundary(void) {  // the last one, counting the one this frame is on
    return 2.0 * floor((g_fps_units + 0.5 * frame_units()) / 2.0);
}

void (*g_script_point)(Cpu *c);  // (map_jump.c, only with the live control)
static void nf_gate(Cpu *c) {
    GuestFn orig = dispatch_lookup(NEXT_FRAME);
    if (!orig) return;
    if (g_script_point) g_script_point(c);
    n_call++;
    double u = g_fps_units;
    uint64_t unit = running_unit(c);
    if (unit == ult_ctx) {
        if (fps60_log_on()) {  // per-context histogram (only with EOWRECOMP_FPS60_LOG=1)
            float delta = (float)(u - ult_u_ctx);
            long b = delta > 2.5f ? 4 : (long)(delta + 0.5f);  // 0=same frame 1 2 3=4+
            hist[b > 4 ? 4 : (b < 0 ? 0 : b)]++;
            if (++n_deltas % 200 == 0)
                LOG("[fps60-scripts] hist/200: 0f=%ld 1f=%ld 2f=%ld 3+f=%ld (with-wait=%ld)\n",
                    hist[0], hist[1], hist[2], hist[4], n_chain);
        }
    } else {
        hist[0] = hist[1] = hist[2] = hist[3] = hist[4] = 0;  // new context: reset the run
        n_deltas = 0;
    }
    ult_ctx = unit;
    ult_u_ctx = u;

    uint64_t ctx = unit ? LD64(unit + 0x18) : 0;
    double left = boundary() + 2.0 - u;
    if (ctx && left > 1.25 * frame_units() && unit_dt(unit) > 0.0f) {  // (a stopped clock: the original does the same)
        n_chain++;
        ST32(ctx + CTX_RESUME, 0);
        if (fps60_log_on() && n_call - n_last_log >= 1800) {
            n_last_log = n_call;
            LOG("[fps60-scripts] next_frame: calls=%ld with-wait=%ld (u=%.2f)\n", n_call, n_chain, u);
        }
        return;
    }
    orig(c);
}

static void wait_gate(Cpu *c, uint64_t fn, float per_unit) {  // per_unit: what the wait counts in, per 1/60 s
    GuestFn orig = dispatch_lookup(fn);
    if (!orig) return;
    uint64_t unit = running_unit(c), ctx = unit ? LD64(unit + 0x18) : 0;
    if (ctx && LD8(ctx + CTX_FIRST)) {
        if (fps60_log_on()) LOG("[fps60-scripts] %s(%g) u=%.2f\n", fn == WAIT_FRAME ? "wait_frame" : "wait_msec", *(float *)&c->v[0], g_fps_units);
    } else if (ctx && LD32(unit + 0x530) == 3) {
        float *left = (float *)(uintptr_t)(unit + 0x510);
        if (g_fps_units - boundary() >= 0.5 * frame_units()) {
            *left -= unit_dt(unit) * per_unit;
            ST32(ctx + CTX_RESUME, 0);
            return;
        }
        if (*left > 0.0f && *left < 0.02f * per_unit) *left = 0.0f;  // fractional steps miss the whole one by a hair: not one more 1/30
    }
    orig(c);
}

static void wf_gate(Cpu *c) { wait_gate(c, WAIT_FRAME, 1.0f); }
static void wm_gate(Cpu *c) { wait_gate(c, WAIT_MSEC, *(float *)0x7000B00894ull); }  // (the constant wait_msec itself uses)

void fps60_scripts_install(void) {
    int fps = fps_cfg();
    if (fps <= 30) {
        LOG("[fps60-scripts] EOWRECOMP_FPS=%d: no script gate\n", fps);
        return;
    }
    if (!dispatch_lookup(NEXT_FRAME)) {
        LOG("[fps60-scripts] dispatch_lookup(main+0x5c5db0) empty; no gate\n");
        return;
    }
    hle_override(NEXT_FRAME, nf_gate, "next_frame_gate");
    hle_override(WAIT_FRAME, wf_gate, "wait_frame_gate");
    hle_override(WAIT_MSEC, wm_gate, "wait_msec_gate");
    LOG("[fps60-scripts] global 30 Hz phase installed on next_frame (main+0x5c5db0), wait_frame and wait_msec, FPS=%d\n", fps);
}
