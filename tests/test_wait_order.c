// Which thread the kernel wakes (runtime/kernel.c), and what CancelSynchronization ends, without the game.
// The real kernel.c is compiled into this program and driven through its SVC entry point; guest threads are host
// threads, and their mutex, condition variable and arbiter words are plain memory.
// Run: bash tests/test_wait_order.sh   (one case per process: test_wait_order order|signal|cancel|last-instant|stress)
#include <errno.h>
#include <pthread.h>  // (before the define below: only kernel.c's own calls go through test_timedwait)
#include <time.h>

static int test_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts);
#define pthread_cond_timedwait test_timedwait
#ifndef KERNEL_SRC
#define KERNEL_SRC "../runtime/kernel.c"
#endif
#include KERNEL_SRC
#undef pthread_cond_timedwait

// ---- the rest of the runtime, as far as kernel.c refers to it
Module g_modules[GAME_NMODULES];
int g_nmodules;
void rt_fatal_trace(void) { exit(3); }
void crash_handler_install(void) {}
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; abort(); }
int ipc_handle_request(Cpu *c, uint32_t handle) { (void)c; (void)handle; abort(); }
uint32_t ipc_connect_named_port(const char *name) { (void)name; abort(); }
const char *loader_symbol_at(uint64_t addr, uint64_t *offset) { (void)addr; (void)offset; return NULL; }
uint32_t vi_vsync_handle(void) { return 0; }
void backend_guest_map(uint64_t addr, uint64_t size) { (void)addr; (void)size; abort(); }
void fnprof_dump(void) {}
void plat_commit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void plat_decommit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void plat_thread_core(int role) { (void)role; }
void plat_print_backtrace(void) {}
const char *plat_symbol(uint64_t pc, uint64_t *offset) { (void)pc; (void)offset; return NULL; }
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

// ---- the last instant: the wait times out, but whoever wakes the thread gets the kernel lock first
static __thread void (*t_late)(void);
static int test_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts) {
    void (*late)(void) = t_late;
    if (!late) return pthread_cond_timedwait(c, m, ts);
    t_late = NULL;
    pthread_mutex_unlock(m);
    late();
    pthread_mutex_lock(m);
    return ETIMEDOUT;
}

// ---- helpers
static const char *g_case;
#define CHECK(cond, ...)                                                                            \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            fprintf(stderr, "FAIL: %s, line %d: ", g_case, __LINE__);                               \
            fprintf(stderr, __VA_ARGS__);                                                           \
            fputc('\n', stderr);                                                                    \
            fflush(NULL);                                                                           \
            _exit(1);                                                                               \
        }                                                                                           \
    } while (0)

#define OK 0u
#define TIMED_OUT 0xEA01u
#define CANCELLED 0xEC01u
#define FOREVER (-1)
#define SECONDS(n) ((int64_t)(n) * 1000000000)
#define OWNER 0x7777u  // a thread handle no waiter has: whoever holds the mutex when the test starts

static uint32_t mword, kword, aword;  // guest words: mutex, condition variable key, arbiter
#define MUTEX ((uint64_t)(uintptr_t)&mword)
#define KEY ((uint64_t)(uintptr_t)&kword)
#define ARB ((uint64_t)(uintptr_t)&aword)
static uint32_t word(uint32_t *w) { return __atomic_load_n(w, __ATOMIC_SEQ_CST); }
static void set_word(uint32_t *w, uint32_t v) { __atomic_store_n(w, v, __ATOMIC_SEQ_CST); }

