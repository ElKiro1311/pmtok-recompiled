// Guest fibres on unix hosts (linux/macos/android, runtime/platform.h): ucontext with a dedicated stack,
// 16 MB reserved / 256 KB committed, mirroring the Windows CreateFiberEx sizes.
#include <pthread.h>
#include <sys/mman.h>
#include <ucontext.h>

#include "platform.h"

struct PlatFiber {
    ucontext_t uc;
    void *stk;
    size_t stksz;
};

static __thread PlatFiber t_root;   // the thread's own fibre, filled by the first convert
static __thread PlatFiber *t_cur;   // the fibre running now
static __thread bool t_converted;
static __thread PlatFiber *t_caller;  // the fibre that last switched into the running one

void plat_fiber_convert_thread(void) {
    if (!t_converted) {
        memset(&t_root, 0, sizeof t_root);
        getcontext(&t_root.uc);  // filled in by swapcontext when this fibre first switches away
        t_cur = &t_root;
        t_converted = true;
    }
}

PlatFiber *plat_fiber_current(void) { return t_cur; }

PlatFiber *plat_fiber_new(void (*entry)(void)) {
    PlatFiber *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->stksz = 0x1000000;
    f->stk = mmap(NULL, f->stksz, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (f->stk == MAP_FAILED) { free(f); return NULL; }
    if (mmap(f->stk, 0x40000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) {
        munmap(f->stk, f->stksz);
        free(f);
        return NULL;
    }
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = f->stk;
    f->uc.uc_stack.ss_size = f->stksz;
    f->uc.uc_link = NULL;
    makecontext(&f->uc, (void (*)(void))entry, 0);
    return f;
}

void plat_fiber_switch(PlatFiber *to) {
    PlatFiber *from = t_cur;
    t_caller = from;
    t_cur = to;
    swapcontext(&from->uc, &to->uc);
    t_cur = from;  // swapcontext came back into `from`
}

PlatFiber *plat_fiber_caller(void) { return t_caller; }

void plat_fiber_delete(PlatFiber *f) {
    munmap(f->stk, f->stksz);
    free(f);
}
