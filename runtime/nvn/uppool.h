// fix 23b: worker pool for the texture upload chunks. Mutex + two
// condition variables, ALL the state under the mutex (no semaphores, no atomics): the semaphore version
// left live tickets when the game thread also took items, and a worker that woke up
// late could run an item of the next batch (or bump done after the reset), with
// incomplete textures or random closes. Only one thread enqueues (the game thread uploads textures
// serially); if that changed, an outer mutex would be needed above this pool.
#pragma once

typedef void (*UpChunkFn)(void *);
typedef struct { UpChunkFn fn; void *ctx; } UpItem;

#define UP_MAX_ITEMS 512
#define N_UP_WORKERS 7  // + the game thread = 8 (spec: 6-8)

void up_pool_start(void);                    // creates the workers once (idempotent)
void up_enqueue(UpChunkFn fn, void *ctx);    // enqueues a chunk of the current batch; if there is no room it runs inline (nothing is deferred)
void up_run_chunks(int threads_n);           // runs the batch: the calling thread helps and waits; on return EVERYTHING is done
extern int up_chunks_enq;                    // total chunks enqueued (for the [subhash] log)
