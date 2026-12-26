// Harness for Pithikos/C-Thread-Pool: one pool lifecycle per run.
// create -> add jobs -> wait -> destroy, a few times in a row (as a server or
// batch tool that makes a pool per request or per phase would). Built with AddressSanitizer so a
// use-after-free aborts (ASAN_OPTIONS=abort_on_error=1).
#include <stdio.h>
#include <stdlib.h>
#include "thpool.h"

static volatile int done;
static void job(void *arg) { __atomic_fetch_add(&done, (int)(long)arg, __ATOMIC_RELAXED); }

int main(int argc, char **argv) {
    int threads = argc > 1 ? atoi(argv[1]) : 2;
    int jobs = argc > 2 ? atoi(argv[2]) : 4;
    int rounds = argc > 3 ? atoi(argv[3]) : 3;
    for (int r = 0; r < rounds; r++) {
        threadpool pool = thpool_init(threads);
        for (int i = 0; i < jobs; i++) thpool_add_work(pool, job, (void *)1L);
        thpool_wait(pool);
        thpool_destroy(pool);
    }
    if (done != jobs * rounds) { fprintf(stderr, "lost jobs: %d of %d\n", done, jobs * rounds); abort(); }
    return 0;
}
