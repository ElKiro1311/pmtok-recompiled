// Guest fibres on Windows (runtime/platform.h): ConvertThreadToFiberEx / CreateFiberEx / SwitchToFiber,
// always with FIBER_FLAG_FLOAT_SWITCH so the x87/SSE state travels with the fibre.
//
// Fibre identity is OURS, never GetCurrentFiber(): the fibres of one thread share the TEB, so GetCurrentFiber
// cannot identify a created fibre, and a thread that has not been converted yet has no fibre at all. We track
// the running handle in TLS: set when the thread converts, and overwritten by every switch (the switcher
// records who it suspends and who resumes).
#include <windows.h>

#include "platform.h"

struct PlatFiber { void *f; };

static __thread void *t_running;    // the running fibre's OS handle (ConvertThreadToFiberEx/CreateFiberEx's)
static __thread void *t_caller;     // the fibre handle that last switched into the running one
static __thread PlatFiber t_rootw;  // stable wrapper for the thread's root fibre (what current() returns)

void plat_fiber_convert_thread(void) {
    if (!t_running) t_running = ConvertThreadToFiberEx(NULL, FIBER_FLAG_FLOAT_SWITCH);
}

PlatFiber *plat_fiber_current(void) {
    if (!t_running) return NULL;  // not a fibre yet (nothing called convert on this thread)
    t_rootw.f = t_running;        // only the root is ever returned: created fibres carry their own wrapper
    return &t_rootw;
}

PlatFiber *plat_fiber_new(void (*entry)(void)) {
    PlatFiber *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    // 256 KB committed, 16 MB reserved: guest fibre stacks alias the game's own memory, whose guard
    // behaviour the SDK does not rely on; the host stack just has to be big enough for deep C frames.
    // CreateFiberEx's handle is opaque, so it goes inside a wrapper, never cast to one.
    w->f = CreateFiberEx(0x40000, 0x1000000, FIBER_FLAG_FLOAT_SWITCH, (LPFIBER_START_ROUTINE)entry, NULL);
    if (!w->f) {
        free(w);
        return NULL;
    }
    return w;
}

void plat_fiber_switch(PlatFiber *to) {
    t_caller = t_running;  // who we suspend: a resumed fibre hands control back to it
    t_running = to->f;     // the switch makes this one run; the resumed fibre already knows its own wrapper
    SwitchToFiber(to->f);
}

PlatFiber *plat_fiber_caller(void) {
    static __thread PlatFiber w;  // (on the resumed fibre's own stack: alive until it switches away)
    w.f = t_caller;
    return &w;
}

void plat_fiber_delete(PlatFiber *f) {
    DeleteFiber(f->f);
    free(f);
}
