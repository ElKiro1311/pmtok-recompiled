// A small Horizon kernel: handles, threads, synchronization, memory, and the SVC dispatcher.
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "hle.h"
#include "kernel.h"

// ------------------------------------------------------------------ results
#undef R_OK
#define R_OK 0
#define R_TIMEOUT 0xEA01
#define R_CANCELLED 0xEC01
#define R_INVALID_HANDLE 0xE401
#define R_INVALID_STATE 0xFA01
#define R_INVALID_ADDRESS 0xCC01
#define R_INVALID_SIZE 0xCA01
#define R_INVALID_MEMORY_REGION 0xD401
#define R_NOT_FOUND 0xF201
#define R_INVALID_ENUM 0xF001
#define R_OUT_OF_RESOURCE 0xD001

#define PSEUDO_THREAD 0xFFFF8000u
#define PSEUDO_PROCESS 0xFFFF8001u
#define WAITERS_BIT 0x40000000u

pthread_mutex_t g_klock = PTHREAD_MUTEX_INITIALIZER;
static __thread KThread *t_cur;

// ------------------------------------------------------------------ handle table
#define MAX_HANDLES 4096
static KObject *handles[MAX_HANDLES];

static uint32_t handle_alloc(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            return 0x100 + i;
        }
    }
    FATAL("out of handles\n");
}

KObject *handle_get(uint32_t h) {
    if (h == PSEUDO_THREAD) return &t_cur->obj;
    if (h < 0x101 || h >= 0x100 + MAX_HANDLES) return NULL;
    return handles[h - 0x100];
}

uint32_t kernel_new_handle(KObject *o) {
    pthread_mutex_lock(&g_klock);
    uint32_t h = handle_alloc(o);
    pthread_mutex_unlock(&g_klock);
    return h;
}

static void thread_reap(KThread *t);
// Close a handle and return the object whose LAST reference just went away, for the caller to free outside
// g_klock (a service's teardown joins its threads, and those lock the kernel to signal events). Before this the
// slot came back and the object stayed: every KEvent, every session and every service the guest closed was left
// behind for the whole session (row 2 of docs/LONG_SESSIONS.md: ~0.5-1.5 KB per closed object).
static KObject *handle_close(uint32_t h) {
    KObject *o = handle_get(h);
    if (!o || h == PSEUDO_THREAD) return NULL;
    handles[h - 0x100] = NULL;
    if (--o->refs > 0) return NULL;  // (another handle, or the runtime, still holds it)
    if (o->type == KOBJ_THREAD) {    // (its own thread runs on it: freed only once the thread has ended)
        if (((KThread *)o)->finished) thread_reap((KThread *)o);
        return NULL;
    }
    return o;
}

// The last reference of a kernel object is gone, g_klock NOT held: free what it owns and then itself.
void kernel_object_free(KObject *o) {
    if (!o) return;
    if (o->destruct) o->destruct(o);
    else free(o);
}

// Threads blocked in WaitSynchronization; object signals wake only these (caller holds g_klock).
static KThread *g_syncwaiters;

static void wake(KThread *t) { pthread_cond_signal(&t->cond); }

void kernel_signal(KObject *o) {
    // caller holds g_klock
    o->signaled = true;
    for (KThread *t = g_syncwaiters; t; t = t->snext) wake(t);
}

// ------------------------------------------------------------------ time

uint64_t rt_ticks(void) {
    // 19.2 MHz system tick
    uint64_t ns = plat_now_ns();
    static double scale = -1;
    if (scale < 0) scale = getenv("EOWRECOMP_TICK_SCALE") ? atof(getenv("EOWRECOMP_TICK_SCALE")) : 1.0;
    if (scale != 1.0) ns = (uint64_t)(ns * scale);
    return (uint64_t)((__uint128_t)ns * 192 / 10000);
}

static void deadline(struct timespec *ts, int64_t timeout_ns) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += timeout_ns / 1000000000;
    ts->tv_nsec += timeout_ns % 1000000000;
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}

// Sleep on the current thread's condition. Returns false on timeout. Caller holds g_klock.
static pthread_cond_t g_nothread_cond = PTHREAD_COND_INITIALIZER;
// Time this thread spent blocked in the kernel (waits, sleeps): idle, not work. Frame pacing (exec.c vk_pace_frame)
// takes the presenting thread's: a frame's busy time is its period minus this.
__thread uint64_t g_blocked_ns;

static bool kwait(int64_t timeout_ns, const struct timespec *ts) {
    pthread_cond_t *cv = t_cur ? &t_cur->cond : &g_nothread_cond;
    uint64_t t0 = plat_now_ns();
    bool r = true;
    if (timeout_ns < 0) pthread_cond_wait(cv, &g_klock);
    else r = pthread_cond_timedwait(cv, &g_klock, ts) == 0;
    g_blocked_ns += plat_now_ns() - t0;
    return r;
}

// ------------------------------------------------------------------ memory map
typedef struct { uint64_t addr, size; uint32_t type, perm; } Region;
static Region regions[1024];
static int nregions;
static pthread_mutex_t regions_lock = PTHREAD_MUTEX_INITIALIZER;  // (threads map and unmap their stacks at the same time)
static uint64_t heap_size;

static uint64_t tls_next = TLS_BASE;
uint64_t kernel_heap_size(void) { return heap_size; }  // bytes from HEAP_BASE set by SetHeapSize

// Guest physical memory: alias-region pages mapped with svc MapPhysicalMemory, one bit per
// 4 KiB page (2 MiB of map for 64 GiB). As on the console, MapPhysicalMemory only maps (and
// zeroes) the pages of the range that were NOT already mapped: the VAMM/TlsHeap re-maps ranges that overlap
// pages with data already written (a dump showed 2c(605a080000, 80000, RW) and then
// 2c(605a080000, 100000, R)); zeroing the whole range overwrote what was already there. UnmapPhysicalMemory clears
// them and, when mapped again, the memset leaves the pages at zero as on the console. The counter goes into
// GetInfo 7/22 (on the console what is mapped counts as used memory). Same design as the one tested in
// smrpg-recomp (runtime/kernel.c: phys_update).
static uint64_t phys_mapped;  // (use __atomic_*)
void backend_guest_map(uint64_t addr, uint64_t size);  // (renderer: runtime/nvn/vulkan/exec.c)

uint64_t kernel_phys_mapped(void) {  // [mem] line: guest physical reservations in chunks
    return __atomic_load_n(&phys_mapped, __ATOMIC_RELAXED);
}

static uint64_t *phys_bits;
static pthread_mutex_t phys_lock = PTHREAD_MUTEX_INITIALIZER;
#define PHYS_PAGES (ALIAS_SIZE >> 12)
static bool phys_test(uint64_t pg) { return phys_bits[pg >> 6] >> (pg & 63) & 1; }

