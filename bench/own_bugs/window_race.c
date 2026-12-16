// Window-size sweep: the lost_update race with an adjustable delay between
// the load and the store, to measure how wide a race window each scheduler
// needs before it can find the bug.
//
//   window_race <window_ns> [iters]      (defaults: 0 ns, 50 iterations)
//
// The delay is a user-mode spin on clock_gettime (vDSO, no system call), so
// it adds no syscall steps. With window_ns = 0 this is lost_update exactly:
// a 4-instruction window, roughly a nanosecond.
#include <stdlib.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static volatile long counter;
static long window_ns;
static int iters = 50;

static long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

static void *worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < iters; i++) {
        long tmp = counter;  // load
        if (window_ns) {
            long end = now_ns() + window_ns;
            while (now_ns() < end)
                ;            // the race window
        }
        counter = tmp + 1;   // store  <- a preemption anywhere since the load loses an update
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc > 1) window_ns = atol(argv[1]);
    if (argc > 2) iters = atoi(argv[2]);
    pthread_t a, b;
    pthread_create(&a, NULL, worker, NULL);
    pthread_create(&b, NULL, worker, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (counter != 2L * iters) {
        fprintf(stderr, "window_race: counter=%ld expected=%ld\n", counter, 2L * iters);
        abort();  // explicit: assert() vanishes under NDEBUG
    }
    return 0;
}
