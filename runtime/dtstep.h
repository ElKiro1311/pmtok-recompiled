// Helpers for the >60 FPS modes, where the frame dt (in units of 1/59.94 s, clock +0x10)
// is fractional (0.5 at 120, ~0.416 at 144, 0.25 at 240) instead of a whole number of
// steps (2.0 at 30, 1.0 at 60). Game loops that advance a float counter by 1.0 and do one
// fixed work unit per iteration ("dt -= 1; while (dt > 0)") ran ONE FULL unit per frame
// regardless of dt. Included from cpu.h; only patched code (tools/patches.py) uses it.
#pragma once
#ifndef DTSTEP_H
#define DTSTEP_H

#include <math.h>

// float load/store of a guest field (LD32/ST32 are the byte-wise views in cpu.h)
static inline float dt_fld(uint64_t a) { uint32_t u = (uint32_t)LD32(a); float f; memcpy(&f, &u, 4); return f; }
static inline void dt_fst(uint64_t a, float f) { uint32_t u; memcpy(&u, &f, 4); ST32(a, u); }

// What this frame is worth in units of 1/59.94 s (sys::Time, 2 at 30 FPS, 1 at 60, 0.5 at 120), and whether it is less than a
// frame of 30: at 30 FPS the patched code runs the original, slow motion (a clock whose dt is fractional) included.
static inline float dt_units(void) { uint64_t t = LD64(0x700184a020ull); return t ? dt_fld(t + 0x44) : 2.0f; }
static inline int dt_above30(void) { return dt_units() < 1.75f; }

// The game's Verlet-style vertical integrator, run by four copies of the same loop
// (the player object: 0x556144, and 0x51f3e0 / 0x5810a0 / 0x7b5ca0 in main 1.0.0). The original,
// per iteration: cnt += 1; if ((int)cnt & 1) { i2 += i3; i1 += i2; i0 += i1; }
// y_acc += i0 * esc; dt -= 1. Fields (object layout): +0x7f4 i0, +0x7f8 i1, +0x7fc i2,
// +0x800 i3, +0x804 cnt. With a fractional dt the original still did one FULL step per
// frame, so jumps flew at the wrong height and time (2.28 vs 3.75 height at 120 FPS,
// measured with the timing tool). Here cnt advances by the fraction d actually covered
// per frame: the integrator refresh happens once per step boundary (frac(cnt) ~ 0, parity
// of the 1-based step index, exactly the original's odd-(int)cnt test) and the motion is
// scaled by d, so N units of time always produce the trajectory of N original steps.
// Returns the per-call y accumulator the original leaves in s1.
static inline float dtstep_verlet(uint64_t obj, float *cnt, float dt, float esc) {
    float acc = 0.0f;
    while (dt > 0.0f) {
        int k = (int)*cnt;
        float f = *cnt - (float)k;
        if (f > 0.9999f) { *cnt = (float)(k + 1); f = 0.0f; k += 1; }  // snap up to the boundary (dt drift)
        else if (f < 1e-4f && f > 0.0f) { *cnt = (float)k; f = 0.0f; } // snap down
        if (f == 0.0f && ((k + 1) & 1)) {  // a step starts here (1-based index odd): refresh like the original
            float i2 = dt_fld(obj + 0x7fc) + dt_fld(obj + 0x800);
            dt_fst(obj + 0x7fc, i2);
            i2 += dt_fld(obj + 0x7f8);
            dt_fst(obj + 0x7f8, i2);
            i2 += dt_fld(obj + 0x7f4);
            dt_fst(obj + 0x7f4, i2);
        }
        float d = dt < 1.0f - f ? dt : 1.0f - f;
        acc += dt_fld(obj + 0x7f4) * esc * d;
        *cnt += d;
        dt -= d;
    }
    dt_fst(obj + 0x804, *cnt);
    return acc;
}

// Integer dt timers: how many WHOLE 1/59.94 s units passed this frame, for loops that do
// n = (int)dt fixed units per frame. At 30/60 FPS dt is whole (2.0/1.0) and the original
// conversion is exact; at >60 FPS dt is fractional and (int)dt is 0, which stalls the
// timer. The clocks (T = LD64(0x700184a020)) accumulate the frame's ticks in +0x30 and the
// running total in +0x28 (a 60 FPS frame is exactly 320320 ticks), so the fractional path
// derives the whole-unit count from the difference of the tick totals instead.
static inline uint32_t dtstep_whole(uint64_t clock, float dt) {
    if (dt == (float)(int)dt || !dt_above30())  // 30 / 60 FPS: the original conversion is already exact
        return (uint32_t)(int)dt;
    uint64_t acc = LD64(clock + 0x28), last = LD64(clock + 0x30);
    return (uint32_t)(acc / 320320u - (acc - last) / 320320u);
}

// Milliseconds of this frame for the scripts that add "(int)(dt * 16.6833)" every frame (33 at 30 FPS): above 30, 16.5 per unit from the ticks.
static inline uint32_t dtstep_ms(uint64_t clock, float ms) {
    if (!dt_above30()) return (uint32_t)(int)ms;
    uint64_t acc = LD64(clock + 0x28), last = LD64(clock + 0x30);
    return (uint32_t)((uint64_t)((double)acc * (16.5 / 320320.0)) - (uint64_t)((double)(acc - last) * (16.5 / 320320.0)));
}

// The same for the loops "while (dt > 0) { step; dt -= 1; }": the number of steps of this frame.
static inline float dtstep_loop(uint64_t clock, float dt) { return dt_above30() ? (float)dtstep_whole(clock, dt) : dt; }

#endif