// Maps (map) or unmaps [a, a+n), already validated inside the alias region. Returns the bytes whose state changed.
static uint64_t phys_update(uint64_t a, uint64_t n, bool map) {
    pthread_mutex_lock(&phys_lock);
    if (!phys_bits && !(phys_bits = calloc(PHYS_PAGES / 64 + 1, 8))) FATAL("no memory for the physical page map\n");
    uint64_t changed = 0, pg = (a - ALIAS_BASE) >> 12, end = (a + n - ALIAS_BASE) >> 12;
    while (pg < end) {
        if (phys_test(pg) == map) { pg++; continue; }
        uint64_t run = pg;  // the consecutive pages that change, in one go
        while (run < end && phys_test(run) != map) {
            if (map) phys_bits[run >> 6] |= 1ull << (run & 63);
            else phys_bits[run >> 6] &= ~(1ull << (run & 63));
            run++;
        }
        uint64_t ra = ALIAS_BASE + (pg << 12), rn = (run - pg) << 12;
        if (getenv("EOWRECOMP_LOG_PHYS")) LOG("[phys] %s %llx+%llx\n", map ? "map" : "unmap", (unsigned long long)ra, (unsigned long long)rn);
        if (map) {
            plat_commit(ra, rn);  // (Windows: in one go, not one exception per 4 KiB)
            memset((void *)(uintptr_t)ra, 0, rn);
        }
        changed += rn;
        pg = run;
    }
    pthread_mutex_unlock(&phys_lock);
    return changed;
}
// Writable guest data regions (heap, mapped/physical memory, module .data): for debug/runtime memory scans.
int kernel_data_regions(uint64_t *addr, uint64_t *size, int max) {
    int n = 0;
    for (int i = 0; i < nregions && n < max; i++)
        if ((regions[i].perm & 2) && regions[i].type != 0xB && regions[i].type != 0xC) {
            addr[n] = regions[i].addr; size[n] = regions[i].size; n++;
        }
    return n;
}

static void region_add_locked(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (!size) return;
    // The same VA range can be mapped twice (VAMM maps the arena's first page, then CentralHeap::Init
    // maps its header over the same page; the FS pool maps +0x40000 then +0x80000). Hardware keeps the
    // contents across such re-maps; here union the range into the existing same-kind region instead of
    // adding a duplicate, which would confuse QueryMemory's gap math.
    for (int i = 0; i < nregions; i++) {
        if (regions[i].type != type || regions[i].perm != perm) continue;
        uint64_t lo = regions[i].addr, hi = lo + regions[i].size;
        if (addr < hi && addr + size > lo) {
            uint64_t nlo = lo < addr ? lo : addr, nhi = hi > addr + size ? hi : addr + size;
            if (nlo != lo) {
                regions[i].addr = nlo;
                while (i > 0 && regions[i - 1].addr > regions[i].addr) {
                    Region t = regions[i]; regions[i] = regions[i - 1]; regions[i - 1] = t; i--;
                }
            }
            regions[i].size = nhi - regions[i].addr;
            addr = regions[i].addr; size = regions[i].size;
            goto commit;
        }
    }
    // Merge into an adjacent same-kind region: the VA manager maps its arena in small chunks and a
    // 1024-slot table would otherwise overflow (0xF80000000 / 2 MB = 32k chunks).
    for (int i = 0; i < nregions; i++) {
        if (regions[i].type != type || regions[i].perm != perm) continue;
        if (regions[i].addr + regions[i].size == addr) { regions[i].size += size; goto commit; }
        if (addr + size == regions[i].addr) { regions[i].addr = addr; regions[i].size += size; goto commit; }
    }
    if (nregions == 1024) FATAL("too many regions\n");
    {
        int i = nregions++;
        while (i > 0 && regions[i - 1].addr > addr) { regions[i] = regions[i - 1]; i--; }
        regions[i] = (Region){addr, size, type, perm};
    }
commit:
    // Back it before the OS writes there (Windows: file reads into the heap). Huge mappings stay lazily
    // committed instead: the exception handler backs each page with zeroes on first touch, and committing
    // a 60+ GB arena up front would exceed the host commit charge. That laziness works wherever the guest
    // maps (window AND alias region): main.c reserves both, and the windows.c fault handler demand-commits
    // inside either. The game only MapPhysicalMemorys real pool sizes (MBs), never the whole arena.
    if (size < 0x04000000ull) plat_commit(addr, size);
}

static void region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    pthread_mutex_lock(&regions_lock);
    region_add_locked(addr, size, type, perm);
    pthread_mutex_unlock(&regions_lock);
}

// Takes [addr, addr+size) out of the region it belongs to (what was mapped apart may have been merged with its neighbours
// above: what is left of it on either side stays). size 0: the whole region that starts at addr.
static void region_remove(uint64_t addr, uint64_t size) {
    pthread_mutex_lock(&regions_lock);
    for (int i = 0; i < nregions; i++) {
        uint64_t lo = regions[i].addr, hi = lo + regions[i].size, end = size ? addr + size : hi;
        if (size ? addr < lo || end > hi : addr != lo) continue;
        if (addr == lo && end == hi) {
            memmove(&regions[i], &regions[i + 1], (nregions - i - 1) * sizeof(Region));
            nregions--;
        } else if (addr == lo) {
            regions[i].addr = end;
            regions[i].size = hi - end;
        } else {
            regions[i].size = addr - lo;
            if (end < hi) {
                if (nregions == 1024) FATAL("too many regions\n");
                memmove(&regions[i + 2], &regions[i + 1], (nregions - i - 1) * sizeof(Region));
                regions[i + 1] = (Region){end, hi - end, regions[i].type, regions[i].perm};
                nregions++;
            }
        }
        break;
    }
    pthread_mutex_unlock(&regions_lock);
}

static void query_memory_locked(uint64_t addr, uint64_t out) {
    uint64_t prev_end = 0;
    uint64_t info[5] = {0};  // addr, size, type|attr<<32, perm|ipc<<32, device|pad<<32
    for (int i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        if (addr >= r->addr && addr < r->addr + r->size) {
            info[0] = r->addr;
            info[1] = r->size;
            info[2] = r->type;
            info[3] = r->perm;
            memcpy((void *)out, info, 0x28);
            return;
        }
        if (addr < r->addr) {
            info[0] = prev_end;
            info[1] = r->addr - prev_end;
            memcpy((void *)out, info, 0x28);
            return;
        }
        prev_end = r->addr + r->size;
    }
    info[0] = prev_end;
    info[1] = (1ull << 39) - prev_end;  // Horizon reports free memory up to the 39-bit top, as in the base
    memcpy((void *)out, info, 0x28);
}

static void query_memory(uint64_t addr, uint64_t out) {
    pthread_mutex_lock(&regions_lock);
    query_memory_locked(addr, out);
    pthread_mutex_unlock(&regions_lock);
}