static uint64_t svc(uint32_t imm, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t *out1) {
    static __thread Cpu c;
    c.x[0] = x0; c.x[1] = x1; c.x[2] = x2; c.x[3] = x3;
    rt_svc(&c, imm, 0);
    if (out1) *out1 = c.x[1];
    return c.x[0];
}
static uint32_t wait_sync(uint32_t handle, int64_t timeout) {
    uint32_t h = handle;
    return (uint32_t)svc(0x18, 0, (uint64_t)(uintptr_t)&h, 1, (uint64_t)timeout, NULL);
}
static void cancel_sync(uint32_t thread) { CHECK(svc(0x19, thread, 0, 0, 0, NULL) == OK, "CancelSynchronization"); }
static uint32_t arbitrate_lock(uint32_t owner, uint32_t tag) { return (uint32_t)svc(0x1A, owner, MUTEX, tag, 0, NULL); }
static void arbitrate_unlock(void) { svc(0x1B, MUTEX, 0, 0, 0, NULL); }
static uint32_t cond_wait(uint32_t tag, int64_t timeout) { return (uint32_t)svc(0x1C, MUTEX, KEY, tag, (uint64_t)timeout, NULL); }
static void cond_signal(int count) { svc(0x1D, KEY, (uint64_t)(int64_t)count, 0, 0, NULL); }
static uint32_t arb_wait(int32_t value, int64_t timeout) { return (uint32_t)svc(0x34, ARB, ARB_WAIT_EQ, (uint64_t)(int64_t)value, (uint64_t)timeout, NULL); }
static void arb_signal(int count) { svc(0x35, ARB, ARB_SIGNAL, 0, (uint64_t)(int64_t)count, NULL); }
static uint32_t new_event(void) {
    uint64_t h = 0;
    CHECK(svc(0x45, 0, 0, 0, 0, &h) == OK, "CreateEvent");
    return (uint32_t)h;
}

typedef struct Guest {
    KThread *t;
    pthread_t host;
    void (*body)(struct Guest *);
    uint32_t h, event, result, result2;
    int id, done, seen;
} Guest;

