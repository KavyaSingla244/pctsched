// Lost update: two threads do a non-atomic read-modify-write on a shared
// counter with no lock. A preemption between the load and the store loses an
// increment. With few iterations each thread usually finishes before the other
// starts, so the bug is rare under the default scheduler.
#include <stdlib.h>
#include <pthread.h>
#include <stdio.h>

#define ITERS 50
static volatile long counter;

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < ITERS; i++) {
        long tmp = counter;   // load
        tmp = tmp + 1;        // modify
        counter = tmp;        // store  <- preemption between load/store loses an update
    }
    return NULL;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, NULL, worker, NULL);
    pthread_create(&b, NULL, worker, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (counter != 2 * ITERS) {
        fprintf(stderr, "lost_update: counter=%ld expected=%d\n", counter, 2 * ITERS);
        abort();  // explicit: assert() vanishes under NDEBUG
    }
    return 0;
}