// ------------------------------------------------------------------ threads
static uint64_t next_thread_id = 0x50;

// ------------------------------------------------------------------ in-place reboot
// Recompiled guest code can't be killed from outside, so a reboot (runtime/main.c) sets g_rt_unwind, wakes every
// waiting thread, and each guest thread longjmps back to thread_main at its next safe point: rt_svc (entry and
// exit), an HLE call (runtime/dispatch.c), or a kernel wait (which returns early while g_rt_unwind is set). The
// frames dropped are recompiled code (its state lives in guest memory, which is wiped next) and HLE functions;
// none of those hold a host lock across a call into the guest, so nothing stays locked. svcExitThread ends a
// thread the same way.
volatile int g_rt_unwind;
static KThread *g_threads;  // every thread of this boot (g_klock)

void rt_unwind_point(void) {
    if (__builtin_expect(g_rt_unwind, 0) && t_cur) longjmp(t_cur->unwind, 1);
}

// Thread-local regions of the threads that ended, for the next ones: the game makes about 16 threads every time it loads a map.
static uint64_t *tls_spare;
static int ntls_spare, cap_tls_spare;

// A thread that ended and that nothing in the guest holds any more (caller holds g_klock).
static void thread_reap(KThread *t) {
    for (KThread **p = &g_threads; *p; p = &(*p)->anext)
        if (*p == t) { *p = t->anext; break; }
    if (t->started) pthread_detach(t->host);
    pthread_cond_destroy(&t->cond);
    free(t);
}

static void *thread_main(void *arg) {
    KThread *t = arg;
    t_cur = t;
    // (phones: the game's main thread on the big cores, the others off the fastest; the thread that submits the GPU
    // work moves itself: nvnQueueSubmitCommands)
    plat_thread_core(t->handle && t->id == 0x50 ? PLAT_CORE_MAIN : PLAT_CORE_OTHER);
    crash_handler_install();
    rt_set_fpcr(0);
    if (!setjmp(t->unwind)) guest_call(&t->cpu, t->entry);
    pthread_mutex_lock(&g_klock);
    t->finished = true;
    kernel_signal(&t->obj);
    if (ntls_spare == cap_tls_spare) {
        cap_tls_spare = cap_tls_spare ? cap_tls_spare * 2 : 64;
        tls_spare = realloc(tls_spare, (size_t)cap_tls_spare * sizeof *tls_spare);
    }
    tls_spare[ntls_spare++] = t->tlr;
    t_cur = NULL;
    if (t->obj.refs <= 0) thread_reap(t);  // (its handle was closed while it ran)
    pthread_mutex_unlock(&g_klock);
    return NULL;
}

static KThread *thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core) {
    KThread *t = calloc(1, sizeof *t);
    pthread_cond_init(&t->cond, NULL);
    t->obj.type = KOBJ_THREAD;
    t->entry = entry;
    t->prio = prio;
    t->core = core < 0 ? 0 : core;
    t->id = next_thread_id++;
    t->cpu.x[0] = arg;
    t->cpu.sp = stack_top & ~15ull;
    t->cpu.excl_addr = ~0ull;
    t->cpu.thread = t;
    pthread_mutex_lock(&g_klock);
    if (ntls_spare) {
        t->tlr = tls_spare[--ntls_spare];
        memset((void *)(uintptr_t)t->tlr, 0, 0x200);
    } else {
        t->tlr = tls_next;
        tls_next += 0x200;
    }
    t->cpu.tpidrro = t->tlr;
    t->anext = g_threads;
    g_threads = t;
    pthread_mutex_unlock(&g_klock);
    return t;
}

static void thread_start(KThread *t) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifndef _WIN32
    pthread_attr_setstacksize(&attr, 256ull << 20);  // guest recursion runs on the host stack
#endif  // (Windows COMMITS all the stack a thread asks for, 9 GB for the game's 36 threads: the 256 MB come from the exe
        // header instead, reserved and not committed: Makefile, --stack)
    t->started = true;
    pthread_create(&t->host, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
}

KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio) {
    uint64_t stack = STACK_BASE + STACK_SIZE - ((stack_size + 0xFFFF) & ~0xFFFFull);
    region_add(stack, stack_size, 0xB, 3);
    KThread *t = thread_new(entry, 0, stack + stack_size, prio, 0);
    t->handle = kernel_new_handle(&t->obj);
    return t;
}

void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    t->cpu.x[0] = x0; t->cpu.x[1] = x1; t->cpu.x[2] = x2; t->cpu.x[3] = x3; t->cpu.x[4] = x4;
    thread_start(t);  // the host main thread goes on to run the window event loop
}

uint32_t kernel_current_thread_handle(void) { return t_cur ? t_cur->handle : 0; }
Cpu *kernel_current_cpu(void) { return t_cur ? &t_cur->cpu : NULL; }
KThread *kernel_current_thread(void) { return t_cur; }

// ------------------------------------------------------------------ mutex / condvar (Horizon semantics)
// Mutex word: owner handle | WAITERS_BIT. Waiting threads sleep on the global cond and are handed ownership.

static uint32_t *u32p(uint64_t a) { return (uint32_t *)(uintptr_t)a; }

