// fix 23b: worker pool (7 + the calling thread = 8). A single mutex and two
// condition variables; all the state (n, next, done, shutdown) lives under the mutex, so there are no
// leftover tickets: a worker only wakes up when next < n of the ACTIVE batch, and the batch is closed
// before anyone can enqueue the next one (up_run_chunks does not return until done == n).
#include <pthread.h>
#include "uppool.h"
#include <stddef.h>

UpItem up_items[UP_MAX_ITEMS];
static int up_count;                 // chunks enqueued of the current batch (only the enqueuing thread touches the array)
static int up_n, up_next, up_done;   // state of the running batch, ALWAYS under up_lock
static pthread_mutex_t up_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c_trabajo = PTHREAD_COND_INITIALIZER;  // there is an item to run
static pthread_cond_t c_hecho = PTHREAD_COND_INITIALIZER;    // done == n
static pthread_t up_threads[N_UP_WORKERS];
static int up_started;
static int up_apagar;                // read only under the mutex

static void *up_worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&up_lock);
    for (;;) {
        while (!(up_apagar || up_next < up_n))
            pthread_cond_wait(&c_trabajo, &up_lock);
        if (up_apagar) break;
        int i = up_next++;               // never crosses batches: next >= n does not pass the wait
        pthread_mutex_unlock(&up_lock);
        up_items[i].fn(up_items[i].ctx);
        pthread_mutex_lock(&up_lock);
        if (++up_done == up_n && up_n)
            pthread_cond_signal(&c_hecho);
    }
    pthread_mutex_unlock(&up_lock);
    return NULL;
}

void up_pool_start(void) {
    if (up_started) return;
    up_started = 1;
    for (int i = 0; i < N_UP_WORKERS; i++)
        pthread_create(&up_threads[i], NULL, up_worker, NULL);
}

int up_pending(void) { return up_count; }

int up_chunks_enq;  // total chunk counter (only the uploading thread touches it)

void up_enqueue(UpChunkFn fn, void *ctx) {
    if (up_count >= UP_MAX_ITEMS) {  // no room: inline, nothing is deferred
        fn(ctx);
        return;
    }
    up_items[up_count].fn = fn;
    up_items[up_count].ctx = ctx;
    up_count++;
    up_chunks_enq++;
}

void up_run_chunks(int threads_n) {
    int n = up_count;
    if (!n) return;
    if (threads_n <= 1) {            // 1 thread: everything inline, as before the pool
        for (int i = 0; i < n; i++) up_items[i].fn(up_items[i].ctx);
        up_count = 0;
        return;
    }
    up_pool_start();
    pthread_mutex_lock(&up_lock);
    up_n = n; up_next = 0; up_done = 0;
    pthread_cond_broadcast(&c_trabajo);
    for (;;) {                       // the calling thread helps and waits
        if (up_next >= up_n) break;
        int i = up_next++;
        pthread_mutex_unlock(&up_lock);
        up_items[i].fn(up_items[i].ctx);
        pthread_mutex_lock(&up_lock);
        if (++up_done == up_n)
            pthread_cond_signal(&c_hecho);
    }
    while (up_done < up_n)
        pthread_cond_wait(&c_hecho, &up_lock);
        up_n = 0; up_next = 0;           // batch closed before returning: nobody touches old items
    pthread_mutex_unlock(&up_lock);
    up_count = 0;
}
