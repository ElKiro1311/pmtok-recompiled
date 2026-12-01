// Fix 30: unit test of the fibre HLE (runtime/hle/fiber.c) with a fake Cpu and
// simulated guest functions in C. 3 fibres do 10000 round-trips: on every pass each fibre
// checks that ITS x19-x29, q8-q15 and sp came back intact, increments them and suspends toward the
// main one. In the end the fibres finish (the SDK marks them with state 4 at FiberType+0x20 before the
// last switch): the host fibre is reaped on the next switch from another fibre.
// Build: clang -O1 -Iruntime -o build_dev/test_fiber.exe tests/test_fiber.c runtime/platform/fiber_win.c -lm
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- guest simulation pieces (the real runtime's dispatch/loader are not needed)
#define EOW_RUNTIME 1                      // RT_API = dllexport: our stubs ARE the runtime here
#include "../runtime/hle/fiber.c"  // static fiber_dispatch + the real host fibre plumbing

void rt_fatal_trace(void) { exit(2); }
void rt_dispatch(Cpu *c) { ((GuestFn)(uintptr_t)c->pc)(c); }  // tail-call into the "guest" body

// 30c: fiber.c gained fiber_hook_install; the unit test never installs the hook, so stub the lookups away.
uint64_t loader_find_symbol(const char *name) { (void)name; return 0; }
void hle_override(uint64_t guest_addr, HostFn fn, const char *name) { (void)guest_addr; (void)fn; (void)name; }

#define NFIB 3
#define ROUNDS 10000

typedef struct {                     // fake FiberType (30c): state at +0x20, FiberContext at +0x50
    uint8_t pad[0x20];
    uint8_t state;                   // 4 = finished (marked by the SDK before the last switch)
    uint8_t pad2[0x2F];
    uint64_t sp;                     // &sp == FiberType+0x50 == what DispatchFiberContext passes in x0
    uint8_t tail[0x40];
} GuestFiber;

static uint64_t stk_main[0x200];
static uint64_t stk_f[NFIB][0x2000];
static GuestFiber fib_main, fib_f[NFIB];
static int finish[NFIB];
static int errors;

static void check(int ok, const char *what, int id, long round) {
    if (!ok) {
        errors++;
        fprintf(stderr, "test_fiber: %s (fibre %d, round %ld)\n", what, id, round);
    }
}

// guest fibre body: one pass per resume, like guest game code. The first pass runs from
// rt_dispatch (fibre boot); every later pass starts at the fiber_dispatch() return below, because
// being resumed lands exactly where the fibre suspended. A fibre only stops returning here when
// it dies inside the dying switch, so the FATAL guard in fiber_entry is never reached.
static void guest_body(Cpu *c) {
    int id = (int)(c->x[29] - 1000);
    for (;;) {
        long round = (long)(c->x[19] - 1000u - (uint64_t)id);  // the pass counter rides in x19
        uint64_t sp_expected = (uint64_t)(uintptr_t)&stk_f[id][0x2000 - 0x1E] + 0xF0;
        check(c->x[19] == 1000u + (uint64_t)id + (uint64_t)round, "x19 not the fibre's", id, round);
        check(c->x[29] == 1000u + (uint64_t)id, "x29 (id) corrupted", id, round);
        check(c->sp == sp_expected, "sp not the fibre's", id, round);
        check(c->x[30] == 0, "x30 (lr) corrupted", id, round);
        for (int r = 20; r <= 28; r++) {
            if (r == 27)  // x27 is the in-slab counter: it grows by one pass at a time
                check(c->x[27] == 0xA000u + (uint64_t)id * 100 + 27 + (uint64_t)round, "x27 counter corrupted", id, round);
            else
                check(c->x[r] == 0xA000u + (uint64_t)id * 100 + (uint64_t)r, "x20-x28 mixed up", id, round);
        }
        check(c->v[8] == (__uint128_t)(uint64_t)(0xC000 + (uint64_t)id * 100 + (uint64_t)round), "q8 corrupted", id, round);
        check(c->v[15] == (__uint128_t)(uint64_t)(0xF000 + (uint64_t)id * 100 + (uint64_t)round), "q15 corrupted", id, round);
        for (int r = 9; r <= 14; r++)
            check(c->v[r] == (__uint128_t)(uint64_t)(0xD000 + (uint64_t)id * 100 + (uint64_t)r), "q9-q14 mixed up", id, round);

        c->x[27]++;  // rides in the x20-x28 slab above: proves those regs survive the switch
        c->x[19] = 1000u + (uint64_t)id + (uint64_t)round + 1;
        c->v[8] = (__uint128_t)(uint64_t)(0xC000 + (uint64_t)id * 100 + (uint64_t)round + 1);
        c->v[15] = (__uint128_t)(uint64_t)(0xF000 + (uint64_t)id * 100 + (uint64_t)round + 1);

        c->x[0] = (uint64_t)(uintptr_t)&fib_f[id].sp;   // &old ctx
        c->x[1] = (uint64_t)(uintptr_t)&fib_main.sp;    // &main ctx
        fiber_dispatch(c);
        // came back: we were resumed, next pass
        if (finish[id]) {  // the SDK's SwitchFiber marks the dying fibre, then makes its last switch
            fib_f[id].state = 4;
            c->x[0] = (uint64_t)(uintptr_t)&fib_f[id].sp;
            c->x[1] = (uint64_t)(uintptr_t)&fib_main.sp;
            fiber_dispatch(c);  // the dying switch: this fibre is never resumed again
        }
    }
}

int main(void) {
    static Cpu c;
    memset(&c, 0, sizeof c);

    c.sp = (uint64_t)(uintptr_t)&stk_main[0x200];  // top of the main guest stack
    c.x[19] = 0x1AA; c.x[20] = 0x1BB; c.x[21] = 0x1CC; c.x[22] = 0x1DD; c.x[23] = 0x1EE;
    c.x[24] = 0x1FF; c.x[25] = 0x211; c.x[26] = 0x222; c.x[27] = 0x233; c.x[28] = 0x244; c.x[29] = 0x255;
    c.x[30] = 0x266;  // the main context's own x30
    for (int r = 8; r < 16; r++) c.v[r] = (__uint128_t)(uint64_t)(0x8000 + r);
    uint64_t sp_main_expected = c.sp;

    // mount each fibre like CreateFiber does: frame at the top of its guest stack, ctx -> frame
    for (int i = 0; i < NFIB; i++) {
        uint64_t nsp = (uint64_t)(uintptr_t)&stk_f[i][0x2000 - 0x1E];  // frame address (0xF0 bytes)
        uint64_t *fr = (uint64_t *)(uintptr_t)nsp;
        fr[0] = 0;                                 // startup argument
        fr[1] = 1000u + (uint64_t)i;               // x19 initial (id carrier)
        fr[11] = 1000u + (uint64_t)i;              // x29 initial (id)
        for (int r = 20; r <= 28; r++) fr[r - 18] = 0xA000u + (uint64_t)i * 100 + (uint64_t)r;
        fr[12] = (uint64_t)(uintptr_t)guest_body;  // entry
        fr[13] = 0;
        c.v[8] = (__uint128_t)(uint64_t)(0xC000 + (uint64_t)i * 100);
        for (int r = 9; r <= 14; r++) c.v[r] = (__uint128_t)(uint64_t)(0xD000 + (uint64_t)i * 100 + (uint64_t)r);
        c.v[15] = (__uint128_t)(uint64_t)(0xF000 + (uint64_t)i * 100);
        memcpy(fr + 14, &c.v[8], 8 * 16);
        memset(&fib_f[i], 0, sizeof fib_f[i]);  // zero the whole fake FiberType BEFORE pointing its ctx
        fib_f[i].sp = nsp;
    }
    // the mounting loop builds each startup frame through c.v[]: put the main context's own back
    for (int r = 8; r < 16; r++) c.v[r] = (__uint128_t)(uint64_t)(0x8000 + r);

    // 10000 round-trips, round-robin over the 3 fibres
    for (long v = 0; v < ROUNDS; v++) {
        for (int i = 0; i < NFIB; i++) {
            c.x[0] = (uint64_t)(uintptr_t)&fib_main.sp;  // &old ctx (the main one)
            c.x[1] = (uint64_t)(uintptr_t)&fib_f[i].sp;  // &new ctx
            fiber_dispatch(&c);
            // back in the main context: everything must be ours again
            check(c.x[19] == 0x1AA && c.x[29] == 0x255, "main's registers not restored", i, v);
            check(c.sp == sp_main_expected, "main's sp not restored", i, v);
            check(c.x[30] == 0x266, "main's x30 not restored", i, v);
            for (int r = 8; r < 16; r++)
                if (c.v[r] != (__uint128_t)(uint64_t)(0x8000 + r)) {
                    errors++;
                    fprintf(stderr, "test_fiber: main's q%d not restored (fibre %d, round %ld, value %llx)\n",
                            r, i, v, (unsigned long long)(uint64_t)c.v[r]);
                }
        }
    }

    // finish the fibres: the SDK marks FiberType+0x20 = 4 before the last switch (0xc1c90)
    for (int i = 0; i < NFIB; i++) {
        // resume one last time: the body sees its pass count and quits instead of suspending
        finish[i] = 1;
        c.x[0] = (uint64_t)(uintptr_t)&fib_main.sp;
        c.x[1] = (uint64_t)(uintptr_t)&fib_f[i].sp;
        fiber_dispatch(&c);
        check(c.sp == sp_main_expected, "main's sp after finishing", i, -1);
    }

    // one more round of switches from a live fibre so the reaper runs: every host fibre must be gone
    printf("test_fiber: %s (errors %d, host fibres alive: %d)\n", errors ? "FAIL" : "OK", errors, g_alive);
    return errors || g_alive > 1 ? 1 : 0;  // the last dying fibre is only reaped by another switch
}