// Try to take mutex `m` for `tag`, or mark it contended. Returns true if acquired. Uses CAS so a
// concurrent user-space unlock (owner storing 0) is never overwritten.
static bool mutex_acquire_or_mark(uint64_t m, uint32_t tag) {
    for (;;) {
        uint32_t v = __atomic_load_n(u32p(m), __ATOMIC_SEQ_CST);
        if (v == 0) {
            if (__atomic_compare_exchange_n(u32p(m), &v, tag, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return true;
        } else {
            if ((v & WAITERS_BIT) ||
                __atomic_compare_exchange_n(u32p(m), &v, v | WAITERS_BIT, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return false;
        }
    }
}

// Pick a thread waiting on mutex `addr` and give it ownership. Caller holds g_klock.
static void mutex_release(uint64_t addr) {
    KThread *next = NULL;
    int count = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr) {
            if (!next || t->prio < next->prio) next = t;
            count++;
        }
    }
    if (!next) {
        __atomic_store_n(u32p(addr), 0, __ATOMIC_SEQ_CST);
        return;
    }
    __atomic_store_n(u32p(addr), next->handle | (count > 1 ? WAITERS_BIT : 0), __ATOMIC_SEQ_CST);
    next->wait_kind = WAIT_NONE;
    next->wait_result = R_OK;
    wake(next);
}

KThread *g_waitlist;

// At the end: the wakers take the most urgent waiter and, among equals, the first found - the longest waiting, as
// Horizon (first in, first out within a priority). Added at the head, the latest waiter won every tie.
static void waitlist_add(KThread *t) {
    KThread **p = &g_waitlist;
    while (*p) p = &(*p)->wnext;
    t->wnext = NULL;
    *p = t;
}
static void waitlist_remove(KThread *t) {
    for (KThread **p = &g_waitlist; *p; p = &(*p)->wnext)
        if (*p == t) { *p = t->wnext; return; }
}

// Block until wait_kind is cleared by a waker, timeout, or a reboot. Caller holds g_klock.
// CancelSynchronization doesn't end these waits (mutex, condition variable, address arbiter), as on Horizon: its flag
// is for the thread's next WaitSynchronization only. Ending them used the flag up there (a cancel meant to wake a
// thread out of a WaitSynchronization could be lost), a cancelled ArbitrateLock returned without the mutex, and the
// SDK's untimed condition variable wait treats any result but success as fatal.
static uint32_t block_current(int64_t timeout_ns) {
    KThread *t = t_cur;
    struct timespec ts;
    if (timeout_ns >= 0) deadline(&ts, timeout_ns);
    waitlist_add(t);
    while (t->wait_kind != WAIT_NONE) {
        if (g_rt_unwind) {  // reboot: give up the wait (the thread unwinds when its svc returns)
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_CANCELLED;
            break;
        }
        if (!kwait(timeout_ns, &ts)) {
            if (t->wait_kind == WAIT_NONE) break;  // (woken just as the time ran out: the waker's result stands)
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_TIMEOUT;
            break;
        }
    }
    waitlist_remove(t);
    return t->wait_result;
}

static uint32_t svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    pthread_mutex_lock(&g_klock);
    uint32_t v = __atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (v != (owner | WAITERS_BIT)) {
        pthread_mutex_unlock(&g_klock);
        return R_OK;
    }
    KThread *t = t_cur;
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag = tag;
    uint32_t r = block_current(-1);
    pthread_mutex_unlock(&g_klock);
    return r == R_CANCELLED ? R_OK : r;
}

static uint32_t svc_arbitrate_unlock(uint64_t addr) {
    pthread_mutex_lock(&g_klock);
    mutex_release(addr);
    pthread_mutex_unlock(&g_klock);
    return R_OK;
}

static uint32_t svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    pthread_mutex_lock(&g_klock);
    KThread *t = t_cur;
    // The kernel marks the key "waiting" (1) BEFORE releasing the mutex — atomically, under the kernel
    // lock. Releasing first let the thread that just won the mutex see key==0 and skip the signal
    // syscall (nn::os SignalLightEvent does not call the kernel when the state word says "no waiters"):
    // the wakeup was lost and this thread slept forever.
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);
    mutex_release(mutex);
    t->wait_kind = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = tag;
    uint32_t r = block_current(timeout);
    // Timed out: the mutex is NOT held - as on Horizon (Atmosphere KConditionVariable::Wait; libnx
    // condvarWaitTimeout: "On timeout, we need to acquire it manually"). The SDK takes it again itself
    // (nn::os InternalConditionVariableImplByHorizon::TimedWait -> InternalCriticalSection::Enter). Taking it here
    // as well made that Enter wait on a mutex its own thread held: Echoes of Wisdom's main thread hung there.
    pthread_mutex_unlock(&g_klock);
    return r;
}

static void svc_signal_process_wide_key(uint64_t key, int32_t count) {
    pthread_mutex_lock(&g_klock);
    int woken = 0;
    bool any_left = false;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        woken++;
        // the woken thread must reacquire its mutex
        uint64_t m = best->wait_mutex;
        best->wait_result = R_OK;
        if (mutex_acquire_or_mark(m, best->wait_tag)) {
            best->wait_kind = WAIT_NONE;
            wake(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
        }
    }
    for (KThread *t = g_waitlist; t; t = t->wnext)
        if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key) any_left = true;
    if (!any_left) __atomic_store_n(u32p(key), 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_klock);
}

// Exported for the IPC layer: async-request completion signals the PWK at ctx X[10]+4 (see ipc.c).
void rt_signal_process_wide_key(uint64_t addr, int32_t count) {
    svc_signal_process_wide_key(addr, count);
}

// ------------------------------------------------------------------ address arbiter
enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

static int arb_trace(void) { static int v = -1; if (v < 0) v = getenv("EOWRECOMP_TRACE_ARB") != NULL; return v; }

static uint32_t svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    pthread_mutex_lock(&g_klock);
    int32_t cur = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (arb_trace())
        LOG("[arb] t%llx WAIT addr=%llx type=%u val=%d cur=%d to=%lld lr=%llx\n",
            (unsigned long long)(t_cur ? t_cur->id : 0ull), (unsigned long long)addr, type, value, cur,
            (long long)timeout, (unsigned long long)(t_cur ? t_cur->cpu.x[30] : 0));
    bool wait;
    if (type == ARB_WAIT_LESS) wait = cur < value;
    else if (type == ARB_DEC_WAIT_LESS) {
        // Horizon (KProcess::WaitForAddress): decrement ONLY when the wait happens (cur < value); on the
        // R_INVALID_STATE path the word is left untouched. An earlier "always decrement" version of this
        // was wrong and desynchronized the SDK's light-event counts.
        wait = cur < value;
        if (wait) __atomic_store_n(u32p(addr), (uint32_t)(cur - 1), __ATOMIC_SEQ_CST);
    } else if (type == ARB_WAIT_EQ) wait = cur == value;
    else { pthread_mutex_unlock(&g_klock); return R_INVALID_ENUM; }
    if (!wait) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    if (timeout == 0) { pthread_mutex_unlock(&g_klock); return R_TIMEOUT; }
    t_cur->wait_kind = WAIT_ARBITER;
    t_cur->wait_addr = addr;
    uint32_t r = block_current(timeout);
    int32_t after = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    int woken = (r == R_OK ? 0 : r == R_TIMEOUT ? 1 : 2);
    if (arb_trace())
        LOG("[arb] t%llx WAKE addr=%llx r=%d after=%d woken=%d\n",
            (unsigned long long)(t_cur ? t_cur->id : 0ull),
            (unsigned long long)addr, r, after, woken);
    pthread_mutex_unlock(&g_klock);
    return r;
}

static int arbiter_wake(uint64_t addr, int32_t count) {  // (the most urgent waiters first, as Horizon)
    int woken = 0;
    while (count <= 0 || woken < count) {
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        best->wait_kind = WAIT_NONE;
        best->wait_result = R_OK;
        wake(best);
        woken++;
    }
    return woken;
}

