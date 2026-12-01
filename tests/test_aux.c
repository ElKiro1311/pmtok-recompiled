// Unit test of the AUX ring (runtime/services/audren_aux.c): build and run on its own.
//   PATH="/c/msys64/ucrt64/bin:$PATH" gcc -Iruntime/services -o build/tmp/test_aux tests/test_aux.c runtime/services/audren_aux.c && ./build/tmp/test_aux
// The test's CPU side is the game SDK's own (ReadAuxBuffer / WriteAuxBuffer, sdk+0x148f10 and 0x1490d0), copied verbatim.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audren_aux.h"

typedef struct { AuxSide cpu; char r0[0x30]; AuxSide dsp; char r1[0x30]; int32_t buf[8640]; } Ring;

static uint32_t cpu_read(Ring *a, uint32_t cm, int32_t *dst, uint32_t n) {
    uint32_t w = a->dsp.write_offset, r = a->cpu.read_offset;
    a->cpu.write_offset = w;
    uint32_t avail = (w < r ? cm : 0) - r + w;
    if (n > avail) n = avail;
    for (uint32_t k = 0; k < n; k++) dst[k] = a->buf[(r + k) % cm];
    a->cpu.read_offset = (r + n) % cm;
    return n;
}
static uint32_t cpu_write(Ring *a, uint32_t cm, const int32_t *src, uint32_t n) {
    uint32_t w = a->cpu.write_offset, r = a->dsp.read_offset;
    a->cpu.read_offset = r;
    uint32_t freeb = (r > w ? 0 : cm) + r - w;
    if (n > freeb) n = freeb;
    for (uint32_t k = 0; k < n; k++) a->buf[(w + k) % cm] = src[k];
    a->cpu.write_offset = (w + n) % cm;
    return n;
}

static Ring env, ret;
static float in[6][240], out[6][240];
static const float *inp[6];
static float *outp[6];

int main(void) {
    for (int c = 0; c < 6; c++) { inp[c] = in[c]; outp[c] = out[c]; }
    // 1) the CPU processes every frame (here: a copy). After one turn of the ring (6 blocks) the output is the
    //    input from 6 frames ago, and so on for 500 frames (many turns), without losing any.
    int good = 0;
    for (int f = 0; f < 500; f++) {
        for (int c = 0; c < 6; c++) for (int k = 0; k < 240; k++) in[c][k] = (float)((f * 37 + c * 11 + k) % 1000) * 16.0f;
        assert(aux_process(240, 6, 8640, &env.dsp, env.buf, inp, &ret.dsp, ret.buf, outp) == 0);
        if (f >= 6)
            for (int c = 0; c < 6; c++) for (int k = 0; k < 240; k++) {
                float expected = (float)(((f - 6) * 37 + c * 11 + k) % 1000) * 16.0f;
                assert(out[c][k] == expected);
                good++;
            }
        static int32_t t[8640];
        uint32_t n = cpu_read(&env, 8640, t, 1440);
        assert(n == 1440);
        assert(cpu_write(&ret, 8640, t, n) == 1440);
    }
    assert(good == 494 * 1440);
    // 2) the CPU falls 3 frames behind and then catches up: nothing is lost (the margin is 6)
    static int32_t t2[8640];
    for (int f = 0; f < 3; f++) assert(aux_process(240, 6, 8640, &env.dsp, env.buf, inp, &ret.dsp, ret.buf, outp) == 0);
    uint32_t n = cpu_read(&env, 8640, t2, 8640);
    assert(n == 3 * 1440);
    assert(cpu_write(&ret, 8640, t2, n) == n);
    // 3) input and output in the same buffer (the game uses it that way): written first, read afterwards
    float *same[6];
    for (int c = 0; c < 6; c++) { same[c] = in[c]; for (int k = 0; k < 240; k++) in[c][k] = 8192.4f; }
    uint32_t w = env.dsp.write_offset;
    assert(aux_process(240, 6, 8640, &env.dsp, env.buf, inp, &ret.dsp, ret.buf, same) == 0);
    assert(env.buf[w] == 8192 && env.buf[(w + 1439) % 8640] == 8192);
    // 4) small ring and errors
    static Ring e2, r2;
    assert(aux_process(240, 4, 5760, &e2.dsp, e2.buf, inp, &r2.dsp, r2.buf, outp) == 0 && e2.dsp.write_offset == 960);
    assert(aux_process(240, 6, 1000, &e2.dsp, e2.buf, inp, &r2.dsp, r2.buf, outp) == -2);
    assert(aux_process(240, 6, 8640, NULL, e2.buf, inp, &r2.dsp, r2.buf, outp) == -1);
    // 5) reset
    aux_reset(&env.dsp, &ret.dsp);
    assert(!env.dsp.write_offset && !ret.dsp.read_offset);
    printf("test_aux: OK\n");
    return 0;
}
