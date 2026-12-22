// Exercise the wrapper's private ABI without loading Android or requiring CTS.
#include "../pthread_wrapper/libpthread.c"
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>

extern int apkenv_target_sdk_version;
int apkenv_target_sdk_version;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); abort(); } } while (0)
#define CHECK_ABORT(call) do { \
	pid_t child = fork(); \
	if (!child) { \
		close(STDERR_FILENO); \
		call; \
		_exit(0); \
	} \
	int status; \
	CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT); \
} while (0)
#define RUN(test) do { test(); puts("ok " #test); fflush(stdout); } while (0)

static bionic_mutex_t mutex;
static bionic_cond_t cond;
static pthread_barrier_t barrier;
static int count;
static bionic_rwlock_t rw;
static bionic_sem_t sem;
static int writers;

static void *race(void *unused)
{
	(void)unused;
	pthread_barrier_wait(&barrier);
	CHECK(!bionic_sem_post(&sem));
	CHECK(!bionic_pthread_rwlock_wrlock(&rw));
	writers++;
	CHECK(!bionic_pthread_rwlock_unlock(&rw));
	CHECK(!bionic_pthread_cond_signal(&cond));
	for (int i = 0; i < 1000; i++) {
		CHECK(!bionic_pthread_mutex_lock(&mutex));
		count++;
		CHECK(!bionic_pthread_mutex_unlock(&mutex));
	}
	return NULL;
}

static struct timespec after_ms(clockid_t clock, long ms)
{
	struct timespec t;
	CHECK(!clock_gettime(clock, &t));
	t.tv_nsec += ms % 1000 * 1000000;
	t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000;
	t.tv_nsec %= 1000000000;
	return t;
}

static void *stack_size(void *result)
{
	pthread_attr_t attr;
	void *base;
	CHECK(!pthread_getattr_np(pthread_self(), &attr) && !pthread_attr_getstack(&attr, &base, result));
	pthread_attr_destroy(&attr);
	return NULL;
}

static void stack_sizes(void)
{
	bionic_attr_t attr;
	bionic_pthread_t thread;
	size_t size = 256 * 1024 + 1, actual;
	CHECK(!bionic_pthread_attr_init(&attr) && !bionic_pthread_attr_setstacksize(&attr, size));
	CHECK(!bionic_pthread_create(&thread, &attr, stack_size, &actual));
	CHECK(!pthread_join((pthread_t)thread, NULL) && actual >= size);
	CHECK(!bionic_pthread_attr_setstacksize(&attr, -(size_t)sysconf(_SC_PAGESIZE)));
	CHECK(bionic_pthread_create(&thread, &attr, stack_size, &actual) == EAGAIN);
	CHECK(!bionic_pthread_attr_destroy(&attr));
}

static void attributes(void)
{
	bionic_attr_t attr;
	size_t size;
	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_setguardsize(&attr, 8192));
	CHECK(!bionic_pthread_attr_getguardsize(&attr, &size) && size == 8192);
	void *stack = malloc(1024 * 1024);
	void *base;
	CHECK(stack && !bionic_pthread_attr_setstack(&attr, stack, 1024 * 1024));
	CHECK(!bionic_pthread_attr_getstack(&attr, &base, &size));
	CHECK(base == stack && size == 1024 * 1024);
	CHECK(!bionic_pthread_attr_destroy(&attr));
	free(stack);

	bionic_condattr_t ca;
	clockid_t clock;
	CHECK(!bionic_pthread_condattr_init(&ca));
	CHECK(!bionic_pthread_condattr_setclock(&ca, CLOCK_MONOTONIC));
	CHECK(!bionic_pthread_condattr_getclock(&ca, &clock) && clock == CLOCK_MONOTONIC);
	CHECK(!bionic_pthread_condattr_destroy(&ca));
	bionic_mutexattr_t ma;
	int type;
	CHECK(!bionic_pthread_mutexattr_init(&ma));
	CHECK(!bionic_pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE));
	CHECK(!bionic_pthread_mutexattr_gettype(&ma, &type) && type == PTHREAD_MUTEX_RECURSIVE);
	CHECK(!bionic_pthread_mutexattr_destroy(&ma));
}

