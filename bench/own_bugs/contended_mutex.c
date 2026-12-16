// NOT a bug: a workload whose lock is always contended, so the flight
// recorder sees real futex WAIT/WAKE traffic and blocked periods. Four threads
// each take the lock 20 times and sleep 200us while holding it, so the others
// queue up on the futex.
#include <pthread.h>
#include <unistd.h>

#define THREADS 4
#define ITERS 20

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < ITERS; i++) {
        pthread_mutex_lock(&m);
        counter++;
        usleep(200);
        pthread_mutex_unlock(&m);
    }
    return NULL;
}

int main(void) {
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, worker, NULL);
    for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    return counter == THREADS * ITERS ? 0 : 1;
}
