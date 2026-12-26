// Oracle for "mutex operation on freed memory". ASan checks only accesses in
// code it instrumented; the lock-word writes of pthread_mutex_lock/unlock
// happen inside glibc. Linking with -Wl,--wrap=pthread_mutex_lock,--wrap=...
// routes the target's calls through these checks first.
#include <pthread.h>
#include <sanitizer/asan_interface.h>
#include <stdio.h>
#include <stdlib.h>

int __real_pthread_mutex_lock(pthread_mutex_t *m);
int __real_pthread_mutex_unlock(pthread_mutex_t *m);

static void check(pthread_mutex_t *m, const char *op) {
    if (__asan_address_is_poisoned(m)) {
        fprintf(stderr, "ERROR: %s on freed memory (mutex at %p)\n", op, (void *)m);
        __asan_describe_address(m);
        abort();
    }
}
int __wrap_pthread_mutex_lock(pthread_mutex_t *m) { check(m, "pthread_mutex_lock"); return __real_pthread_mutex_lock(m); }
int __wrap_pthread_mutex_unlock(pthread_mutex_t *m) { check(m, "pthread_mutex_unlock"); return __real_pthread_mutex_unlock(m); }
