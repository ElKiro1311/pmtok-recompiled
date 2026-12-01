// HLE of nn::os fibres (fix 30). The SDK's DispatchFiberContext saves the guest registers into a
// 0xF0-byte frame on the guest stack, points the old context at it, and does a bare `ret` into the other
// context's x30 — in this runtime that `ret` returns into the wrong C caller (exception c0000005 accessing
// 0 when W1C1_LostForest loads, f_700a0c1d10 = nn::os::SwitchToFiber). We keep the frame exactly like the
// SDK's (game code and FinalizeFiber read it) but do the switch with host fibres: the guest Cpu state is
// what crosses the switch, the host stack follows the fibre. Only DispatchFiberContext is HLE'd:
// InitializeFiber / CreateFiber / FinalizeFiber stay in the guest SDK (they only build FiberContextForHorizon
// and the startup frame; the stack alias's svcMapMemory already works).
//
// Frame layout (guest stack, 0xF0 bytes, what the SDK would have written):
//   +0x00 x0  (startup argument; 0 when saving)    +0x60 x30 (return address, or the new fibre's entry)
//   +0x08 x19  +0x10 x20,x21  +0x20 x22,x23  +0x30 x24,x25  +0x40 x26,x27  +0x50 x28,x29
//   +0x68 0    +0x70 q8,q9  +0x90 q10,q11  +0xB0 q12,q13  +0xD0 q14,q15
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../rt.h"

#define FIBER_FRAME 0xF0u
#define FIBER_STATE_FINISHED 4

typedef struct { uint64_t sp; PlatFiber *fiber; Cpu *cpu; } FibMap;  // suspended fibres, key = frame sp
static FibMap *g_map;
static int g_nmap, g_cap;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;  // g_map, g_dead, g_alive (several guest threads)

// Finished fibres (30c): the SDK marks them with the BYTE at FiberType+0x20 = 4. DispatchFiberContext receives
// x0 = &the old context, which lives INSIDE its FiberType at +0x50, so the state byte is at x0 - 0x30.
//
// Hooking (30c): the sdk module DEFINES DispatchFiberContext and calls it through its own PLT, so loader.c's
// resolve() returns the guest definition before ever consulting HLE_FUNC. The hook is installed by address after
// loader_load (fiber_hook_install, called from boot()); dispatch_slow checks overrides by address first.

static FibMap *map_find_locked(uint64_t sp) {
    for (int i = 0; i < g_nmap; i++)
        if (g_map[i].sp == sp) return &g_map[i];
    return NULL;
}

static void map_set(uint64_t sp, PlatFiber *f, Cpu *cpu) {
    pthread_mutex_lock(&g_lock);
    if (g_nmap == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 16;
        g_map = realloc(g_map, (size_t)g_cap * sizeof *g_map);
    }
    g_map[g_nmap++] = (FibMap){sp, f, cpu};
    pthread_mutex_unlock(&g_lock);
}

// find + remove, atomically (the entry must not come back from a second resume)
static bool map_take(uint64_t sp, FibMap *out) {
    pthread_mutex_lock(&g_lock);
    FibMap *m = map_find_locked(sp);
    if (m) {
        *out = *m;
        *m = g_map[--g_nmap];
    }
    pthread_mutex_unlock(&g_lock);
    return m != NULL;
}

static void map_drop_all(uint64_t sp) {
    pthread_mutex_lock(&g_lock);
    FibMap *m;
    while ((m = map_find_locked(sp))) *m = g_map[--g_nmap];
    pthread_mutex_unlock(&g_lock);
}

// finished fibres (the SDK set the state byte to 4 before their last switch): DeleteFiber from another fibre
#define MAX_DEAD 128
static PlatFiber *g_dead[MAX_DEAD];
static int g_ndead;
static int g_alive;  // host fibres created and not yet deleted (leak watch)
static __thread PlatFiber *t_cur_fiber;  // the host fibre running now, PER GUEST THREAD (30c)
static atomic_int g_first_switch;        // one log line the first time a fibre actually switches

static void reap_dead(void) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_ndead;) {
        if (g_dead[i] != t_cur_fiber) {
            plat_fiber_delete(g_dead[i]);
            g_alive--;
            g_dead[i] = g_dead[--g_ndead];
            LOG("[fiber] fibre reaped, alive %d\n", g_alive);
        } else
            i++;
    }
    pthread_mutex_unlock(&g_lock);
}

static void save_frame(Cpu *c, uint64_t sp) {
    uint64_t *fr = (uint64_t *)(uintptr_t)sp;
    fr[0] = 0;  // x0 slot: startup argument, 0 when saving
    fr[1] = c->x[19]; fr[2] = c->x[20]; fr[3] = c->x[21]; fr[4] = c->x[22]; fr[5] = c->x[23];
    fr[6] = c->x[24]; fr[7] = c->x[25]; fr[8] = c->x[26]; fr[9] = c->x[27]; fr[10] = c->x[28];
    fr[11] = c->x[29]; fr[12] = c->x[30]; fr[13] = 0;
    memcpy(fr + 14, &c->v[8], 8 * 16);  // q8..q15
}