static uint32_t svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    pthread_mutex_lock(&g_klock);
    uint32_t r = R_OK;
    int32_t cur = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    if (arb_trace())
        LOG("[arb] t%llx SIGNAL addr=%llx type=%u val=%d cnt=%d cur=%d lr=%llx\n",
            (unsigned long long)(t_cur ? t_cur->id : 0ull), (unsigned long long)addr, type, value, count, cur,
            (unsigned long long)(t_cur ? t_cur->cpu.x[30] : 0));
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
        if (cur != value) r = R_INVALID_STATE;
        else { __atomic_store_n(u32p(addr), (uint32_t)(cur + 1), __ATOMIC_SEQ_CST); arbiter_wake(addr, count); }
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
        if (cur != value) r = R_INVALID_STATE;
        else { __atomic_store_n(u32p(addr), (uint32_t)nv, __ATOMIC_SEQ_CST); arbiter_wake(addr, count); }
    } else {
        r = R_INVALID_ENUM;
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ wait synchronization

static uint32_t svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *index) {
    pthread_mutex_lock(&g_klock);
    struct timespec ts;
    if (timeout > 0) deadline(&ts, timeout);
    KThread *t = t_cur;
    uint32_t *hs = (uint32_t *)(uintptr_t)handles_ptr;
    uint32_t r;
    if (ENV("EOWRECOMP_VSYNC_BT")) {  // (debug) who waits for the display's vsync event: the game's frame loop
        extern uint32_t vi_vsync_handle(void);
        static int shown;
        for (int i = 0; i < count && shown < 2; i++)
            if (hs[i] && hs[i] == vi_vsync_handle()) {
                shown++;
                LOG("[vsync-bt] wait on vsync (%d handles, timeout %lld) lr %llx:\n", count, (long long)timeout,
                    (unsigned long long)(t ? t->cpu.x[30] : 0));
                plat_print_backtrace();
            }
    }
    for (;;) {
        for (int i = 0; i < count; i++) {
            KObject *o = handle_get(hs[i]);
            if (!o) { r = R_INVALID_HANDLE; goto out; }
            if (o->signaled) { *index = i; r = R_OK; goto out; }
        }
        if (timeout == 0) { r = R_TIMEOUT; goto out; }  // (before the cancel: a poll leaves it for the next real wait)
        if (t->cancel) { t->cancel = false; r = R_CANCELLED; goto out; }
        if (g_rt_unwind) { r = R_CANCELLED; goto out; }
        t->in_sync_wait = true;
        t->snext = g_syncwaiters;
        g_syncwaiters = t;
        bool ok = kwait(timeout < 0 ? -1 : timeout, &ts);
        for (KThread **p = &g_syncwaiters; *p; p = &(*p)->snext)
            if (*p == t) { *p = t->snext; break; }
        t->in_sync_wait = false;
        if (!ok) { r = R_TIMEOUT; goto out; }
    }
out:
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ debug output
static void debug_string(uint64_t p, uint64_t len) {
    fprintf(stderr, "[guest] %.*s", (int)len, (const char *)(uintptr_t)p);
    if (len && ((const char *)(uintptr_t)p)[len - 1] != '\n') fputc('\n', stderr);
}

// ------------------------------------------------------------------ SVC dispatch
static int trace_svc = -1;

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc);