static bionic_once_t flag;
static bionic_key_t slot;
static int calls, destroyed;

static void once(void)
{
	calls++;
}

static void destroy(void *value)
{
	destroyed += value == &destroyed;
}

static int c11_thread(void *arg)
{
	bionic_call_once(&flag, once);
	CHECK(!bionic_tss_get(slot) && !bionic_tss_set(slot, &destroyed) && bionic_tss_get(slot) == &destroyed);
	CHECK(!bionic_mtx_lock(&mutex));
	count++;
	CHECK(!bionic_cnd_signal(&cond) && !bionic_mtx_unlock(&mutex));
	if (arg)
		bionic_thrd_exit(-7);
	return 42;
}

static void c11_threads(void)
{
	bionic_pthread_t thread;
	int result;
	CHECK(bionic_mtx_init(&mutex, 0) == THRD_ERROR);
	CHECK(!bionic_mtx_init(&mutex, MTX_TIMED | MTX_RECURSIVE) && !bionic_mtx_lock(&mutex) && !bionic_mtx_trylock(&mutex));
	CHECK(!bionic_mtx_unlock(&mutex) && !bionic_mtx_unlock(&mutex));
	bionic_mtx_destroy(&mutex);
	CHECK(!bionic_mtx_init(&mutex, MTX_PLAIN) && !bionic_mtx_lock(&mutex) && bionic_mtx_trylock(&mutex) == THRD_BUSY);
	struct timespec deadline = after_ms(CLOCK_REALTIME, 20);
	CHECK(bionic_mtx_timedlock(&mutex, &deadline) == THRD_TIMEDOUT);
	CHECK(!bionic_cnd_init(&cond) && !bionic_tss_create(&slot, destroy));
	CHECK(bionic_cnd_timedwait(&cond, &mutex, &deadline) == THRD_TIMEDOUT);
	count = 0;
	CHECK(!bionic_thrd_create(&thread, c11_thread, NULL));
	while (!count)
		CHECK(!bionic_cnd_wait(&cond, &mutex));
	CHECK(!bionic_mtx_unlock(&mutex) && !bionic_thrd_join(thread, &result) && result == 42);
	CHECK(!bionic_thrd_create(&thread, c11_thread, &thread));
	CHECK(!bionic_thrd_join(thread, &result) && result == -7);
	CHECK(calls == 1 && destroyed == 2);
	CHECK(!bionic_thrd_sleep(&(struct timespec){ 0, 1000 }, NULL) && bionic_thrd_equal(bionic_thrd_current(), bionic_thrd_current()));
	bionic_tss_delete(slot);

	bionic_key_t key = 0;
	CHECK(!bionic_pthread_getspecific(key) && bionic_pthread_setspecific(key, &key) == EINVAL);
	CHECK(bionic_pthread_key_delete(key) == EINVAL);
	CHECK(!bionic_pthread_key_create(&key, NULL) && key < 0);
	CHECK(!bionic_pthread_setspecific(key, &key) && bionic_pthread_getspecific(key) == &key);
	CHECK(!bionic_pthread_key_delete(key) && !bionic_pthread_getspecific(key));
	bionic_cnd_destroy(&cond);
	bionic_mtx_destroy(&mutex);
}

static bool passed(clockid_t clock, struct timespec deadline)
{
	struct timespec now = after_ms(clock, 0);
	return now.tv_sec > deadline.tv_sec || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec);
}

static void *hold(void *unused)
{
	(void)unused;
	CHECK(!bionic_pthread_mutex_lock(&mutex));
	CHECK(!bionic_pthread_rwlock_wrlock(&rw));
	pthread_barrier_wait(&barrier);
	pthread_barrier_wait(&barrier);
	CHECK(!bionic_pthread_rwlock_unlock(&rw));
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	return NULL;
}

