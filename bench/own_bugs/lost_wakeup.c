// Lost wakeup: the consumer checks the flag *outside* the lock, then waits.
// If the producer sets the flag and signals between the check and the wait,
// the signal is lost and the consumer sleeps forever (hang).
#include <pthread.h>

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static volatile int ready;

static void *consumer(void *arg) {
    (void)arg;
    if (!ready) {                    // BUG: unlocked check
        pthread_mutex_lock(&m);
        pthread_cond_wait(&cv, &m);  // BUG: no loop re-checking `ready`
        pthread_mutex_unlock(&m);
    }
    return NULL;
}

static void *producer(void *arg) {
    (void)arg;
    pthread_mutex_lock(&m);
    ready = 1;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&m);
    return NULL;
}

int main(void) {
    pthread_t c, p;
    pthread_create(&c, NULL, consumer, NULL);
    pthread_create(&p, NULL, producer, NULL);
    pthread_join(c, NULL);
    pthread_join(p, NULL);
    return 0;
}