static _Atomic uint64_t svc_wait_ns[32][0x80], svc_calls[32][0x80];
static int prof_svc = -1;

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc);
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    rt_unwind_point();
    svc_entry(c, imm, pc);
    rt_unwind_point();
}

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc) {
    if (prof_svc < 0) prof_svc = ENV("EOWRECOMP_PROF_SVC") != NULL;
    if (prof_svc && imm < 0x80) {
        uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], lr = c->x[30];
        uint32_t h0 = imm == 0x18 && a2 ? *(uint32_t *)(uintptr_t)a1 : 0;
        uint64_t t0 = plat_now_ns();
        svc_impl(c, imm, pc);
        uint64_t dt = plat_now_ns() - t0;
        static _Atomic int nslow;
        if (((t_cur && t_cur->id == 80 && (imm == 0x18 || imm == 0x34)) || (dt > 10000000 && imm != 0x0b && imm != 0x1c)) && nslow < 20000) {
            nslow++;
            LOG("[slow] t%llu svc%02x %llums a=%llx,%llx,%llx,%llx h0=%x lr=%llx\n", (unsigned long long)(t_cur ? t_cur->id : 0), imm,
                (unsigned long long)(dt / 1000000), (unsigned long long)a0, (unsigned long long)a1, (unsigned long long)a2, (unsigned long long)a3, h0, (unsigned long long)lr);
        }
        unsigned tid = t_cur ? (unsigned)(t_cur->id & 31) : 31;
        svc_wait_ns[tid][imm] += dt;
        svc_calls[tid][imm]++;
        static _Atomic uint64_t last;
        uint64_t now = plat_now_ns();
        if (now - last > 2000000000ull) {
            last = now;
            for (int t = 0; t < 32; t++) {
                int any = 0;
                for (int i = 0; i < 0x80; i++)
                    if (svc_calls[t][i]) {
                        if (!any) { LOG("[svcprof] t%d", t); any = 1; }
                        LOG(" %02x:%llu/%llums", i, (unsigned long long)svc_calls[t][i], (unsigned long long)(svc_wait_ns[t][i] / 1000000));
                        svc_calls[t][i] = 0; svc_wait_ns[t][i] = 0;
                    }
                if (any) LOG("\n");
            }
        }
        return;
    }
    if (trace_svc < 0) trace_svc = getenv("EOWRECOMP_TRACE_SVC") != NULL;
    if (!trace_svc) return svc_impl(c, imm, pc);
    uint64_t in[4] = {c->x[0], c->x[1], c->x[2], c->x[3]};
    svc_impl(c, imm, pc);
    KThread *ct = kernel_current_thread();
    LOG("[svc] t%llx %02x(%llx, %llx, %llx, %llx) -> %llx %llx %llx  @%llx\n", ct ? (unsigned long long)ct->id : 0ull, imm,
        in[0], in[1], in[2], in[3], c->x[0], c->x[1], c->x[2], pc);
}

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc) {
    uint64_t *x = c->x;
    switch (imm) {
    case 0x01: {  // SetHeapSize
        uint64_t size = x[1];
        if (size > HEAP_MAX) { x[0] = R_OUT_OF_RESOURCE; break; }
        heap_size = size;
        region_remove(HEAP_BASE, 0);
        if (size) region_add(HEAP_BASE, size, 5, 3);
        x[0] = R_OK;
        x[1] = HEAP_BASE;
        break;
    }
    case 0x02: case 0x03: x[0] = R_OK; break;  // SetMemoryPermission / SetMemoryAttribute
    case 0x04:  // MapMemory(dst, src, size): src is inaccessible while mapped, so copying is equivalent
        region_add(x[0], x[2], 0xB, 3);
        memcpy((void *)x[0], (void *)x[1], x[2]);
        x[0] = R_OK;
        break;
    case 0x05:  // UnmapMemory(dst, src, size): copy back
        memcpy((void *)x[1], (void *)x[0], x[2]);
        region_remove(x[0], x[2]);
        // (the threads' stacks are mapped at random addresses of a 1 GiB region: their pages would stay in memory for ever)
        if (!((x[0] | x[2]) & 0xFFF)) plat_decommit(x[0], x[2]);
        x[0] = R_OK;
        break;
    case 0x06:  // QueryMemory(out_info, _, addr)
        query_memory(x[2], x[0]);
        x[0] = R_OK;
        x[1] = 0;
        break;
    case 0x07: LOG("ExitProcess\n"); exit(0);
    case 0x08: {  // CreateThread(_, entry, arg, stack_top, prio, core)
        KThread *t = thread_new(x[1], x[2], x[3], (int)x[4], (int)(int32_t)x[5]);
        t->handle = kernel_new_handle(&t->obj);
        LOG("[kernel] CreateThread entry=%llx stack=%llx prio=%d -> %x\n", x[1], x[3], (int)x[4], t->handle);
        x[0] = R_OK;
        x[1] = t->handle;
        break;
    }
    case 0x09: {  // StartThread
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) { x[0] = R_INVALID_HANDLE; break; }
        thread_start((KThread *)o);
        x[0] = R_OK;
        break;
    }
    case 0x0A: longjmp(t_cur->unwind, 1);  // ExitThread: back to thread_main, which signals the thread object
    case 0x0B: {  // SleepThread (in slices of at most 50 ms: a reboot doesn't wait out a long sleep)
        int64_t ns = (int64_t)x[0];
        if (ns <= 0) { sched_yield(); break; }
        for (uint64_t end = plat_now_ns() + (uint64_t)ns, now; !g_rt_unwind && (now = plat_now_ns()) < end;) {
            uint64_t d = end - now < 50000000 ? end - now : 50000000;
            struct timespec ts = {(time_t)(d / 1000000000), (long)(d % 1000000000)};
            nanosleep(&ts, NULL);
            g_blocked_ns += plat_now_ns() - now;
        }
        break;
    }
    case 0x0C: {  // GetThreadPriority(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? (uint64_t)((KThread *)o)->prio : 0;
        break;
    }
    case 0x0D: {  // SetThreadPriority
        KObject *o = handle_get((uint32_t)x[0]);
        if (o) ((KThread *)o)->prio = (int)x[1];
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(_, _, handle)
        KObject *o = handle_get((uint32_t)x[2]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? (uint64_t)((KThread *)o)->core : 0;
        x[2] = 0xF;
        break;
    }
    case 0x0F: x[0] = R_OK; break;  // SetThreadCoreMask
    case 0x10: x[0] = t_cur->core; break;  // GetCurrentProcessorNumber
    case 0x11: case 0x12: case 0x17: {  // SignalEvent / ClearEvent / ResetSignal
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o) x[0] = R_INVALID_HANDLE;
        else {
            KObject *ev = o->type == KOBJ_EVENT ? o : NULL;
            if (!ev) x[0] = R_INVALID_HANDLE;
            else {
                if (imm == 0x11) kernel_signal(ev);
                else if (imm == 0x17 && !ev->signaled) { x[0] = R_INVALID_STATE; pthread_mutex_unlock(&g_klock); break; }
                else ev->signaled = false;
                x[0] = R_OK;
            }
        }
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_SHMEM) { x[0] = R_INVALID_HANDLE; break; }
        KSharedMem *s = (KSharedMem *)o;
        memset((void *)x[1], 0, x[2]);
        s->guest_addr = x[1];  // HLE services write straight into the guest's mapping
        region_add(x[1], x[2], 6, 3);
        if (s->on_map) s->on_map(s);
        x[0] = R_OK;
        break;
    }
    case 0x14: region_remove(x[1], x[2]); x[0] = R_OK; break;  // UnmapSharedMemory
    case 0x15: {  // CreateTransferMemory(_, addr, size, perm)
        KTransferMem *t = calloc(1, sizeof *t);
        t->obj.type = KOBJ_TMEM;
        t->addr = x[1];
        t->size = x[2];
        x[0] = R_OK;
        x[1] = kernel_new_handle(&t->obj);
        break;
    }
    case 0x16: {  // CloseHandle
        pthread_mutex_lock(&g_klock);
        KObject *dead = handle_close((uint32_t)x[0]);
        pthread_mutex_unlock(&g_klock);
        kernel_object_free(dead);
        x[0] = R_OK;
        break;
    }
    case 0x18: {  // WaitSynchronization(_, handles, count, timeout)
        int32_t idx = -1;
        x[0] = svc_wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &idx);
        x[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (o && o->type == KOBJ_THREAD) {
            ((KThread *)o)->cancel = true;
            wake((KThread *)o);
            x[0] = R_OK;
        } else x[0] = R_INVALID_HANDLE;
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x1A: x[0] = svc_arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]); break;
    case 0x1B: x[0] = svc_arbitrate_unlock(x[0]); break;
    case 0x1C: x[0] = svc_wait_process_wide_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: svc_signal_process_wide_key(x[0], (int32_t)x[1]); x[0] = R_OK; break;
    case 0x1E: x[0] = rt_ticks(); break;
    case 0x1F: {  // ConnectToNamedPort(_, name)
        uint32_t h = ipc_connect_named_port((const char *)(uintptr_t)x[1]);
        x[0] = h ? R_OK : R_NOT_FOUND;
        x[1] = h;
        break;
    }
    case 0x21: x[0] = ipc_handle_request(c, (uint32_t)x[0]); break;  // SendSyncRequest
    case 0x22: {  // SendSyncRequestWithUserBuffer(buf, size, handle)
        uint64_t saved = c->tpidrro;
        c->tpidrro = x[0];
        x[0] = ipc_handle_request(c, (uint32_t)x[2]);
        c->tpidrro = saved;
        break;
    }
    case 0x24: x[0] = R_OK; x[1] = 0x81; break;  // GetProcessId
    case 0x25: {  // GetThreadId(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? ((KThread *)o)->id : 0;
        break;
    }
    case 0x26:  // Break
        if (x[0] & 0x80000000u) { LOG("[kernel] Break notification %llx\n", x[0]); x[0] = R_OK; break; }
        if (x[1] && x[2] == 4)  // (nn::Abort: the info is the failing Result - module + description)
            LOG("[kernel] svcBreak result %#x (module %u, description %u)\n", *(uint32_t *)(uintptr_t)x[1],
                *(uint32_t *)(uintptr_t)x[1] & 0x1FF, (*(uint32_t *)(uintptr_t)x[1] >> 9) & 0x1FFF);
        FATAL("svcBreak(reason=%llx, info=%llx, size=%llx) at %llx\n", x[0], x[1], x[2], pc);
    case 0x27: debug_string(x[0], x[1]); x[0] = R_OK; break;
    case 0x29: {  // GetInfo(_, id0, handle, id1)
        uint32_t id0 = (uint32_t)x[1];
        uint64_t v = 0;
        uint32_t r = R_OK;
        switch (id0) {
        case 0: v = 0xF; break;
        case 1: v = 0xFFFFFFFFFFFFFFFFull; break;
        case 2: v = ALIAS_BASE; break;
        case 3: v = ALIAS_SIZE; break;
        case 4: v = HEAP_BASE; break;
        case 5: v = HEAP_MAX; break;
        case 6: case 21: v = 0xCD500000ull; break;  // TotalMemorySize (3.2 GB, as on hardware)
        case 7: case 22: v = heap_size + 0x4000000 + __atomic_load_n(&phys_mapped, __ATOMIC_RELAXED); break;
                                         // UsedMemorySize. The game's HeapMgr (f_70005c2140)
                                         // computes free as [0x70018454b0] - [0x70018454b8] (total - used);
                                         // do NOT inflate this or the difference goes to 0. phys_mapped counts
                                         // like on hardware (svc 0x2C/0x2D bookkeeping, as proven in smrpg).
        case 8: v = 0; break;
        case 9: v = 0; break;
        case 11: v = ((uint64_t)arc4random() << 32) | arc4random(); break;
        case 12: v = GUEST_LO; break;
        case 13: v = GUEST_HI - GUEST_LO; break;
        case 14: v = STACK_BASE; break;
        case 15: v = STACK_SIZE; break;
        case 16: v = 0x800000ull; break;  // SystemResourceSizeTotal: the system resource size of main.npdm
                                         // (META+0x14 = 0x800000). NOT "AddressSpaceInformation" (switchbrew
                                         // GetInfo ids 16/17) — nn::os does not gate VA memory on it.
        case 17: v = 0; break;            // SystemResourceSizeUsed
        case 18: v = 0x0100A3900C3E2000ull; break;  // program id: Paper Mario: The Origami King
        case 20: v = 0; break;
        // (Switchbrew SVC GetInfo: types newer SDKs may ask for)
        case 23: v = 1; break;            // IsApplication
        case 24: v = 0x100; break;        // FreeThreadCount (plenty: threads are host threads)
        case 25: v = rt_ticks(); break;   // ThreadTickCount (an upper bound: the time since boot)
        case 26: v = 1; break;            // IsSvcPermitted
        case 28: v = 0; break;            // AliasRegionExtraSize (firmware 18+)
        default: r = R_INVALID_ENUM; LOG("[kernel] GetInfo unknown id %u/%llu\n", id0, x[3]);
        }
        x[0] = r;
        x[1] = v;
        break;
    }
    case 0x2C:    // MapPhysicalMemory(addr, size)
    case 0x2D: {  // UnmapPhysicalMemory(addr, size)
        // Console checks and semantics with the bitmap (see phys_update): page alignment,
        // only inside the alias region, and only the pages that were not already in that
        // state change. They do NOT go into the region list: the game does thousands of partial maps
        // and unmaps, and region_remove(x[0]) took the whole merged range away (point d of the plan).
        uint64_t a = x[0], n = x[1];
        if (a & 0xFFF) { x[0] = R_INVALID_ADDRESS; break; }
        if (!n || (n & 0xFFF)) { x[0] = R_INVALID_SIZE; break; }
        if (a < ALIAS_BASE || a + n > ALIAS_BASE + ALIAS_SIZE || a + n < a) { x[0] = R_INVALID_MEMORY_REGION; break; }
        if (imm == 0x2C) backend_guest_map(a, n);  // (the GPU's view of it: before anything writes there)
        uint64_t changed = phys_update(a, n, imm == 0x2C);
        if (imm == 0x2C) __atomic_add_fetch(&phys_mapped, changed, __ATOMIC_SEQ_CST);
        else __atomic_sub_fetch(&phys_mapped, changed, __ATOMIC_SEQ_CST);  // (only those that were mapped: never below 0)
        x[0] = R_OK;
        break;
    }
    case 0x34: x[0] = svc_wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: x[0] = svc_signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    case 0x45: {  // CreateEvent -> w1 writable, w2 readable
        KObject *ev = calloc(1, sizeof *ev);
        ev->type = KOBJ_EVENT;
        x[0] = R_OK;
        x[1] = kernel_new_handle(ev);
        x[2] = kernel_new_handle(ev);
        if (ENV("EOWRECOMP_PROF_SVC")) LOG("[evt] guest w=%llx r=%llx lr=%llx\n", (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[30]);
        break;
    }
    default:
        FATAL("unimplemented svc 0x%x at %llx (x0=%llx x1=%llx x2=%llx)\n", imm, pc, x[0], x[1], x[2]);
    }
}