// Each wait must end with the expected error and not before its deadline.
#define EXPIRES(clock, error, call) do { \
	struct timespec deadline = after_ms(clock, 20); \
	CHECK((call) == (error)); \
	CHECK(passed(clock, deadline)); \
} while (0)

static void timeouts(void)
{
	pthread_t thread;
	mutex = (bionic_mutex_t){0};
	rw = (bionic_rwlock_t){0};
	sem = (bionic_sem_t){0};
	cond = (bionic_cond_t){0};
	CHECK(!pthread_barrier_init(&barrier, NULL, 2));
	CHECK(!pthread_create(&thread, NULL, hold, NULL));
	pthread_barrier_wait(&barrier);

	EXPIRES(CLOCK_REALTIME, ETIMEDOUT, bionic_pthread_mutex_timedlock(&mutex, &deadline));
	EXPIRES(CLOCK_REALTIME, ETIMEDOUT, bionic_pthread_mutex_clocklock(&mutex, CLOCK_REALTIME, &deadline));
	EXPIRES(CLOCK_MONOTONIC, ETIMEDOUT, bionic_pthread_mutex_timedlock_monotonic_np(&mutex, &deadline));
	EXPIRES(CLOCK_MONOTONIC, EBUSY, bionic_pthread_mutex_lock_timeout_np(&mutex, 20));
	EXPIRES(CLOCK_REALTIME, ETIMEDOUT, bionic_pthread_rwlock_timedrdlock(&rw, &deadline));
	EXPIRES(CLOCK_REALTIME, ETIMEDOUT, bionic_pthread_rwlock_timedwrlock(&rw, &deadline));
	EXPIRES(CLOCK_MONOTONIC, ETIMEDOUT, bionic_pthread_rwlock_timedrdlock_monotonic_np(&rw, &deadline));
	EXPIRES(CLOCK_MONOTONIC, ETIMEDOUT, bionic_pthread_rwlock_timedwrlock_monotonic_np(&rw, &deadline));
	EXPIRES(CLOCK_REALTIME, -1, bionic_sem_timedwait(&sem, &deadline));
	CHECK(errno == ETIMEDOUT);
	EXPIRES(CLOCK_MONOTONIC, -1, bionic_sem_timedwait_monotonic_np(&sem, &deadline));
	CHECK(errno == ETIMEDOUT);

	CHECK(bionic_pthread_mutex_clocklock(&mutex, CLOCK_PROCESS_CPUTIME_ID, &(struct timespec){0}) == EINVAL);
	CHECK(bionic_pthread_rwlock_clockrdlock(&rw, CLOCK_MONOTONIC, &(struct timespec){0, -1}) == EINVAL);
	CHECK(bionic_pthread_rwlock_clockwrlock(&rw, CLOCK_MONOTONIC, &(struct timespec){0}) == ETIMEDOUT);

	pthread_barrier_wait(&barrier);
	CHECK(!pthread_join(thread, NULL));
	CHECK(!pthread_barrier_destroy(&barrier));

	struct timespec later = after_ms(CLOCK_MONOTONIC, 10000);
	CHECK(!bionic_pthread_mutex_timedlock_monotonic_np(&mutex, &later));
	EXPIRES(CLOCK_MONOTONIC, ETIMEDOUT, bionic_pthread_cond_timeout_np(&cond, &mutex, 20));
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	CHECK(!bionic_pthread_rwlock_timedwrlock_monotonic_np(&rw, &later));
	CHECK(!bionic_pthread_rwlock_unlock(&rw));
	CHECK(!bionic_sem_post(&sem));
	CHECK(!bionic_sem_clockwait(&sem, CLOCK_MONOTONIC, &later));

	CHECK(!bionic_sem_destroy(&sem));
	CHECK(!bionic_pthread_cond_destroy(&cond));
	CHECK(!bionic_pthread_rwlock_destroy(&rw));
	CHECK(!bionic_pthread_mutex_destroy(&mutex));

	const struct timespec forever = { sizeof(time_t) == 4 ? INT32_MAX : INT64_MAX, 999999999 };
	struct timespec end = deadline_after(CLOCK_MONOTONIC, &forever), real;
	CHECK(end.tv_sec == forever.tv_sec);
	CHECK(!convert_deadline(CLOCK_MONOTONIC, CLOCK_REALTIME, &(struct timespec){INT32_MAX, 0}, &real) && real.tv_sec >= INT32_MAX);
	CHECK(!convert_deadline(CLOCK_REALTIME, CLOCK_MONOTONIC, &(struct timespec){0}, &real) && !real.tv_sec && !real.tv_nsec);
}

