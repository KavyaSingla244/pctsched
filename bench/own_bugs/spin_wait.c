// NOT a bug. Thread A busy-waits on a flag that only thread B sets. Correct on
// any fair scheduler, but under strict priorities on one core, if A outranks
// B, A spins forever (livelock). This exercises the Phase 3 starvation guard;
// it must always exit 0.
#include <pthread.h>
#include <stdatomic.h>

static atomic_int flag;

static void *spinner(void *arg) {
    (void)arg;
    while (!atomic_load_explicit(&flag, memory_order_acquire))
        ;  // spin, never blocks in the kernel
    return NULL;
}

static void *setter(void *arg) {
    (void)arg;
    atomic_store_explicit(&flag, 1, memory_order_release);
    return NULL;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, NULL, spinner, NULL);
    pthread_create(&b, NULL, setter, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    return 0;
}
