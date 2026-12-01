// fix 30c: fibre self-test INSIDE the game (EOWRECOMP_FIBER_TEST=1), so as not to repeat 20 minutes of
// boot. Runs on the guest's main thread right before the game modules init (rtld_init_main), against the real
// SDK: registers a host function as guest code, builds a real nn::os fibre in guest memory (FiberType zeroed,
// 0x8000-byte stack), and SwitchToFiber's it 200 times. Each pass the body checks its sp sits in the fibre's own
// stack and that the x19-x28 / q8-q15 it wrote before the previous switch survived the frame save/restore, then
// SwitchToFiber(0)'s back. On the last pass it returns; the caller FinalizeFiber's the fibre.
#include <stdlib.h>
#include <string.h>

#include "../rt.h"

#define SYM_INIT "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi"
#define SYM_SWITCH "_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE"
#define SYM_FINAL "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE"

static uint64_t g_stack, g_stacksize;  // guest stack reserved for the fibre
static uint64_t a_switch;              // nn::os::SwitchToFiber (guest)
static int g_pass;                     // pass the body is on (1..g_total)
static int g_total;
static uint64_t g_x[9];                // x20..x28 written before the last switch (x19 is the SDK's)
static __uint128_t g_q[8];             // q8..q15 written before the last switch
static uint64_t g_thread_sp, g_body_sp;  // host stacks: the main thread's vs the fibre's

static void body(Cpu *c) {
    for (g_pass = 1;; g_pass++) {
        uint64_t sp = (uint64_t)(uintptr_t)__builtin_frame_address(0);  // host stack the body runs on
        if (g_pass == 1) {
            if (sp == g_thread_sp)
                FATAL("[fiber] self-test FAIL: the body runs on the thread's stack (%llx)\n",
                      (unsigned long long)sp);
            g_body_sp = sp;
        } else if (sp != g_body_sp)
            FATAL("[fiber] self-test FAIL: the body's stack changed from %llx to %llx (pass %d)\n",
                  (unsigned long long)g_body_sp, (unsigned long long)sp, g_pass);
        if (g_pass > 1) {  // what we wrote last pass must have survived the switch
            for (int r = 0; r < 9; r++)
                if (c->x[20 + r] != g_x[r])
                    FATAL("[fiber] self-test FAIL: x%d changed from %llx to %llx (pass %d)\n", 20 + r,
                          (unsigned long long)g_x[r], (unsigned long long)c->x[20 + r], g_pass);
            for (int r = 0; r < 8; r++)
                if (c->v[8 + r] != g_q[r]) FATAL("[fiber] self-test FAIL: q%d changed (pass %d)\n", 8 + r, g_pass);
        }
        for (int r = 0; r < 9; r++) {  // write the registers the next resume must find intact
            g_x[r] = 0xA000ull + (uint64_t)g_pass * 0x100 + r;
            c->x[20 + r] = g_x[r];
        }
        for (int r = 0; r < 8; r++) {
            g_q[r] = (((__uint128_t)(uint64_t)(0x4000ull + (uint64_t)g_pass)) << 64) |
                     (uint64_t)(0x3000ull + (uint64_t)g_pass * 0x100 + r);
            c->v[8 + r] = g_q[r];
        }
        if (g_pass < g_total) {
            c->x[0] = 0;  // nn::os::SwitchToFiber(NULL): hand control back to the main thread
            guest_call(c, a_switch);
        } else {
            return;  // the entry returns: the HLE hands control back and we FinalizeFiber from the thread
        }
    }
}

void fiber_autotest(Cpu *c) {
    g_total = 200;
    uint64_t a_init = loader_find_symbol(SYM_INIT), a_final = loader_find_symbol(SYM_FINAL);
    a_switch = loader_find_symbol(SYM_SWITCH);
    if (!a_init || !a_switch || !a_final)
        FATAL("[fiber] self-test: sdk symbols not found (init=%llx switch=%llx final=%llx)\n",
              (unsigned long long)a_init, (unsigned long long)a_switch, (unsigned long long)a_final);

    uint64_t fiber = (uint64_t)(uintptr_t)hle_alloc(0x1D0);  // zeroed FiberType, >= 16-byte aligned
    if (!fiber) FATAL("[fiber] self-test: no guest memory for the FiberType\n");
    uint64_t raw = (uint64_t)(uintptr_t)hle_alloc(0x8000 + 0x1000);
    if (!raw) FATAL("[fiber] self-test: no guest memory for the stack\n");
    g_stack = (raw + 0xFFF) & ~0xFFFull;
    g_stacksize = 0x8000;

    uint64_t body_addr = hle_register("fiber_test_body", body);
    if (!body_addr) FATAL("[fiber] self-test: could not register the body as guest code\n");
    g_thread_sp = (uint64_t)(uintptr_t)__builtin_frame_address(0);  // main thread's host stack, for the body to differ from
    LOG("[fiber] self-test: fiber=%llx stack=%llx body=%llx\n", (unsigned long long)fiber,
        (unsigned long long)g_stack, (unsigned long long)body_addr);

    // nn::os::InitializeFiber(fiber, entry, arg, stack, size, 0)
    c->x[0] = fiber; c->x[1] = body_addr; c->x[2] = 0; c->x[3] = g_stack; c->x[4] = g_stacksize; c->x[5] = 0;
    guest_call(c, a_init);

    for (int i = 0; i < g_total; i++) {
        c->x[0] = fiber;
        guest_call(c, a_switch);  // nn::os::SwitchToFiber(fiber)
    }

    c->x[0] = fiber;
    guest_call(c, a_final);  // nn::os::FinalizeFiber(fiber)
    if (g_pass != g_total) FATAL("[fiber] self-test FAIL: %d passes of %d\n", g_pass, g_total);
    LOG("[fiber] self-test OK (%d switches)\n", g_total);
}