static void *scheduler(void *policy)
{
	*(int *)policy = sched_getscheduler(0);
	return NULL;
}

static void scheduling(void)
{
	bionic_attr_t attr;
	bionic_pthread_t thread;
	int value, policy = -1;
	struct sched_param param = { .sched_priority = 0 };
	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_getinheritsched(&attr, &value) && value == BIONIC_PTHREAD_INHERIT_SCHED);
	CHECK(!bionic_pthread_attr_setinheritsched(&attr, BIONIC_PTHREAD_EXPLICIT_SCHED));
	CHECK(!bionic_pthread_create(&thread, &attr, scheduler, &policy));
	CHECK(!bionic_pthread_join(thread, NULL) && policy == SCHED_OTHER);
	CHECK(!bionic_pthread_attr_destroy(&attr));

	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_setschedpolicy(&attr, SCHED_FIFO));
	CHECK(!bionic_pthread_attr_getinheritsched(&attr, &value) && value == BIONIC_PTHREAD_EXPLICIT_SCHED);
	param.sched_priority = 1000; // no policy has this priority
	CHECK(!bionic_pthread_attr_setschedparam(&attr, &param));
	param.sched_priority = 0;
	CHECK(!bionic_pthread_attr_getschedparam(&attr, &param) && param.sched_priority == 1000);
#ifdef __LP64__
	CHECK(bionic_pthread_create(&thread, &attr, scheduler, &policy) == EINVAL);
#else
	policy = -1;
	CHECK(!bionic_pthread_create(&thread, &attr, scheduler, &policy));
	CHECK(!bionic_pthread_join(thread, NULL) && policy == SCHED_OTHER);
#endif
	CHECK(!bionic_pthread_attr_setinheritsched(&attr, BIONIC_PTHREAD_INHERIT_SCHED));
	CHECK(!bionic_pthread_create(&thread, &attr, scheduler, &policy) && !bionic_pthread_join(thread, NULL));
	CHECK(!bionic_pthread_attr_destroy(&attr));

	// Only a process with the permission for SCHED_FIFO can do this part.
	struct sched_param fifo = { .sched_priority = 2 };
	if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &fifo))
		return;
	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_setinheritsched(&attr, BIONIC_PTHREAD_EXPLICIT_SCHED));
	CHECK(!bionic_pthread_create(&thread, &attr, scheduler, &policy));
	CHECK(!bionic_pthread_join(thread, NULL) && policy == SCHED_OTHER);
	CHECK(!bionic_pthread_attr_destroy(&attr));
	fifo.sched_priority = 0;
	CHECK(!pthread_setschedparam(pthread_self(), SCHED_OTHER, &fifo));
}