// Reboot, step 1: stop every guest thread (see rt_unwind_point) and join it. `idle` keeps the window responsive.
void kernel_stop_threads(void (*idle)(void)) {
    g_rt_unwind = 1;
    uint64_t t0 = plat_now_ns(), logged = t0;
    for (;;) {
        int live = 0;
        pthread_mutex_lock(&g_klock);
        for (KThread *t = g_threads; t; t = t->anext)
            if (t->started && !t->finished) { live++; wake(t); }
        pthread_cond_broadcast(&g_nothread_cond);
        pthread_mutex_unlock(&g_klock);
        if (!live) break;
        uint64_t now = plat_now_ns();
        if (now - logged > 3000000000ull) {  // (a thread that never reaches a safe point: who and where)
            logged = now;
            LOG("[reboot] still waiting for %d guest threads after %llums:\n", live, (unsigned long long)((now - t0) / 1000000));
            for (KThread *t = g_threads; t; t = t->anext)
                if (t->started && !t->finished)
                    LOG("[reboot]   thread %llu (entry %llx) pc %llx lr %llx wait %d sync %d\n", (unsigned long long)t->id,
                        (unsigned long long)t->entry, (unsigned long long)t->cpu.pc, (unsigned long long)t->cpu.x[30],
                        t->wait_kind, t->in_sync_wait);
        }
        if (idle) idle();
        usleep(2000);
    }
    int n = 0;
    for (KThread *t = g_threads; t; t = t->anext)
        if (t->started) { pthread_join(t->host, NULL); n++; }
    LOG("[reboot] %d guest threads stopped in %llums\n", n, (unsigned long long)((plat_now_ns() - t0) / 1000000));
}

// Reboot, step 2 (threads stopped): a fresh kernel. Kernel objects are leaked rather than freed: host statics
// can still point at some (vi.c's vsync event, signalled by its host timer thread).
void kernel_reset(void) {
    pthread_mutex_lock(&g_klock);
    for (KThread *t = g_threads, *next; t; t = next) {
        next = t->anext;
        pthread_cond_destroy(&t->cond);
        free(t);
    }
    g_threads = NULL;
    g_waitlist = NULL;
    g_syncwaiters = NULL;
    memset(handles, 0, sizeof handles);
    nregions = 0;
    if (phys_bits) memset(phys_bits, 0, (PHYS_PAGES / 64 + 1) * 8);  // (the guest memory is wiped whole)
    __atomic_store_n(&phys_mapped, 0, __ATOMIC_SEQ_CST);
    heap_size = 0;
    tls_next = TLS_BASE;
    ntls_spare = 0;
    next_thread_id = 0x50;
    g_rt_unwind = 0;
    pthread_mutex_unlock(&g_klock);
}