static void restore_frame(Cpu *c, uint64_t sp) {
    uint64_t *fr = (uint64_t *)(uintptr_t)sp;
    c->x[0] = fr[0];
    c->x[19] = fr[1]; c->x[20] = fr[2]; c->x[21] = fr[3]; c->x[22] = fr[4]; c->x[23] = fr[5];
    c->x[24] = fr[6]; c->x[25] = fr[7]; c->x[26] = fr[8]; c->x[27] = fr[9]; c->x[28] = fr[10];
    c->x[29] = fr[11]; c->x[30] = fr[12];
    memcpy(&c->v[8], fr + 14, 8 * 16);
    c->sp = sp + FIBER_FRAME;
}

// boot params for the fibre we are about to run (TLS: same thread, read once at the top of the entry)
static __thread struct { Cpu *c; uint64_t nsp; } t_boot;

static void fiber_entry(void) {
    Cpu *c = t_boot.c;
    uint64_t nsp = t_boot.nsp;
    uint64_t *fr = (uint64_t *)(uintptr_t)nsp;
    c->x[0] = fr[0];
    c->x[19] = fr[1]; c->x[20] = fr[2]; c->x[21] = fr[3]; c->x[22] = fr[4]; c->x[23] = fr[5];
    c->x[24] = fr[6]; c->x[25] = fr[7]; c->x[26] = fr[8]; c->x[27] = fr[9]; c->x[28] = fr[10];
    c->x[29] = fr[11];
    memcpy(&c->v[8], fr + 14, 8 * 16);
    c->sp = nsp + FIBER_FRAME;
    c->x[30] = 0;
    c->pc = fr[12];  // the fibre's entry point the SDK wrote into the frame
    rt_dispatch(c);
    // The guest entry RETURNED (30c: only a host entry can — guest code falls into the SDK's own epilogue
    // instead): FinalizeFiber stays with the caller, we just hand control back to whoever switched to us.
    LOG("[fiber] fibre entry returned; handing control back to the thread\n");
    fflush(stdout);
    plat_fiber_switch(plat_fiber_caller());
    FATAL("[fiber] could not hand control back to the thread from the finished fibre\n");
}

// x0 = &old FiberContextForHorizon, x1 = &new one
HLE_FUNC("_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_", fiber_dispatch) {
    uint64_t old_ctx = c->x[0], new_ctx = c->x[1];
    plat_fiber_convert_thread();  // 1. first Dispatch on this thread: the thread itself becomes a fibre
    if (!t_cur_fiber) t_cur_fiber = plat_fiber_current();

    uint64_t sp = c->sp - FIBER_FRAME;  // 2. save the old context into the frame, like the SDK
    save_frame(c, sp);
    *(uint64_t *)(uintptr_t)old_ctx = sp;

    FibMap mine;
    map_take(sp, &mine);  // stale table entry from the resume that brought us here

    // 6. SDK marked this fibre finished: the BYTE at FiberType+0x20 (= old_ctx - 0x30, 30c)
    if (*(uint8_t *)(uintptr_t)(old_ctx - 0x30) == FIBER_STATE_FINISHED) {
        pthread_mutex_lock(&g_lock);
        if (g_ndead < MAX_DEAD) g_dead[g_ndead++] = t_cur_fiber;
        pthread_mutex_unlock(&g_lock);
        map_drop_all(sp);  // its frame must not come back from the table
    } else {
        map_set(sp, t_cur_fiber, c);
    }
    reap_dead();

    if (!atomic_exchange(&g_first_switch, 1)) LOG("[fiber] first fibre switch\n");

    uint64_t nsp = *(uint64_t *)(uintptr_t)new_ctx;  // 3. the other context's frame
    FibMap m;
    PlatFiber *self = t_cur_fiber;
    if (map_take(nsp, &m)) {
        if (m.cpu != c)  // 5. resuming on another guest thread is not supported
            FATAL("[fiber] fibre %p resumed on another thread (saved cpu %p, current %p)\n", (void *)m.fiber,
                  (void *)m.cpu, (void *)c);
        uint64_t own = sp;  // per-fibre: our frame when the switch brings us back
        t_cur_fiber = m.fiber;
        plat_fiber_switch(m.fiber);
        t_cur_fiber = self;     // came back to us
        restore_frame(c, own);  // 4. resumed: put our frame back into the Cpu, return to the C caller
        return;
    }

    t_boot.c = c;
    t_boot.nsp = nsp;
    PlatFiber *f = plat_fiber_new(fiber_entry);
    if (!f) FATAL("[fiber] could not create the guest fibre\n");
    pthread_mutex_lock(&g_lock);
    g_alive++;
    pthread_mutex_unlock(&g_lock);
    t_cur_fiber = f;
    plat_fiber_switch(f);
    t_cur_fiber = self;
    restore_frame(c, sp);
}

void fiber_hook_install(void) {
    uint64_t a = loader_find_symbol("_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_");
    if (a) {
        hle_override(a, fiber_dispatch, "DispatchFiberContext");
        LOG("[fiber] hook at %llx\n", (unsigned long long)a);
    } else {
        FATAL("[fiber] DispatchFiberContext not found in the sdk\n");
    }
}

RT_ON_RESET(fiber_reset) {
    free(g_map);
    g_map = NULL;
    g_nmap = g_cap = 0;
    g_ndead = 0;  // fibres of dead guest threads leak with them (DeleteFiber is per-thread only)
    t_cur_fiber = NULL;
    atomic_store(&g_first_switch, 0);
}