static void lifetime(void)
{
	// bionic lets a caller destroy these objects without a previous initialization
	bionic_attr_t attr;
	memset(&attr, 0xa5, sizeof(attr));
	CHECK(!bionic_pthread_attr_destroy(&attr));
	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_destroy(&attr));
	CHECK(!bionic_pthread_attr_destroy(&attr));

	mutex = (bionic_mutex_t){0};
	CHECK(!bionic_pthread_mutex_destroy(&mutex));
	CHECK_ABORT(bionic_pthread_mutex_destroy(&mutex));
	CHECK_ABORT(bionic_pthread_mutex_lock(&mutex));
	apkenv_target_sdk_version = 0;
	CHECK(bionic_pthread_mutex_lock(&mutex) == EBUSY);
	apkenv_target_sdk_version = 31;
	cond = (bionic_cond_t){0};
	CHECK(!bionic_pthread_cond_destroy(&cond));
	CHECK(!bionic_pthread_cond_destroy(&cond));
	CHECK(bionic_pthread_cond_signal(&cond) == EINVAL);

	CHECK(!bionic_pthread_mutex_init(&mutex, NULL));
	CHECK(!bionic_pthread_mutex_lock(&mutex));
	CHECK(bionic_pthread_mutex_destroy(&mutex) == EBUSY);
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	CHECK(!bionic_pthread_mutex_destroy(&mutex));

#ifndef __LP64__
	CHECK(bionic_pthread_mutex_lock(NULL) == EINVAL && bionic_pthread_mutex_unlock(NULL) == EINVAL);
#endif

	CHECK(!bionic_sem_open("/x", 0) && errno == ENOSYS);
}

// bionic aligns the objects to 4 bytes on 64-bit targets too.
static void alignment(void)
{
	static _Alignas(16) int32_t memory[32];
	for (int i = 0; i < 4; i++) {
		bionic_mutex_t *m = (bionic_mutex_t *)&memory[i];
		bionic_cond_t *c = (bionic_cond_t *)m;
		bionic_sem_t *s = (bionic_sem_t *)m;
		bionic_rwlock_t *rw = (bionic_rwlock_t *)m;

		memset(memory, 0, sizeof(memory));
		memory[i] = PTHREAD_MUTEX_RECURSIVE << 14;
		CHECK(!bionic_pthread_mutex_lock(m) && !bionic_pthread_mutex_lock(m));
		CHECK(!bionic_pthread_mutex_unlock(m) && !bionic_pthread_mutex_unlock(m) && !bionic_pthread_mutex_destroy(m));
		CHECK_ABORT(bionic_pthread_mutex_lock(m));
		CHECK(!bionic_pthread_mutex_init(m, NULL) && !bionic_pthread_mutex_lock(m));
		CHECK(!bionic_pthread_mutex_unlock(m) && !bionic_pthread_mutex_destroy(m));

		memset(memory, 0, sizeof(memory));
		memory[i] = 2; // PTHREAD_COND_INITIALIZER_MONOTONIC_NP
		CHECK(!bionic_pthread_cond_signal(c) && ((struct host_cond *)HOST_COND(c))->clock == CLOCK_MONOTONIC);
		CHECK(!bionic_pthread_cond_destroy(c) && bionic_pthread_cond_signal(c) == EINVAL);
		CHECK(!bionic_pthread_cond_init(c, NULL) && !bionic_pthread_cond_signal(c) && !bionic_pthread_cond_destroy(c));

		memset(memory, 0, sizeof(memory));
		CHECK(!bionic_sem_post(s) && !bionic_sem_wait(s) && !bionic_sem_destroy(s));
		CHECK(!bionic_sem_init(s, 0, 1) && !bionic_sem_wait(s) && !bionic_sem_destroy(s));

		memset(memory, 0, sizeof(memory));
		CHECK(!bionic_pthread_rwlock_rdlock(rw) && !bionic_pthread_rwlock_unlock(rw) && !bionic_pthread_rwlock_destroy(rw));
	}
}

