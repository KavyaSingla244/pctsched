// Check-then-act (atomicity violation): every access is locked, so this is NOT
// a data race and ThreadSanitizer stays silent. The balance check and the
// withdrawal are in separate critical sections, so two withdrawals can both
// pass the check and overdraw the account.
#include <stdlib.h>
#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static long balance = 100;

static int has_funds(long amt) {
    pthread_mutex_lock(&m);
    int ok = balance >= amt;
    pthread_mutex_unlock(&m);
    return ok;
}

static void debit(long amt) {
    pthread_mutex_lock(&m);
    balance -= amt;
    pthread_mutex_unlock(&m);
}

static void *withdraw(void *arg) {
    (void)arg;
    if (has_funds(80))   // check
        debit(80);       // act  <- the other thread can debit in between
    return NULL;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, NULL, withdraw, NULL);
    pthread_create(&b, NULL, withdraw, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (balance < 0) {
        fprintf(stderr, "toctou: balance=%ld\n", balance);
        abort();  // explicit: assert() vanishes under NDEBUG
    }
    return 0;
}
