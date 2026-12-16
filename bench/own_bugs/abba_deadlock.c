// Lock-order inversion: thread 1 takes A then B, thread 2 takes B then A.
// Deadlocks only if each thread grabs its first lock before the other grabs
// its second. On failure the program hangs; the harness detects it by timeout.
#include <pthread.h>

static pthread_mutex_t A = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t B = PTHREAD_MUTEX_INITIALIZER;
static volatile int sink;

static void *t1(void *arg) {
    (void)arg;
    pthread_mutex_lock(&A);
    sink++;
    pthread_mutex_lock(&B);
    sink++;
    pthread_mutex_unlock(&B);
    pthread_mutex_unlock(&A);
    return NULL;
}

static void *t2(void *arg) {
    (void)arg;
    pthread_mutex_lock(&B);
    sink++;
    pthread_mutex_lock(&A);
    sink++;
    pthread_mutex_unlock(&A);
    pthread_mutex_unlock(&B);
    return NULL;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, NULL, t1, NULL);
    pthread_create(&b, NULL, t2, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    return 0;
}