// The guest reserves the bionic size only, so a wrapper must not write behind it.
static void sizes(void)
{
	struct { bionic_rwlockattr_t attr; long guard; } ra = { .guard = 0x5a5a5a5a };
	int value;
	CHECK(!bionic_pthread_rwlockattr_init(&ra.attr));
	CHECK(!bionic_pthread_rwlockattr_getkind_np(&ra.attr, &value) && value == 0);
	CHECK(!bionic_pthread_rwlockattr_setkind_np(&ra.attr, 1));
	CHECK(bionic_pthread_rwlockattr_setkind_np(&ra.attr, 2) == EINVAL);
	CHECK(!bionic_pthread_rwlockattr_getkind_np(&ra.attr, &value) && value == 1);
	CHECK(!bionic_pthread_rwlockattr_setpshared(&ra.attr, PTHREAD_PROCESS_SHARED));
	CHECK(!bionic_pthread_rwlockattr_getpshared(&ra.attr, &value) && value == PTHREAD_PROCESS_SHARED);

	struct { bionic_rwlock_t lock; int guard; } guarded = { .guard = 0x5a5a5a5a };
	CHECK(!bionic_pthread_rwlock_init(&guarded.lock, &ra.attr));
	CHECK(!bionic_pthread_rwlock_rdlock(&guarded.lock));
	CHECK(bionic_pthread_rwlock_trywrlock(&guarded.lock) == EBUSY);
	CHECK(!bionic_pthread_rwlock_unlock(&guarded.lock));
	CHECK(!bionic_pthread_rwlock_destroy(&guarded.lock));
	CHECK(!bionic_pthread_rwlockattr_destroy(&ra.attr));
	CHECK(ra.guard == 0x5a5a5a5a && guarded.guard == 0x5a5a5a5a);

	bionic_attr_t attr;
	CHECK(!bionic_pthread_attr_init(&attr));
	CHECK(!bionic_pthread_attr_getinheritsched(&attr, &value) && value == BIONIC_PTHREAD_INHERIT_SCHED);
	CHECK(!bionic_pthread_attr_setinheritsched(&attr, BIONIC_PTHREAD_EXPLICIT_SCHED));
	CHECK(!bionic_pthread_attr_getinheritsched(&attr, &value) && value == BIONIC_PTHREAD_EXPLICIT_SCHED);
	CHECK(bionic_pthread_attr_setinheritsched(&attr, 2) == EINVAL);
	CHECK(bionic_pthread_attr_setscope(&attr, PTHREAD_SCOPE_PROCESS) == ENOTSUP);
	CHECK(!bionic_pthread_attr_destroy(&attr));
	CHECK(!bionic_pthread_getattr_np((bionic_pthread_t)pthread_self(), &attr));
	size_t size;
	void *base;
	char *frame = __builtin_frame_address(0);
	CHECK(!bionic_pthread_attr_getstack(&attr, &base, &size) && frame > (char *)base && frame < (char *)base + size);
	CHECK(!bionic_pthread_attr_destroy(&attr));
}

static void no_thread(void)
{
	struct sched_param param = {0};
	clockid_t clock;
	int policy;
	char name[16];
	CHECK(bionic_pthread_join(0, NULL) == ESRCH && bionic_pthread_detach(0) == ESRCH && bionic_pthread_kill(0, 0) == ESRCH);
	CHECK(bionic_pthread_getschedparam(0, &policy, &param) == ESRCH && bionic_pthread_setschedparam(0, 0, &param) == ESRCH);
	CHECK(bionic_pthread_setschedprio(0, 0) == ESRCH && bionic_pthread_getcpuclockid(0, &clock) == ESRCH);
	CHECK(bionic_pthread_setname_np(0, "name") == ENOENT && bionic_pthread_getname_np(0, name, sizeof(name)) == ENOENT);
	CHECK(bionic_pthread_gettid_np(0) == -1 && bionic_pthread_gettid_np((bionic_pthread_t)pthread_self()) == syscall(SYS_gettid));
	CHECK(!bionic_pthread_kill((bionic_pthread_t)pthread_self(), 0));
}

static void *return_at_once(void *unused)
{
	return unused;
}