void kernel_init(void) {
    // Reserve the heap, alias, stack, and TLS regions.
    region_add(TLS_BASE, TLS_SIZE, 0xC, 3);
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        region_add(m->base + m->text_off, m->ro_off - m->text_off, 3, 5);
        region_add(m->base + m->ro_off, m->data_off - m->ro_off, 3, 1);
        region_add(m->base + m->data_off, m->size - m->data_off, 4, 3);
    }
}

KEvent *kernel_create_event(uint32_t *handle, bool owned) {
    KObject *ev = calloc(1, sizeof *ev);
    ev->type = KOBJ_EVENT;
    if (owned) ev->refs = 1;  // (the runtime's: it signals the event even after the guest closed its handle)
    *handle = kernel_new_handle(ev);
    if (ENV("EOWRECOMP_PROF_SVC")) { const char *s = plat_symbol((uint64_t)(uintptr_t)__builtin_return_address(0), NULL); LOG("[evt] hle h=%x from %s\n", *handle, s ? s : "?"); }
    return ev;
}

// The runtime stops signaling an event it made: the object goes with its last guest handle, or now.
void kernel_event_release(KEvent *ev) {
    if (!ev) return;
    pthread_mutex_lock(&g_klock);
    bool last = --ev->refs <= 0;
    pthread_mutex_unlock(&g_klock);
    if (last) free(ev);
}

// EOWRECOMP_WATCH=<seg>: host watchdog sampling every guest thread's pc. Used when the guest neither
// aborts nor logs (boot "hangs"): shows which functions boot actually burns time in. Benign races on
// t->cpu.pc are fine — this is a sampling profiler, not state.
static void *watch_main(void *arg) {
    struct rec { KThread *t; uint64_t pc; int stuck; } *recs = NULL;
    size_t n = 0, cap = 0;
    int sec = (int)(intptr_t)arg;
    for (;;) {
        usleep((useconds_t)sec * 1000000u);
        int any_stuck = 0;
        pthread_mutex_lock(&g_klock);
        for (KThread *t = g_threads; t; t = t->anext) {
            uint64_t pc = t->cpu.pc, lr = t->cpu.x[30];
            struct rec *r = NULL;
            for (size_t k = 0; k < n; k++)
                if (recs[k].t == t) { r = &recs[k]; break; }
            if (!r) {
                if (n == cap) { cap = cap ? cap * 2 : 16; recs = realloc(recs, cap * sizeof *recs); }
                r = &recs[n++]; r->t = t; r->pc = ~0ull; r->stuck = 0;
            }
            if (t->finished) {
                if (r->pc != ~1ull) { r->pc = ~1ull; LOG("[watch] tid=%x finished\n", t->id); }
                continue;
            }
            if (pc != r->pc) {
                uint64_t off;
                const char *s = loader_symbol_at(lr, &off);
                const char *ps = loader_symbol_at(pc, &off);
                LOG("[watch] tid=%x pc=%llx%s lr=%llx%s\n", t->id, pc,
                    ps ? " (fn)" : "", lr, s ? " (lr)" : "");
                r->pc = pc;
                r->stuck = 0;
            } else if (++r->stuck >= 2 && r->stuck % 6 == 2) {  // re-dump every ~6 ticks while stuck
                any_stuck = 1;
                // Same guest function across 2+ ticks: dump the full register set and a pseudo
                // backtrace (module-range values on the guest stack), all symbolized.
                Cpu *c = &t->cpu;
                LOG("[watch] tid=%x STUCK at pc=%llx; x0=%llx x1=%llx x2=%llx x3=%llx x8=%llx x19=%llx x20=%llx x25=%llx x26=%llx x27=%llx sp=%llx\n",
                    t->id, c->pc, c->x[0], c->x[1], c->x[2], c->x[3], c->x[8], c->x[19], c->x[20], c->x[25], c->x[26], c->x[27], c->sp);
                for (int g = 0; g < 8; g++)
                    LOG("[watch]   x%d=%llx x%d=%llx\n", g * 4, c->x[g * 4], g * 4 + 1, c->x[g * 4 + 1]);
                // Hexdump of what the interesting registers point at (guest is identity-mapped).
                {
                    static const int dregs[] = { 19, 20, 26, 1, 0 };
                    for (unsigned d = 0; d < sizeof dregs / sizeof *dregs; d++) {
                        uint64_t a0 = c->x[dregs[d]];
                        // GUEST_HI - bound form: a0 + 192 with a0 = ~0 wraps and would pass the naive test
                        // (measured: the watchdog itself died reading *x20 at 0xffffffffffffffff).
                        if (a0 < GUEST_LO || a0 > GUEST_HI - 8 * 24) continue;
                        LOG("[watch]   *x%d(%llx):", dregs[d], a0);
                        for (int q = 0; q < 24; q += 4) {
                            char buf[128], *p = buf;
                            for (int k = 0; k < 4; k++)
                                p += sprintf(p, " %016llx", (unsigned long long)*(volatile uint64_t *)(uintptr_t)(a0 + 8 * (q + k)));
                            LOG("%s\n", buf);
                        }
                    }
                }
                for (uint64_t a = c->sp & ~15ull; a < c->sp + 0x1000; a += 8) {
                    if (a < GUEST_LO || a + 8 > GUEST_HI) break;
                    uint64_t v = *(volatile uint64_t *)(uintptr_t)a;
                    uint64_t off;
                    const char *s = loader_symbol_at(v, &off);
                    if (s) LOG("[watch]   sp+%llx -> %llx (%s+0x%llx)\n", a - c->sp, v, s, off);
                }
            }
        }
        pthread_mutex_unlock(&g_klock);
        if (any_stuck) { extern void fnprof_dump(void); fnprof_dump(); }  // function-entry hot map (EOWRECOMP_FNPROF=0:<to>)
    }
    return NULL;
}

void rt_watchdog_start(void) {
    const char *e = ENV("EOWRECOMP_WATCH");
    if (!e) return;
    int sec = atoi(e);
    if (sec < 1) sec = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, watch_main, (void *)(intptr_t)sec) == 0) pthread_detach(th);
}

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    KSharedMem *s = calloc(1, sizeof *s);
    s->obj.type = KOBJ_SHMEM;
    // The runtime keeps the object (hid, time) and hands the same handle to the guest at every boot: the
    // guest closing its copy must not free it under that pointer.
    s->obj.refs = 1;
    s->size = size;
    s->on_map = on_map;
    *handle = kernel_new_handle(&s->obj);
    return s;
}
