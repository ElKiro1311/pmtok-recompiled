// Fix 23b: race test of the chunk pool (uppool). 200000 batches of 1-40 chunks:
// each chunk marks its slot and adds its weight; after every batch we check that every chunk ran
// EXACTLY once (neither zero nor twice). 8 threads (7 workers + the one that helps and waits).
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "uppool.h"

#define BATCHES 200000
static int weight[UP_MAX_ITEMS];   // weight every chunk of the batch must add
static int sum[UP_MAX_ITEMS];   // each chunk writes ONLY its slot (no races in the test)
static int mark[UP_MAX_ITEMS];  // 1 if the chunk ran

static void doze(void) { struct timespec ts = {0, rand() % 400 * 1000 + 100}; nanosleep(&ts, NULL); }

static void chunk(void *p) {
    int i = (int)(size_t)p;
    if ((rand() % 1000) == 0) doze();  // deschedules once in a while (stresses the batch)
    mark[i] += 1;
    sum[i] += weight[i];
}

int main(void) {
    srand(12345);
    up_pool_start();
    long bad = 0, chunks_total = 0;
    for (int batch = 0; batch < BATCHES; batch++) {
        int n = 1 + rand() % 40;
        int expected = 0, summed = 0;
        for (int i = 0; i < n; i++) {
            weight[i] = 1 + i;
            mark[i] = 0;
            sum[i] = 0;
            expected += weight[i];
            up_enqueue(chunk, (void *)(size_t)i);
        }
        up_run_chunks(8);
        chunks_total += n;
        for (int i = 0; i < n; i++) {
            summed += sum[i];
            if (mark[i] != 1) { fprintf(stderr, "batch %d: chunk %d ran %d times\n", batch, i, mark[i]); if (++bad > 5) return 1; }
        }
        if (summed != expected) { fprintf(stderr, "batch %d: sum %d != %d\n", batch, summed, expected); if (++bad > 5) return 1; }
    }
    printf(bad ? "FAILURES: %ld\n" : "OK: %ld batches, %ld chunks, every chunk exactly once\n", bad ? bad : BATCHES, chunks_total);
    return bad != 0;
}