static void guest_new(Guest *g, int prio) {
    memset(g, 0, sizeof *g);
    g->t = thread_new(0, 0, 0, prio, 0);
    g->h = g->t->handle = kernel_new_handle(&g->t->obj);
}
static void *guest_main(void *arg) {
    Guest *g = arg;
    t_cur = g->t;
    g->body(g);
    __atomic_store_n(&g->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void guest_start(Guest *g, void (*body)(Guest *)) {
    g->body = body;
    CHECK(pthread_create(&g->host, NULL, guest_main, g) == 0, "pthread_create");
}
static void guest_join(Guest *g) { pthread_join(g->host, NULL); }
static int guest_done(Guest *g) { return __atomic_load_n(&g->done, __ATOMIC_SEQ_CST); }

static WaitKind kind_of(Guest *g) {
    pthread_mutex_lock(&g_klock);
    WaitKind k = g->t->wait_kind;
    pthread_mutex_unlock(&g_klock);
    return k;
}
// Until the guest thread sleeps in the kernel (WAIT_NONE: in WaitSynchronization), so arrival order is the test's.
static void parked(Guest *g, WaitKind kind) {
    for (;;) {
        pthread_mutex_lock(&g_klock);
        bool in = false;
        if (kind == WAIT_NONE) in = g->t->in_sync_wait;
        else
            for (KThread *t = g_waitlist; t; t = t->wnext)
                if (t == g->t && t->wait_kind == kind) in = true;
        pthread_mutex_unlock(&g_klock);
        if (in) return;
        CHECK(!guest_done(g), "thread %d returned %#x instead of waiting", g->id, g->result);
        sched_yield();
    }
}

static void body_lock(Guest *g) { g->result = arbitrate_lock(OWNER, g->h); }
static void body_cond(Guest *g) { g->result = cond_wait(g->h, FOREVER); }
static void body_arb(Guest *g) { g->result = arb_wait(0, FOREVER); }

#define MAXG 8
static Guest gs[MAXG];

// n threads that wait, in the order of their index, on the mutex / condition variable / arbiter
static void queue_up(int n, const int *prio, WaitKind kind) {
    set_word(&mword, 0); set_word(&kword, 0); set_word(&aword, 0);
    for (int i = 0; i < n; i++) {
        guest_new(&gs[i], prio ? prio[i] : 44);
        gs[i].id = i;
        if (kind == WAIT_MUTEX) set_word(&mword, OWNER | WAITERS_BIT);  // (the guest marks the word before it asks)
        if (kind == WAIT_CONDVAR) set_word(&mword, gs[i].h);            // (it holds the mutex when it waits)
        guest_start(&gs[i], kind == WAIT_MUTEX ? body_lock : kind == WAIT_CONDVAR ? body_cond : body_arb);
        parked(&gs[i], kind);
    }
}

// The mutex goes from thread to thread in the order `want`; each one returns from its wait owning it.
static void expect_owners(const int *want, int n, const char *what) {
    for (int k = 0; k < n; k++) {
        arbitrate_unlock();
        uint32_t owner = word(&mword) & ~WAITERS_BIT;
        int got = -1;
        for (int i = 0; i < MAXG; i++)
            if (gs[i].h == owner) got = i;
        CHECK(got == want[k], "%s: wake %d went to thread %d, expected %d", what, k, got, want[k]);
        guest_join(&gs[got]);
        CHECK(gs[got].result == OK, "%s: thread %d got %#x", what, got, gs[got].result);
    }
}

// The arbiter wakes exactly the threads `want` (any order among themselves: they are woken in one call).
static void expect_arb_woken(int nthreads, const int *want, int n, const char *what) {
    int woken = 0;
    pthread_mutex_lock(&g_klock);
    for (int i = 0; i < nthreads; i++)
        if (!gs[i].seen && gs[i].t->wait_kind == WAIT_NONE) woken |= 1 << i;
    pthread_mutex_unlock(&g_klock);
    int expected = 0;
    for (int k = 0; k < n; k++) expected |= 1 << want[k];
    CHECK(woken == expected, "%s: woke threads %#x (one bit each), expected %#x", what, woken, expected);
    for (int k = 0; k < n; k++) {
        gs[want[k]].seen = 1;
        guest_join(&gs[want[k]]);
        CHECK(gs[want[k]].result == OK, "%s: thread %d got %#x", what, want[k], gs[want[k]].result);
    }
}

// ---- 1. one priority: in order of arrival; several: the most urgent (lowest number) first
static void case_order(void) {
    static const int same[5] = {44, 44, 44, 44, 44}, mixed[5] = {44, 30, 44, 30, 20};
    static const int by_arrival[5] = {0, 1, 2, 3, 4}, by_prio[5] = {4, 1, 3, 0, 2};
    for (int m = 0; m < 2; m++) {
        const int *prio = m ? mixed : same, *want = m ? by_prio : by_arrival;
        queue_up(5, prio, WAIT_MUTEX);
        expect_owners(want, 5, m ? "mutex, mixed priorities" : "mutex, one priority");
        arbitrate_unlock();
        CHECK(word(&mword) == 0, "mutex word %#x after the last unlock", word(&mword));

        queue_up(5, prio, WAIT_CONDVAR);
        for (int k = 0; k < 5; k++) {
            set_word(&mword, 0);
            cond_signal(1);  // (mutex free: the woken thread owns it at once)
            int got = -1;
            for (int i = 0; i < 5; i++)
                if (gs[i].h == (word(&mword) & ~WAITERS_BIT)) got = i;
            CHECK(got == want[k], "condition variable, %s: signal %d woke thread %d, expected %d",
                  m ? "mixed priorities" : "one priority", k, got, want[k]);
            guest_join(&gs[got]);
        }
        CHECK(word(&kword) == 0, "key %#x with nobody left waiting", word(&kword));

        queue_up(5, prio, WAIT_ARBITER);
        for (int k = 0; k < 5; k++) {
            arb_signal(1);
            expect_arb_woken(5, &want[k], 1, m ? "arbiter, mixed priorities" : "arbiter, one priority");
        }
    }
}

// ---- 2. signal one, several, all
static void case_signal(void) {
    static const int order[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    queue_up(8, NULL, WAIT_CONDVAR);
    CHECK(word(&kword) == 1 && word(&mword) == 0, "key %#x mutex %#x with eight waiting", word(&kword), word(&mword));
    set_word(&mword, OWNER);
    cond_signal(1);
    expect_owners(order, 1, "signal one");
    for (int i = 1; i < 8; i++) CHECK(kind_of(&gs[i]) == WAIT_CONDVAR, "signal one also woke thread %d", i);
    CHECK(word(&kword) == 1, "key %#x after signalling one of eight", word(&kword));
    set_word(&mword, OWNER);
    cond_signal(3);
    expect_owners(order + 1, 3, "signal three");
    for (int i = 4; i < 8; i++) CHECK(kind_of(&gs[i]) == WAIT_CONDVAR, "signal three also woke thread %d", i);
    CHECK(word(&kword) == 1, "key %#x with four still waiting", word(&kword));
    set_word(&mword, OWNER);
    cond_signal(-1);
    CHECK(word(&kword) == 0, "key %#x after signalling all", word(&kword));
    expect_owners(order + 4, 4, "signal all");
    cond_signal(1);  // (nobody waiting)
    cond_signal(-1);
    CHECK(word(&kword) == 0 && g_waitlist == NULL, "signal with nobody waiting");

    queue_up(8, NULL, WAIT_ARBITER);
    arb_signal(1);
    expect_arb_woken(8, order, 1, "arbiter signal one");
    arb_signal(3);
    expect_arb_woken(8, order + 1, 3, "arbiter signal three");
    arb_signal(-1);
    expect_arb_woken(8, order + 4, 4, "arbiter signal all");

    // a count of 0 is "all" too
    queue_up(3, NULL, WAIT_CONDVAR);
    set_word(&mword, OWNER);
    cond_signal(0);
    CHECK(word(&kword) == 0, "key %#x after a signal with count 0", word(&kword));
    expect_owners(order, 3, "signal with count 0");
    queue_up(3, NULL, WAIT_ARBITER);
    arb_signal(0);
    expect_arb_woken(3, order, 3, "arbiter signal with count 0");
}

// ---- 3. CancelSynchronization ends a WaitSynchronization, and waits for one if the thread is in another wait
static void body_sync(Guest *g) { g->result = wait_sync(g->event, FOREVER); }
static void body_lock_then_sync(Guest *g) { body_lock(g); g->result2 = wait_sync(g->event, SECONDS(2)); }
static void body_cond_then_sync(Guest *g) { body_cond(g); g->result2 = wait_sync(g->event, SECONDS(2)); }
static void body_arb_then_sync(Guest *g) { body_arb(g); g->result2 = wait_sync(g->event, SECONDS(2)); }

static void cancel_during(WaitKind kind, const char *what) {
    uint32_t ev = new_event();
    set_word(&mword, 0); set_word(&kword, 0); set_word(&aword, 0);
    Guest *g = &gs[0];
    guest_new(g, 44);
    g->event = ev;
    if (kind == WAIT_MUTEX) set_word(&mword, OWNER | WAITERS_BIT);
    if (kind == WAIT_CONDVAR) set_word(&mword, g->h);
    guest_start(g, kind == WAIT_MUTEX ? body_lock_then_sync : kind == WAIT_CONDVAR ? body_cond_then_sync : body_arb_then_sync);
    parked(g, kind);
    cancel_sync(g->h);
    usleep(100000);  // (time for a kernel that ends the wait to do it)
    CHECK(kind_of(g) == kind && !guest_done(g), "%s: CancelSynchronization ended the wait (result %#x, mutex word %#x)",
          what, g->result, word(&mword));
    if (kind == WAIT_MUTEX) arbitrate_unlock();
    if (kind == WAIT_CONDVAR) cond_signal(1);
    if (kind == WAIT_ARBITER) arb_signal(1);
    guest_join(g);
    CHECK(g->result == OK, "%s: result %#x", what, g->result);
    if (kind != WAIT_ARBITER) CHECK(word(&mword) == g->h, "%s: mutex word %#x, the thread is %#x", what, word(&mword), g->h);
    CHECK(g->result2 == CANCELLED, "%s: the next WaitSynchronization got %#x, the cancel was lost", what, g->result2);
}

static void case_cancel(void) {
    uint32_t ev = new_event();
    Guest *g = &gs[0];
    guest_new(g, 44);
    g->event = ev;
    guest_start(g, body_sync);
    parked(g, WAIT_NONE);
    cancel_sync(g->h);
    guest_join(g);
    CHECK(g->result == CANCELLED, "a blocked WaitSynchronization got %#x", g->result);

    cancel_during(WAIT_MUTEX, "mutex");
    cancel_during(WAIT_CONDVAR, "condition variable");
    cancel_during(WAIT_ARBITER, "arbiter");

    static Guest self;
    guest_new(&self, 44);
    t_cur = self.t;
    uint32_t other = new_event();
    cancel_sync(self.h);  // before the thread waits at all
    CHECK(wait_sync(other, 0) == TIMED_OUT, "a poll with a cancel pending");  // (as Horizon: a poll leaves it)
    set_word(&mword, self.h);
    CHECK(cond_wait(self.h, 1000000) == TIMED_OUT, "a timed condition variable wait with a cancel pending");
    set_word(&aword, 0);
    CHECK(arb_wait(0, 1000000) == TIMED_OUT, "a timed arbiter wait with a cancel pending");
    CHECK(wait_sync(other, SECONDS(2)) == CANCELLED, "the cancel did not wait for WaitSynchronization");
    CHECK(wait_sync(other, 1000000) == TIMED_OUT, "one cancel ended two waits");
}

// ---- 4. woken at the last instant: what the waker said stands
static Guest self;
static void late_signal(void) { cond_signal(1); }
static void late_signal_mutex_held(void) { set_word(&mword, OWNER); cond_signal(1); }  // (another thread took it first)
static void late_signal_and_unlock(void) { late_signal_mutex_held(); arbitrate_unlock(); }
static void late_arb_signal(void) { arb_signal(1); }
static void late_cancel(void) { cancel_sync(self.h); }

static void case_last_instant(void) {
    guest_new(&self, 44);
    t_cur = self.t;

    set_word(&mword, self.h); set_word(&kword, 0);
    t_late = late_signal;
    uint32_t r = cond_wait(self.h, SECONDS(5));
    CHECK(r == OK && word(&mword) == self.h && word(&kword) == 0,
          "signalled with the mutex free: result %#x, mutex word %#x (thread %#x)", r, word(&mword), self.h);

    set_word(&mword, self.h);
    t_late = late_signal_and_unlock;
    r = cond_wait(self.h, SECONDS(5));
    CHECK(r == OK && word(&mword) == self.h, "signalled, then handed the mutex: result %#x, mutex word %#x", r, word(&mword));

    // signalled but still behind the mutex's owner: it was not woken yet, so it times out (as on Horizon)
    set_word(&mword, self.h);
    t_late = late_signal_mutex_held;
    r = cond_wait(self.h, SECONDS(5));
    CHECK(r == TIMED_OUT && word(&mword) == (OWNER | WAITERS_BIT) && g_waitlist == NULL,
          "signalled with the mutex held: result %#x, mutex word %#x", r, word(&mword));
    arbitrate_unlock();
    CHECK(word(&mword) == 0, "the thread that timed out was still queued on the mutex: word %#x", word(&mword));

    set_word(&aword, 0);
    t_late = late_arb_signal;
    r = arb_wait(0, SECONDS(5));
    CHECK(r == OK, "arbiter signal: result %#x (the signal is used up)", r);

    set_word(&mword, self.h);
    t_late = late_cancel;
    r = cond_wait(self.h, SECONDS(5));
    CHECK(r == TIMED_OUT, "cancel is not a wake of a condition variable wait: result %#x", r);
    CHECK(wait_sync(new_event(), SECONDS(2)) == CANCELLED, "that cancel was lost");

    // nobody wakes it: it times out, without the mutex, and leaves the queue
    set_word(&mword, self.h);
    r = cond_wait(self.h, 2000000);
    CHECK(r == TIMED_OUT && word(&mword) == 0 && g_waitlist == NULL, "plain timeout: result %#x", r);
    set_word(&aword, 0);
    r = arb_wait(0, 2000000);
    CHECK(r == TIMED_OUT && g_waitlist == NULL, "plain arbiter timeout: result %#x", r);
}

// ---- 5. a thousand rounds with eight threads, with cancels thrown in: nobody stays asleep
#define ROUNDS 1000
static int inside, arrived, generation, stop_cancelling, timeouts, cancels_seen;
static int agen, acount;

static void guest_mutex_lock(uint32_t tag) {
    for (;;) {
        uint32_t v = 0;
        if (__atomic_compare_exchange_n(&mword, &v, tag, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        if (!(v & WAITERS_BIT) &&
            !__atomic_compare_exchange_n(&mword, &v, v | WAITERS_BIT, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            continue;
        uint32_t r = arbitrate_lock(v & ~WAITERS_BIT, tag);
        CHECK(r == OK, "ArbitrateLock got %#x", r);
        if ((word(&mword) & ~WAITERS_BIT) == tag) break;
    }
    CHECK(__atomic_exchange_n(&inside, 1, __ATOMIC_SEQ_CST) == 0, "two threads hold the mutex");
}
static void guest_mutex_unlock(uint32_t tag) {
    __atomic_store_n(&inside, 0, __ATOMIC_SEQ_CST);
    uint32_t v = tag;
    if (__atomic_compare_exchange_n(&mword, &v, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
    arbitrate_unlock();
}
static void body_stress(Guest *g) {
    for (int round = 0; round < ROUNDS; round++) {
        // a barrier on the mutex and the condition variable
        guest_mutex_lock(g->h);
        int mine = generation;
        if (++arrived == MAXG) {
            arrived = 0;
            generation++;
            if (word(&kword)) {
                if (round % 3 == 0) cond_signal(-1);
                else if (round % 3 == 1) for (int i = 0; i < MAXG - 1; i++) cond_signal(1);
                else { cond_signal(3); cond_signal(-1); }
            }
        } else
            while (generation == mine) {
                __atomic_store_n(&inside, 0, __ATOMIC_SEQ_CST);
                uint32_t r = cond_wait(g->h, g->id == 0 ? 1000000 : FOREVER);
                if (r == OK) {
                    CHECK((word(&mword) & ~WAITERS_BIT) == g->h, "signalled without the mutex");
                    CHECK(__atomic_exchange_n(&inside, 1, __ATOMIC_SEQ_CST) == 0, "two threads hold the mutex");
                } else {
                    CHECK(r == TIMED_OUT && g->id == 0, "condition variable wait got %#x", r);
                    __atomic_add_fetch(&timeouts, 1, __ATOMIC_RELAXED);
                    guest_mutex_lock(g->h);
                }
            }
        guest_mutex_unlock(g->h);
        // and another on the address arbiter
        int ag = __atomic_load_n(&agen, __ATOMIC_SEQ_CST);
        if (__atomic_add_fetch(&acount, 1, __ATOMIC_SEQ_CST) == MAXG) {
            __atomic_store_n(&acount, 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&agen, ag + 1, __ATOMIC_SEQ_CST);
            set_word(&aword, (uint32_t)(ag + 1));
            arb_signal(-1);
        } else
            while (__atomic_load_n(&agen, __ATOMIC_SEQ_CST) == ag) {
                uint32_t r = arb_wait(ag, FOREVER);
                CHECK(r == OK || r == 0xFA01u /* the word had changed */, "arbiter wait got %#x", r);
                if (r != OK) sched_yield();
            }
        if (round % 16 == g->id && wait_sync(g->event, 1) == CANCELLED) __atomic_add_fetch(&cancels_seen, 1, __ATOMIC_RELAXED);
    }
}
static void *canceller(void *arg) {
    (void)arg;
    static __thread Cpu c;
    for (unsigned i = 0; !__atomic_load_n(&stop_cancelling, __ATOMIC_SEQ_CST); i++) {
        c.x[0] = gs[i % MAXG].h;
        rt_svc(&c, 0x19, 0);
        usleep(100);
    }
    return NULL;
}
static void case_stress(void) {
    uint32_t ev = new_event();
    for (int i = 0; i < MAXG; i++) {
        guest_new(&gs[i], 44);
        gs[i].id = i;
        gs[i].event = ev;
    }
    for (int i = 0; i < MAXG; i++) guest_start(&gs[i], body_stress);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, canceller, NULL) == 0, "pthread_create");
    for (int i = 0; i < MAXG; i++) guest_join(&gs[i]);
    __atomic_store_n(&stop_cancelling, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
    CHECK(generation == ROUNDS && agen == ROUNDS && g_waitlist == NULL, "rounds %d and %d of %d", generation, agen, ROUNDS);
    printf("  stress: %d threads, %d rounds, %d timed out waits, %d cancels taken by WaitSynchronization\n",
           MAXG, ROUNDS, timeouts, cancels_seen);
}

static void *watchdog(void *arg) {
    sleep((unsigned)(uintptr_t)arg);
    fprintf(stderr, "FAIL: %s: a thread stayed asleep (generation %d, arbiter round %d, mutex %#x, key %#x)\n", g_case,
            generation, agen, word(&mword), word(&kword));
    fflush(NULL);
    _exit(1);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } cases[] = {
        {"order", case_order}, {"signal", case_signal}, {"cancel", case_cancel},
        {"last-instant", case_last_instant}, {"stress", case_stress}};
    for (size_t i = 0; argc == 2 && i < sizeof cases / sizeof *cases; i++)
        if (!strcmp(argv[1], cases[i].name)) {
            g_case = cases[i].name;
            pthread_t th;
            CHECK(pthread_create(&th, NULL, watchdog, (void *)(uintptr_t)40) == 0, "pthread_create");
            cases[i].run();
            printf("ok: %s\n", g_case);
            return 0;
        }
    fprintf(stderr, "usage: %s order|signal|cancel|last-instant|stress\n", argv[0]);
    return 2;
}
