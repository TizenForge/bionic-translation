// Costs of the pthread wrappers. Compare two revisions of libpthread.c on the same machine.
#include "../pthread_wrapper/libpthread.c"
#include <stdio.h>
#include <stdlib.h>
#ifdef __GLIBC__
#include <malloc.h>
#else
#define malloc_trim(pad)
#endif

enum { OBJECTS = 10000, ROUNDS = 5 };

static double now_ns(clockid_t clock)
{
	struct timespec t;
	clock_gettime(clock, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

static void *return_argument(void *arg)
{
	return arg;
}

static long statm(int field)
{
	long v[2] = {0};
	FILE *f = fopen("/proc/self/statm", "r");
	if (!f || fscanf(f, "%ld %ld", &v[0], &v[1]) != 2)
		abort();
	fclose(f);
	return v[field] * (sysconf(_SC_PAGESIZE) / 1024);
}

#define MEASURE(name, count, code) do { \
	double best = 1e300; \
	for (int r = 0; r < ROUNDS; r++) { \
		double start = now_ns(CLOCK_PROCESS_CPUTIME_ID); \
		for (int i = 0; i < (count); i++) { code; } \
		double ns = (now_ns(CLOCK_PROCESS_CPUTIME_ID) - start) / (count); \
		if (ns < best) \
			best = ns; \
	} \
	printf("%-24s %10.1f ns\n", name, best); \
} while (0)

#define MEMORY(name, objects, init, destroy) do { \
	malloc_trim(0); \
	long size = statm(0), resident = statm(1); \
	for (int i = 0; i < OBJECTS; i++) \
		init(&objects[i], NULL); \
	printf("%-24s %10ld kB resident %8ld kB mapped\n", name, statm(1) - resident, statm(0) - size); \
	for (int i = 0; i < OBJECTS; i++) \
		destroy(&objects[i]); \
} while (0)

static bionic_mutex_t mutexes[OBJECTS], mutex;
static bionic_cond_t conds[OBJECTS], cond;
static bionic_rwlock_t rwlocks[OBJECTS], rwlock;
static bionic_sem_t sem;

static void *contend(void *unused)
{
	(void)unused;
	for (int i = 0; i < 200000; i++) {
		bionic_pthread_mutex_lock(&mutex);
		bionic_pthread_mutex_unlock(&mutex);
	}
	return NULL;
}

int main(void)
{
	// fault in the guest objects, so that only the host objects count
	memset(mutexes, 0, sizeof(mutexes));
	memset(conds, 0, sizeof(conds));
	memset(rwlocks, 0, sizeof(rwlocks));
	__asm__ volatile("" ::: "memory");
	MEMORY("10000 mutexes", mutexes, bionic_pthread_mutex_init, bionic_pthread_mutex_destroy);
	MEMORY("10000 conditions", conds, bionic_pthread_cond_init, bionic_pthread_cond_destroy);
	MEMORY("10000 rwlocks", rwlocks, bionic_pthread_rwlock_init, bionic_pthread_rwlock_destroy);

	MEASURE("mutex init/destroy", 20000, bionic_mutex_t m; bionic_pthread_mutex_init(&m, NULL); bionic_pthread_mutex_destroy(&m));
	MEASURE("cond init/destroy", 20000, bionic_cond_t c; bionic_pthread_cond_init(&c, NULL); bionic_pthread_cond_destroy(&c));
	MEASURE("attr init/destroy", 20000, bionic_attr_t a; bionic_pthread_attr_init(&a); bionic_pthread_attr_destroy(&a));
	MEASURE("mutex lock/unlock", 1000000, bionic_pthread_mutex_lock(&mutex); bionic_pthread_mutex_unlock(&mutex));
	static pthread_mutex_t host_mutex = PTHREAD_MUTEX_INITIALIZER;
	MEASURE("host mutex lock/unlock", 1000000, pthread_mutex_lock(&host_mutex); pthread_mutex_unlock(&host_mutex));
	static pthread_key_t host_key;
	static bionic_key_t key;
	pthread_key_create(&host_key, NULL);
	bionic_pthread_key_create(&key, NULL);
	MEASURE("getspecific", 1000000, bionic_pthread_getspecific(key));
	MEASURE("host getspecific", 1000000, pthread_getspecific(host_key));
	MEASURE("cond signal", 1000000, bionic_pthread_cond_signal(&cond));
	bionic_pthread_rwlock_init(&rwlock, NULL);
	MEASURE("rwlock read/unlock", 1000000, bionic_pthread_rwlock_rdlock(&rwlock); bionic_pthread_rwlock_unlock(&rwlock));
	bionic_sem_init(&sem, 0, 0);
	MEASURE("sem post/wait", 1000000, bionic_sem_post(&sem); bionic_sem_wait(&sem));
	MEASURE("thread create/join", 5000, bionic_pthread_t t; bionic_pthread_create(&t, NULL, return_argument, NULL); bionic_pthread_join(t, NULL));

	pthread_t threads[4];
	double start = now_ns(CLOCK_MONOTONIC);
	for (int i = 0; i < 4; i++)
		pthread_create(&threads[i], NULL, contend, NULL);
	for (int i = 0; i < 4; i++)
		pthread_join(threads[i], NULL);
	printf("%-24s %10.1f ms\n", "4 threads, one mutex", (now_ns(CLOCK_MONOTONIC) - start) / 1e6);
	return 0;
}
