// Deterministically stuck programs for tests/test_inspect.cpp:
//   hang_targets deadlock    two threads, each holding the lock the other wants
//   hang_targets lostwakeup  a thread waiting on a condition nobody signals
//   hang_targets spin        a thread spinning forever
//   hang_targets sleep       a thread in a long sleep (not stuck: has a timeout)
//   hang_targets segv        a thread dereferences NULL
//   hang_targets abort       a thread calls abort()
//   hang_targets ok          a thread does nothing; exit 0
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

pthread_mutex_t lock_a = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t lock_b = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t cond_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t ready_cond = PTHREAD_COND_INITIALIZER;
pthread_barrier_t barrier;
volatile int ready, sink;

__attribute__((noinline)) void *take_a_then_b(void *arg) {
    (void)arg;
    pthread_mutex_lock(&lock_a);
    pthread_barrier_wait(&barrier);
    pthread_mutex_lock(&lock_b);
    return NULL;
}
__attribute__((noinline)) void *take_b_then_a(void *arg) {
    (void)arg;
    pthread_mutex_lock(&lock_b);
    pthread_barrier_wait(&barrier);
    pthread_mutex_lock(&lock_a);
    return NULL;
}
__attribute__((noinline)) void *wait_for_ready(void *arg) {
    (void)arg;
    pthread_mutex_lock(&cond_lock);
    while (!ready) pthread_cond_wait(&ready_cond, &cond_lock);
    pthread_mutex_unlock(&cond_lock);
    return NULL;
}
__attribute__((noinline)) void *spin_forever(void *arg) {
    (void)arg;
    for (;;) sink++;
    return NULL;
}
__attribute__((noinline)) void *deref_null(void *arg) {
    int *volatile p = arg;  /* NULL */
    sink = *p;
    return NULL;
}
__attribute__((noinline)) void *call_abort(void *arg) {
    (void)arg;
    abort();
}
__attribute__((noinline)) void *do_nothing(void *arg) { return arg; }
__attribute__((noinline)) void *sleep_long(void *arg) {
    (void)arg;
    sleep(30);
    return NULL;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "deadlock";
    pthread_t a, b;
    if (!strcmp(mode, "deadlock")) {
        pthread_barrier_init(&barrier, NULL, 2);
        pthread_create(&a, NULL, take_a_then_b, NULL);
        pthread_create(&b, NULL, take_b_then_a, NULL);
        pthread_join(a, NULL);
        pthread_join(b, NULL);
    } else {
        void *(*fn)(void *) = !strcmp(mode, "lostwakeup") ? wait_for_ready
                              : !strcmp(mode, "spin")     ? spin_forever
                              : !strcmp(mode, "segv")     ? deref_null
                              : !strcmp(mode, "abort")    ? call_abort
                              : !strcmp(mode, "ok")       ? do_nothing
                                                          : sleep_long;
        pthread_create(&a, NULL, fn, NULL);
        pthread_join(a, NULL);
    }
    return 0;
}