// The address of a joined thread becomes valid again when a new thread gets it.
static void *reuse_addresses(void *unused)
{
	for (int i = 0; i < 2000; i++) {
		bionic_pthread_t thread;
		CHECK(!bionic_pthread_create(&thread, NULL, return_at_once, NULL));
		int ret = bionic_pthread_kill(thread, 0);
		CHECK(!ret || ret == ESRCH);
		CHECK(!bionic_pthread_join(thread, NULL));
	}
	return unused;
}

// The caller of pthread_join waits while this thread joins more threads than the wrapper remembers.
static void *join_many(void *unused)
{
	nanosleep(&(struct timespec){ 0, 50000000 }, NULL);
	return reuse_addresses(unused);
}

static void joined_threads(void)
{
	bionic_pthread_t busy;
	CHECK(!bionic_pthread_create(&busy, NULL, join_many, NULL));
	CHECK(!bionic_pthread_join(busy, NULL));
#ifndef __SANITIZE_THREAD__ // its own thread in the child gets the address
	CHECK_ABORT(bionic_pthread_kill(busy, 0));
	apkenv_target_sdk_version = 0;
	CHECK(bionic_pthread_kill(busy, 0) == ESRCH);
	apkenv_target_sdk_version = 31;
#endif
	bionic_pthread_t threads[4];
	for (size_t i = 0; i < ARRAY_SIZE(threads); i++)
		CHECK(!bionic_pthread_create(&threads[i], NULL, reuse_addresses, NULL));
	for (size_t i = 0; i < ARRAY_SIZE(threads); i++)
		CHECK(!bionic_pthread_join(threads[i], NULL));
#ifndef __SANITIZE_THREAD__ // its own thread in the child gets the address
	CHECK_ABORT(bionic_pthread_kill(threads[ARRAY_SIZE(threads) - 1], 0));
#endif
}

static bionic_barrier_t cycles;

static void *run_cycles(void *serial)
{
	for (int i = 0; i < 2000; i++) {
		int ret = bionic_pthread_barrier_wait(&cycles);
		CHECK(!ret || ret == PTHREAD_BARRIER_SERIAL_THREAD);
		if (ret)
			__atomic_fetch_add((int *)serial, 1, __ATOMIC_RELAXED);
	}
	return NULL;
}

static void barriers(void)
{
	pthread_t threads[4];
	int serial = 0;
	CHECK(!bionic_pthread_barrier_init(&cycles, NULL, ARRAY_SIZE(threads)));
	for (size_t i = 0; i < ARRAY_SIZE(threads); i++)
		CHECK(!pthread_create(&threads[i], NULL, run_cycles, &serial));
	for (size_t i = 0; i < ARRAY_SIZE(threads); i++)
		CHECK(!pthread_join(threads[i], NULL));
	CHECK(serial == 2000);
	CHECK(!bionic_pthread_barrier_destroy(&cycles) && bionic_pthread_barrier_destroy(&cycles) == EINVAL);
}

