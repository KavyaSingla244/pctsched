/*
 * Regression target for the starvation guard (run under pctsched as root).
 *
 * Two "ring" threads hand a token back and forth through a condition
 * variable, each running only a few microseconds per turn, so neither ever
 * holds the CPU for starve_ns. A third "worker" thread needs ~60 ms of CPU
 * to finish. Once the worker has run 20 ms it is demoted to the lowest
 * priority, and from then on one ring thread is always runnable and outranks
 * it. A guard that only looks at how long the *runner* has run never fires,
 * the worker starves, and the sched_ext watchdog ejects the scheduler after
 * 5 s. With wait-time aging the ring threads are demoted too and the program
 * exits 0 in well under a second.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int turn;
static atomic_int done;

static double cpu_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void spin_us(int us)
{
	struct timespec a, b;

	clock_gettime(CLOCK_MONOTONIC, &a);
	do
		clock_gettime(CLOCK_MONOTONIC, &b);
	while ((b.tv_sec - a.tv_sec) * 1000000L + (b.tv_nsec - a.tv_nsec) / 1000 < us);
}

static void *ring(void *arg)
{
	int me = (int)(long)arg;

	pthread_mutex_lock(&mu);
	while (!atomic_load(&done)) {
		while (turn != me && !atomic_load(&done))
			pthread_cond_wait(&cv, &mu);
		if (atomic_load(&done))
			break;
		pthread_mutex_unlock(&mu);
		spin_us(20);
		pthread_mutex_lock(&mu);
		turn = 1 - me;
		pthread_cond_broadcast(&cv);
	}
	pthread_mutex_unlock(&mu);
	return NULL;
}

static void *worker(void *arg)
{
	volatile unsigned long x = 0;
	double start = cpu_ms();

	(void)arg;
	while (cpu_ms() - start < 60.0)
		for (int i = 0; i < 10000; i++)
			x += i;
	pthread_mutex_lock(&mu);
	atomic_store(&done, 1);
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mu);
	return NULL;
}

int main(void)
{
	pthread_t r0, r1, w;

	pthread_create(&r0, NULL, ring, (void *)0L);
	pthread_create(&r1, NULL, ring, (void *)1L);
	pthread_create(&w, NULL, worker, NULL);
	pthread_join(w, NULL);
	pthread_join(r0, NULL);
	pthread_join(r1, NULL);
	puts("starve_burst: worker finished");
	return 0;
}
