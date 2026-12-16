// Double free: both threads test-and-clear a shared pointer without a lock.
// If both read it before either clears it, the buffer is freed twice and glibc
// aborts ("free(): double free detected").
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static char *volatile shared;

static void *release(void *arg) {
    (void)arg;
    char *p = shared;   // read
    if (p) {
        shared = NULL;  // clear  <- the other thread can read in between
        free(p);
    }
    return NULL;
}

int main(void) {
    shared = malloc(64);
    memset(shared, 0, 64);
    pthread_t a, b;
    pthread_create(&a, NULL, release, NULL);
    pthread_create(&b, NULL, release, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    // Force glibc to notice a double free that landed in the tcache.
    void *x = malloc(64), *y = malloc(64);
    if (x == y) abort();
    free(x);
    free(y);
    return 0;
}