int main(void)
{
	apkenv_target_sdk_version = 31;
	RUN(no_thread);
	RUN(attributes);
	RUN(stack_sizes);
	RUN(timeouts);
	RUN(scheduling);
	RUN(lifetime);
	RUN(alignment);
	RUN(sizes);
	mutex = (bionic_mutex_t){0};
	CHECK(bionic_sem_init(&sem, 0, 0x40000000) == -1 && errno == EINVAL);
	CHECK(!bionic_sem_init(&sem, 0, 1));
	CHECK(!bionic_sem_wait(&sem));
	CHECK(bionic_sem_trywait(&sem) == -1 && errno == EAGAIN);
	CHECK(!bionic_sem_destroy(&sem));
	CHECK(!bionic_pthread_rwlock_init(&rw, NULL));
	CHECK(!bionic_pthread_rwlock_tryrdlock(&rw));
	CHECK(bionic_pthread_rwlock_trywrlock(&rw) == EBUSY);
	CHECK(!bionic_pthread_rwlock_unlock(&rw));
	CHECK(!bionic_pthread_rwlock_destroy(&rw));
	for (int i = 0; i < 5; i++) {
		cond = (bionic_cond_t){ .__private = { i == 1 || i == 3 ? 2 : 0 } };
		if (i == 4) {
			bionic_condattr_t attr;
			CHECK(!bionic_pthread_condattr_init(&attr));
			CHECK(!bionic_pthread_condattr_setclock(&attr, CLOCK_MONOTONIC));
			CHECK(!bionic_pthread_cond_init(&cond, &attr));
			CHECK(!bionic_pthread_condattr_destroy(&attr));
		}
		CHECK(!bionic_pthread_mutex_lock(&mutex));
		struct timespec deadline = after_ms(CLOCK_MONOTONIC, 20);
		int ret;
		if (i == 0)
			ret = bionic_pthread_cond_timedwait_monotonic_np(&cond, &mutex, &deadline);
		else if (i == 1)
			ret = bionic_pthread_cond_timedwait(&cond, &mutex, &deadline);
		else if (i == 4) {
			struct timespec real = after_ms(CLOCK_REALTIME, 20);
			ret = bionic_pthread_cond_clockwait(&cond, &mutex, CLOCK_REALTIME, &real);
		} else
			ret = bionic_pthread_cond_timedwait_relative_np(&cond, &mutex, &(struct timespec){0, 20000000});
		struct timespec now = after_ms(CLOCK_MONOTONIC, 0);
		CHECK(ret == ETIMEDOUT);
		CHECK(now.tv_sec > deadline.tv_sec || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec));
		CHECK(!bionic_pthread_mutex_unlock(&mutex));
		CHECK(!bionic_pthread_cond_destroy(&cond));
	}
	CHECK(!bionic_pthread_mutex_destroy(&mutex));

	puts("ok waits");

	mutex = (bionic_mutex_t){ .__private = { 1 << 14 } };
	CHECK(!bionic_pthread_mutex_lock(&mutex));
	CHECK(!bionic_pthread_mutex_trylock(&mutex));
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	CHECK(!bionic_pthread_mutex_destroy(&mutex));

	mutex = (bionic_mutex_t){ .__private = { 2 << 14 } };
	CHECK(!bionic_pthread_mutex_lock(&mutex));
	CHECK(bionic_pthread_mutex_lock(&mutex) == EDEADLK);
	CHECK(!bionic_pthread_mutex_unlock(&mutex));
	CHECK(!bionic_pthread_mutex_destroy(&mutex));

	puts("ok mutex_types");

	enum { N = 8 };
	pthread_t threads[N];
	CHECK(!pthread_barrier_init(&barrier, NULL, N));
	for (int round = 0; round < 32; round++) {
		mutex = (bionic_mutex_t){0};
		cond = (bionic_cond_t){0};
		count = writers = 0;
		for (int i = 0; i < N; i++)
			CHECK(!pthread_create(&threads[i], NULL, race, NULL));
		for (int i = 0; i < N; i++)
			CHECK(!pthread_join(threads[i], NULL));
		CHECK(count == N * 1000);
		int value;
		CHECK(!bionic_sem_getvalue(&sem, &value) && value == N);
		CHECK(!bionic_sem_destroy(&sem));
		CHECK(!bionic_pthread_rwlock_rdlock(&rw));
		CHECK(writers == N);
		CHECK(!bionic_pthread_rwlock_unlock(&rw));
		CHECK(!bionic_pthread_rwlock_destroy(&rw));
		CHECK(!bionic_pthread_mutex_destroy(&mutex));
		CHECK(!bionic_pthread_cond_destroy(&cond));
	}
	CHECK(!pthread_barrier_destroy(&barrier));
	puts("ok race");
	RUN(c11_threads);
	RUN(joined_threads);
	RUN(barriers);
	return 0;
}
