// Order violation: main publishes `cfg` *after* starting the worker. Thread
// start-up is slow enough that main almost always wins, so the worker's NULL
// dereference (SIGSEGV) is rare.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

struct config { int verbose; };
static struct config *volatile cfg;

static void *worker(void *arg) {
    (void)arg;
    if (cfg->verbose)   // BUG: may run before main assigns cfg
        puts("verbose");
    return NULL;
}

int main(void) {
    pthread_t w;
    pthread_create(&w, NULL, worker, NULL);
    struct config *c = malloc(sizeof *c);
    c->verbose = 0;
    cfg = c;            // published too late
    pthread_join(w, NULL);
    free(c);
    return 0;
}
