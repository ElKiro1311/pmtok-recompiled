// Kernel object types shared by kernel.c and the IPC/service layer.
#pragma once
#include <setjmp.h>

#include "rt.h"

#define STACK_BASE GUEST(0x7200000000ull)
#define STACK_SIZE 0x0040000000ull

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
    bool signaled;
    void (*destruct)(struct KObject *o);  // last reference gone: free what the object owns, then the object itself
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
    pthread_t host;
    uint64_t entry, tlr, id;
    uint32_t handle;
    int prio, core;
    bool cancel, in_sync_wait;
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint64_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    // in-place reboot (kernel_stop_threads): thread_main's setjmp point, where the thread unwinds to and ends
    jmp_buf unwind;
    bool started, finished;
    KThread *anext;        // every thread of this boot (g_klock)
};

typedef struct KSharedMem {
    KObject obj;
    uint64_t size, guest_addr;  // guest_addr: where the guest mapped it (0 if not mapped)
    void (*on_map)(struct KSharedMem *s);  // HLE owner fills initial contents
    void *owner;
} KSharedMem;

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle);

typedef struct {
    KObject obj;
    uint64_t addr, size;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
// An event the guest waits on: ONE handle (the readable end). The writable end never leaves the runtime - the
// runtime is the one that signals it - so it gets no handle of its own; the unclosed write handle stayed in the
// table for the whole session, one per event (row 10 of docs/LONG_SESSIONS.md). `owned`: the runtime keeps a
// reference of its own (it holds the pointer and signals it), released with kernel_event_release.
KEvent *kernel_create_event(uint32_t *handle, bool owned);
void kernel_event_release(KEvent *ev);
// The last reference of an object is gone (not with g_klock held: a service's teardown joins its threads).
void kernel_object_free(KObject *o);
KThread *kernel_current_thread(void);
uint64_t kernel_heap_size(void);  // bytes from HEAP_BASE set by SetHeapSize
uint64_t kernel_phys_mapped(void);  // physical bytes mapped by MapPhysicalMemory ([mem] line)
