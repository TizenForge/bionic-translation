#include <dirent.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <memory.h>
#include <linux/futex.h>
#include <mqueue.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <assert.h>
#include <limits.h>
#include <errno.h>
#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif
#include <stdlib.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <inttypes.h>
#include <stdio.h>
#include <sys/auxv.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <setjmp.h>

// The preprocessor of musl builds cannot parse __GLIBC_PREREQ, so this needs its own block.
#ifdef __GLIBC__
#define HAVE_CLOCKWAIT __GLIBC_PREREQ(2, 30)
#else
#define HAVE_CLOCKWAIT 0
#endif

// when __GLIBC__ (or some glibc specific symbol) is not defined, we're assuming musl; can't check to be sure because 🤡

#ifndef PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP {{PTHREAD_MUTEX_RECURSIVE}}
#endif

#ifndef PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP
#define PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP {{PTHREAD_MUTEX_ERRORCHECK}}
#endif

// bionic aligns the sem, mutex and cond objects to 4 bytes
#ifdef __LP64__
#define GUEST_ALIGNED __attribute__((packed, aligned(4)))
#else
#define GUEST_ALIGNED
#endif

typedef struct {
	union {
		struct {
			unsigned int count;
#ifdef __LP64__
			int __reserved[3];
#endif
		} bionic;
		sem_t *glibc;
	};
} GUEST_ALIGNED bionic_sem_t;

typedef struct {
	union {
		struct {
			uint32_t flags;
			void* stack_base;
			size_t stack_size;
			size_t guard_size;
			int32_t sched_policy;
			int32_t sched_priority;
#ifdef __LP64__
			char __reserved[16];
#endif
		} bionic;
		struct {
			pthread_attr_t *glibc;
			uintptr_t check; // ~glibc in an initialized object
			// The host refuses values that bionic stores, so these reach the host only in pthread_create.
			int32_t inherit; // BIONIC_PTHREAD_* + 1, or 0 if the application did not set it
			int32_t sched_policy;
			int32_t sched_priority;
			size_t main_stack_size; // the limit of the main thread, which can be too small for the host
		};
	};
} bionic_attr_t;

typedef struct {
	union {
#if defined(__LP64__)
		int32_t __private[10];
#else
		int32_t __private[1];
#endif
		pthread_mutex_t *glibc;
	};
} GUEST_ALIGNED bionic_mutex_t;

typedef struct {
	union {
		long __private;
		pthread_mutexattr_t glibc;
	};
} bionic_mutexattr_t;
_Static_assert(sizeof(bionic_mutexattr_t) == sizeof(long), "the host mutexattr does not fit");

// The host object fits, and zero is its static initializer. bionic aligns it to 4 bytes only.
typedef struct {
#if defined(__LP64__)
	int32_t __private[14];
#else
	int32_t __private[10];
#endif
} bionic_rwlock_t;
_Static_assert(sizeof(pthread_rwlock_t) <= sizeof(bionic_rwlock_t), "the host rwlock does not fit");

static const struct {
	bionic_mutex_t bionic;
	pthread_mutex_t glibc;
} bionic_mutex_init_map[] = {
	{ .bionic = {{{ ((PTHREAD_MUTEX_NORMAL & 3) << 14) }}}, .glibc = PTHREAD_MUTEX_INITIALIZER },
	{ .bionic = {{{ ((PTHREAD_MUTEX_RECURSIVE & 3) << 14) }}}, .glibc = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP },
	{ .bionic = {{{ ((PTHREAD_MUTEX_ERRORCHECK & 3) << 14) }}}, .glibc = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP },
};

typedef struct {
	union {
#if defined(__LP64__)
		int32_t __private[12];
#else
		int32_t __private[1];
#endif
		pthread_cond_t *glibc;
	};
} GUEST_ALIGNED bionic_cond_t;

typedef struct {
	union {
		long __private;
		pthread_condattr_t glibc;
	};
} bionic_condattr_t;
_Static_assert(sizeof(bionic_condattr_t) == sizeof(long), "the host condattr does not fit");

typedef int bionic_key_t;
_Static_assert(sizeof(bionic_key_t) == sizeof(pthread_key_t), "bionic_key_t and pthread_key_t size mismatch");

typedef int bionic_once_t;
_Static_assert(sizeof(bionic_once_t) == sizeof(pthread_once_t), "bionic_once_t and pthread_once_t size mismatch");

typedef long bionic_pthread_t; // seems to be 32bit on 32bit musl, 64bit everywhere else, which is why long happens to work
_Static_assert(sizeof(bionic_pthread_t) == sizeof(pthread_t), "bionic_pthread_t and pthread_t size mismatch");

typedef long bionic_rwlockattr_t; // bit 0: prefer writers, bit 1: shared between processes

struct bionic_pthread_cleanup_t {
	union {
		struct bionic_pthread_cleanup_t *prev;
#ifdef __GLIBC__
		__pthread_unwind_buf_t *glibc;
#else
		struct __ptcb *musl;
#endif
	};
	void (*routine)(void*);
	void *arg;
};

#define ARRAY_SIZE(x) (sizeof(x) / sizeof(x[0]))

static int target_sdk_version(void)
{
	int (*get_version)(void) = dlsym(RTLD_DEFAULT, "bionic_android_get_application_target_sdk_version");
	return get_version ? get_version() : 31;
}

// Android stops only the applications for a later version, and the version is unknown until the runtime sets it.
static bool is_strict_since(int version)
{
	const int *target = dlsym(RTLD_DEFAULT, "apkenv_target_sdk_version");
	return target && *target >= version;
}

__attribute__((noreturn, cold, format(printf, 1, 2))) static void fatal(const char *format, ...)
{
	char message[256];
	va_list ap;
	va_start(ap, format);
	int length = vsnprintf(message, sizeof(message), format, ap);
	va_end(ap);
	// The caller can hold the lock of a stream.
	if (write(STDERR_FILENO, message, length) < 0 || write(STDERR_FILENO, "\n", 1) < 0)
		abort();
	abort();
}

#ifdef __GLIBC__
/* glibc unwinds through a sigsetjmp buffer, which must stay in a live frame; bionic only runs the handlers in pthread_exit */
static __thread struct bionic_pthread_cleanup_t *cleanup_stack;

void bionic___pthread_cleanup_push(struct bionic_pthread_cleanup_t *c, void (*routine)(void*), void *arg)
{
	assert(c && routine);
	c->prev = cleanup_stack;
	c->routine = routine;
	c->arg = arg;
	cleanup_stack = c;
}

void bionic___pthread_cleanup_pop(struct bionic_pthread_cleanup_t *c, int execute)
{
	assert(c && c == cleanup_stack);
	cleanup_stack = c->prev;
	if (execute)
		c->routine(c->arg);
}

void bionic_pthread_exit(void *retval)
{
	while (cleanup_stack) {
		struct bionic_pthread_cleanup_t *c = cleanup_stack;
		cleanup_stack = c->prev;
		c->routine(c->arg);
	}
	pthread_exit(retval);
}
#else
void bionic___pthread_cleanup_push(struct bionic_pthread_cleanup_t *c, void (*routine)(void*), void *arg)
{
	assert(c && routine);
	c->musl = mmap(NULL, sizeof(struct __ptcb), PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	c->routine = routine;
	c->arg = arg;
	_pthread_cleanup_push(c->musl, routine, arg);
}

void bionic___pthread_cleanup_pop(struct bionic_pthread_cleanup_t *c, int execute)
{
	_pthread_cleanup_pop(c->musl, execute);
	munmap(c->musl, sizeof(struct __ptcb));
}
#endif

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

// AArch64 faults on a misaligned atomic access, so the pointer is at the first multiple of 8 in the object.
#ifdef __LP64__
#define HOST_SLOT(obj) ((void *)(((uintptr_t)(obj) + 7) & ~(uintptr_t)7))
#else
#define HOST_SLOT(obj) ((void *)(obj))
#endif
#define HOST(obj) (*(__typeof__((obj)->glibc) *)HOST_SLOT(obj))

// Every use of the host object depends on this address, so the CPU keeps the order without a barrier.
// ThreadSanitizer does not know address dependencies.
#ifdef __SANITIZE_THREAD__
#define LOAD_HOST(obj) __atomic_load_n(&HOST(obj), __ATOMIC_ACQUIRE)
#else
#define LOAD_HOST(obj) __atomic_load_n(&HOST(obj), __ATOMIC_RELAXED)
#endif

// An absolute time on one clock as the same moment on another clock. Returns EINVAL for an invalid time.
static int convert_deadline(clockid_t from, clockid_t to, const struct timespec *abs, struct timespec *result)
{
	struct timespec now, target;
	if ((from != CLOCK_REALTIME && from != CLOCK_MONOTONIC) || abs->tv_nsec < 0 || abs->tv_nsec >= 1000000000)
		return EINVAL;
	if (from == to) {
		*result = *abs;
		return 0;
	}
	if (clock_gettime(from, &now) || clock_gettime(to, &target))
		return errno;
	int64_t seconds = (int64_t)target.tv_sec + abs->tv_sec - now.tv_sec;
	long nanoseconds = target.tv_nsec + abs->tv_nsec - now.tv_nsec;
	if (nanoseconds < 0) {
		nanoseconds += 1000000000;
		seconds--;
	} else if (nanoseconds >= 1000000000) {
		nanoseconds -= 1000000000;
		seconds++;
	}
	if (seconds < 0)
		*result = (struct timespec){0};
	else if (sizeof(time_t) == 4 && seconds > INT32_MAX)
		*result = (struct timespec){INT32_MAX, 999999999};
	else
		*result = (struct timespec){seconds, nanoseconds};
	return 0;
}

static struct timespec deadline_after(clockid_t clock, const struct timespec *relative)
{
	struct timespec now;
	clock_gettime(clock, &now);
	now.tv_nsec += relative->tv_nsec;
	if (now.tv_nsec >= 1000000000) {
		now.tv_nsec -= 1000000000;
		now.tv_sec++;
	}
	if (__builtin_add_overflow(now.tv_sec, relative->tv_sec, &now.tv_sec))
		now.tv_sec = sizeof(time_t) == 4 ? INT32_MAX : INT64_MAX;
	return now;
}

static struct timespec deadline_after_ms(clockid_t clock, unsigned ms)
{
	return deadline_after(clock, &(struct timespec){ ms / 1000, ms % 1000 * 1000000L });
}

/* sem */

int bionic_sem_destroy(bionic_sem_t *obj)
{
	assert(obj);
	if (!HOST(obj))
		return 0;
	int ret = sem_destroy(HOST(obj));
	if (!ret) {
		free(HOST(obj));
		HOST(obj) = NULL;
	}
	return ret;
}

static int init_sem(bionic_sem_t *obj, bool lazy, int pshared, unsigned int value)
{
	sem_t *native = malloc(sizeof(*native));
	if (!native)
		return -1;
	if (sem_init(native, pshared, value)) {
		free(native);
		return -1;
	}
	sem_t *expected = NULL;
	if (!lazy) {
		HOST(obj) = native;
	} else if (!__atomic_compare_exchange_n(&HOST(obj), &expected, native, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
		sem_destroy(native);
		free(native);
	}
	return 0;
}

// Some Android libraries use a zero-initialized sem without an explicit init.
static int ensure_sem(bionic_sem_t *obj)
{
	if (LOAD_HOST(obj))
		return 0;
	return init_sem(obj, true, 0, 0);
}

#define BIONIC_SEM_VALUE_MAX 0x3fffffff

int bionic_sem_init(bionic_sem_t *obj, int pshared, unsigned int value)
{
	assert(obj);
	if (value > BIONIC_SEM_VALUE_MAX) {
		errno = EINVAL;
		return -1;
	}
	return init_sem(obj, false, pshared, value);
}

int bionic_sem_getvalue(bionic_sem_t *sem, int *value)
{
	if (ensure_sem(sem))
		return -1;
	return sem_getvalue(LOAD_HOST(sem), value);
}

int bionic_sem_post(bionic_sem_t *sem)
{
	assert(sem);
	if (ensure_sem(sem))
		return -1;
	return sem_post(LOAD_HOST(sem));
}

int bionic_sem_wait(bionic_sem_t *sem)
{
	assert(sem);
	if (ensure_sem(sem))
		return -1;
	for (;;) {
		if (!sem_wait(LOAD_HOST(sem)))
			return 0;
		if (errno != EINTR || target_sdk_version() >= 24)
			return -1;
	}
}

int bionic_sem_trywait(bionic_sem_t *sem)
{
	assert(sem);
	if (ensure_sem(sem))
		return -1;
	return sem_trywait(LOAD_HOST(sem));
}

int bionic_sem_timedwait(bionic_sem_t *sem, const struct timespec *abs_timeout)
{
	assert(sem);
	if (ensure_sem(sem))
		return -1;
	return sem_timedwait(LOAD_HOST(sem), abs_timeout);
}

int bionic_sem_clockwait(bionic_sem_t *sem, clockid_t clock, const struct timespec *abs_timeout)
{
	struct timespec deadline;
	int err = convert_deadline(clock, CLOCK_REALTIME, abs_timeout, &deadline);
	if (err) {
		errno = err;
		return -1;
	}
	return bionic_sem_timedwait(sem, &deadline);
}

int bionic_sem_timedwait_monotonic_np(bionic_sem_t *sem, const struct timespec *abs_timeout)
{
	return bionic_sem_clockwait(sem, CLOCK_MONOTONIC, abs_timeout);
}

// bionic has no named semaphores, and a host object is not a valid bionic_sem_t.
bionic_sem_t *bionic_sem_open(const char *name, int flags, ...)
{
	errno = ENOSYS;
	return NULL;
}

int bionic_sem_close(bionic_sem_t *sem)
{
	errno = ENOSYS;
	return -1;
}

int bionic_sem_unlink(const char *name)
{
	errno = ENOSYS;
	return -1;
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* rwlockattr: the host type is larger than the 32-bit bionic type */

int bionic_pthread_rwlockattr_init(bionic_rwlockattr_t *attr)
{
	*attr = 0;
	return 0;
}

int bionic_pthread_rwlockattr_destroy(bionic_rwlockattr_t *attr)
{
	*attr = -1;
	return 0;
}

int bionic_pthread_rwlockattr_setpshared(bionic_rwlockattr_t *attr, int pshared)
{
	if (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED)
		return EINVAL;
	*attr = (*attr & ~2L) | (pshared == PTHREAD_PROCESS_SHARED ? 2 : 0);
	return 0;
}

int bionic_pthread_rwlockattr_getpshared(const bionic_rwlockattr_t *attr, int *pshared)
{
	*pshared = *attr & 2 ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE;
	return 0;
}

int bionic_pthread_rwlockattr_setkind_np(bionic_rwlockattr_t *attr, int kind)
{
	if (kind != 0 && kind != 1)
		return EINVAL;
	*attr = (*attr & ~1L) | kind;
	return 0;
}

int bionic_pthread_rwlockattr_getkind_np(const bionic_rwlockattr_t *attr, int *kind)
{
	*kind = *attr & 1;
	return 0;
}

/* rwlock */

static pthread_rwlock_t *host_rwlock(bionic_rwlock_t *rwlock)
{
	assert(rwlock);
	return (pthread_rwlock_t *)rwlock;
}

int bionic_pthread_rwlock_init(bionic_rwlock_t *obj, const bionic_rwlockattr_t *attr)
{
	pthread_rwlockattr_t host;
	int ret = pthread_rwlockattr_init(&host);
	if (ret)
		return ret;
	if (attr) {
		pthread_rwlockattr_setpshared(&host, *attr & 2 ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE);
#ifdef __GLIBC__
		if (*attr & 1)
			pthread_rwlockattr_setkind_np(&host, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
#endif
	}
	ret = pthread_rwlock_init(host_rwlock(obj), &host);
	pthread_rwlockattr_destroy(&host);
	return ret;
}

int bionic_pthread_rwlock_destroy(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_destroy(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_rdlock(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_rdlock(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_unlock(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_unlock(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_wrlock(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_wrlock(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_tryrdlock(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_tryrdlock(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_trywrlock(bionic_rwlock_t *rwlock)
{
	return pthread_rwlock_trywrlock(host_rwlock(rwlock));
}

int bionic_pthread_rwlock_timedrdlock(bionic_rwlock_t *rwlock, const struct timespec *abs_timeout)
{
	return pthread_rwlock_timedrdlock(host_rwlock(rwlock), abs_timeout);
}

int bionic_pthread_rwlock_timedwrlock(bionic_rwlock_t *rwlock, const struct timespec *abs_timeout)
{
	return pthread_rwlock_timedwrlock(host_rwlock(rwlock), abs_timeout);
}

int bionic_pthread_rwlock_clockrdlock(bionic_rwlock_t *rwlock, clockid_t clock, const struct timespec *abs_timeout)
{
	struct timespec deadline;
	int err = convert_deadline(clock, CLOCK_REALTIME, abs_timeout, &deadline);
	return err ? err : pthread_rwlock_timedrdlock(host_rwlock(rwlock), &deadline);
}

int bionic_pthread_rwlock_clockwrlock(bionic_rwlock_t *rwlock, clockid_t clock, const struct timespec *abs_timeout)
{
	struct timespec deadline;
	int err = convert_deadline(clock, CLOCK_REALTIME, abs_timeout, &deadline);
	return err ? err : pthread_rwlock_timedwrlock(host_rwlock(rwlock), &deadline);
}

int bionic_pthread_rwlock_timedrdlock_monotonic_np(bionic_rwlock_t *rwlock, const struct timespec *abs_timeout)
{
	return bionic_pthread_rwlock_clockrdlock(rwlock, CLOCK_MONOTONIC, abs_timeout);
}

int bionic_pthread_rwlock_timedwrlock_monotonic_np(bionic_rwlock_t *rwlock, const struct timespec *abs_timeout)
{
	return bionic_pthread_rwlock_clockwrlock(rwlock, CLOCK_MONOTONIC, abs_timeout);
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* attr */

// bionic accepts pthread_attr_destroy for an object that was never initialized
static bool is_attr(const bionic_attr_t *attr)
{
	return attr && attr->glibc && attr->check == ~(uintptr_t)attr->glibc;
}

static int adopt_attr(bionic_attr_t *attr, pthread_attr_t *native, int ret)
{
	*attr = (bionic_attr_t){0};
	if (ret) {
		free(native);
		return ret;
	}
	attr->glibc = native;
	attr->check = ~(uintptr_t)native;
	return 0;
}

int bionic_pthread_attr_destroy(bionic_attr_t *attr)
{
	if (!is_attr(attr))
		return 0;
	int ret = pthread_attr_destroy(attr->glibc);
	free(attr->glibc);
	*attr = (bionic_attr_t){0};
	return ret;
}

int bionic_pthread_attr_init(bionic_attr_t *attr)
{
	assert(attr);
	pthread_attr_t *native = malloc(sizeof(*native));
	return adopt_attr(attr, native, native ? pthread_attr_init(native) : ENOMEM);
}

pid_t bionic_pthread_gettid_np(bionic_pthread_t thread);

#define BIONIC_MAIN_STACK_SIZE (8 * 1024 * 1024)

// Bionic reports the complete limit up to the end of the mapping.
static void set_main_stack(bionic_attr_t *attr)
{
	struct rlimit limit;
	FILE *maps = fopen("/proc/self/maps", "re");
	if (!maps)
		return;
	// The kernel puts these bytes above the first frame of the main thread.
	uintptr_t start = getauxval(AT_RANDOM), low, high = 0;
	char line[PATH_MAX + 128];
	while (fgets(line, sizeof(line), maps)) {
		if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR, &low, &high) == 2 && low <= start && start < high)
			break;
		high = 0;
	}
	fclose(maps);
	if (!high || getrlimit(RLIMIT_STACK, &limit))
		return;

	size_t size = limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur >= high ? BIONIC_MAIN_STACK_SIZE : limit.rlim_cur;
	size_t host_size = size < (size_t)PTHREAD_STACK_MIN ? (size_t)PTHREAD_STACK_MIN : size;
	if (!pthread_attr_setstack(attr->glibc, (void *)(high - host_size), host_size))
		attr->main_stack_size = size;
}

int bionic_pthread_getattr_np(bionic_pthread_t thread, bionic_attr_t *attr)
{
	assert(thread && attr);
	pthread_attr_t *native = malloc(sizeof(*native));
	int ret = adopt_attr(attr, native, native ? pthread_getattr_np((pthread_t)thread, native) : ENOMEM);
	struct sched_param param;
	int policy;
	if (!ret && !pthread_getschedparam((pthread_t)thread, &policy, &param)) {
		attr->sched_policy = policy;
		attr->sched_priority = param.sched_priority;
	}
	if (!ret && bionic_pthread_gettid_np(thread) == getpid())
		set_main_stack(attr);
	return ret;
}

int bionic_pthread_attr_setstack(bionic_attr_t *attr, void *stackaddr, size_t stacksize)
{
	assert(is_attr(attr));
	attr->main_stack_size = 0;
	return pthread_attr_setstack(attr->glibc, stackaddr, stacksize);
}

int bionic_pthread_attr_setguardsize(bionic_attr_t *attr, size_t size)
{
	assert(is_attr(attr));
	return pthread_attr_setguardsize(attr->glibc, size);
}

int bionic_pthread_attr_getguardsize(const bionic_attr_t *attr, size_t *size)
{
	assert(is_attr(attr));
	return pthread_attr_getguardsize(attr->glibc, size);
}

int bionic_pthread_attr_getstack(const bionic_attr_t *attr, void **stackaddr, size_t *stacksize)
{
	assert(is_attr(attr));
	int ret = pthread_attr_getstack(attr->glibc, stackaddr, stacksize);
	if (!ret && attr->main_stack_size) {
		*stackaddr = (char *)*stackaddr + *stacksize - attr->main_stack_size;
		*stacksize = attr->main_stack_size;
	}
	return ret;
}

#if defined(__LP64__)
#define BIONIC_PTHREAD_STACK_MIN 16384
#else
#define BIONIC_PTHREAD_STACK_MIN 8192
#endif

int bionic_pthread_attr_setstacksize(bionic_attr_t *attr, size_t stacksize)
{
	assert(is_attr(attr));
	if (stacksize < BIONIC_PTHREAD_STACK_MIN)
		return EINVAL;

	if (stacksize < PTHREAD_STACK_MIN)
		stacksize = PTHREAD_STACK_MIN;

	attr->main_stack_size = 0;
	return pthread_attr_setstacksize(attr->glibc, stacksize);
}

int bionic_pthread_attr_getstacksize(const bionic_attr_t *attr, size_t *stacksize)
{
	assert(is_attr(attr));
	if (attr->main_stack_size) {
		*stacksize = attr->main_stack_size;
		return 0;
	}
	return pthread_attr_getstacksize(attr->glibc, stacksize);
}

int bionic_pthread_attr_setschedpolicy(bionic_attr_t *attr, int policy)
{
	assert(is_attr(attr));
	attr->sched_policy = policy;
	return 0;
}

int bionic_pthread_attr_getschedpolicy(bionic_attr_t *attr, int *policy)
{
	assert(is_attr(attr));
	*policy = attr->sched_policy;
	return 0;
}

int bionic_pthread_attr_setschedparam(bionic_attr_t *attr, const struct sched_param *param)
{
	assert(is_attr(attr));
	attr->sched_priority = param->sched_priority;
	return 0;
}

int bionic_pthread_attr_getschedparam(bionic_attr_t *attr, struct sched_param *param)
{
	assert(is_attr(attr));
	param->sched_priority = attr->sched_priority;
	return 0;
}

int bionic_pthread_attr_setdetachstate(bionic_attr_t *attr, int detachstate)
{
	assert(is_attr(attr));
	return pthread_attr_setdetachstate(attr->glibc, detachstate);
}

int bionic_pthread_attr_getdetachstate(bionic_attr_t *attr, int *detachstate)
{
	assert(is_attr(attr));
	return pthread_attr_getdetachstate(attr->glibc, detachstate);
}

#define BIONIC_PTHREAD_EXPLICIT_SCHED 0
#define BIONIC_PTHREAD_INHERIT_SCHED 1

int bionic_pthread_attr_setinheritsched(bionic_attr_t *attr, int inherit)
{
	assert(is_attr(attr));
	if (inherit != BIONIC_PTHREAD_EXPLICIT_SCHED && inherit != BIONIC_PTHREAD_INHERIT_SCHED)
		return EINVAL;
	attr->inherit = inherit + 1;
	return 0;
}

int bionic_pthread_attr_getinheritsched(const bionic_attr_t *attr, int *inherit)
{
	assert(is_attr(attr));
	// Before Android P, a policy other than SCHED_OTHER was enough to make it explicit.
	if (attr->inherit)
		*inherit = attr->inherit - 1;
	else
		*inherit = attr->sched_policy != SCHED_OTHER ? BIONIC_PTHREAD_EXPLICIT_SCHED : BIONIC_PTHREAD_INHERIT_SCHED;
	return 0;
}

int bionic_pthread_attr_setscope(bionic_attr_t *attr, int scope)
{
	assert(is_attr(attr));
	return pthread_attr_setscope(attr->glibc, scope);
}

int bionic_pthread_attr_getscope(const bionic_attr_t *attr, int *scope)
{
	assert(is_attr(attr));
	return pthread_attr_getscope(attr->glibc, scope);
}

static pid_t host_tid(bionic_pthread_t thread)
{
	// The kernel ABI of a CPU clock has the complement of the thread identifier above the low three bits.
	clockid_t clock;
	return pthread_getcpuclockid((pthread_t)thread, &clock) ? -1 : ~(clock >> 3);
}

// The last threads that the guest joined. pthread_kill can run in a signal handler, so this has no lock.
static bionic_pthread_t ended[128];
static unsigned int ended_count, threads_in_creation;

static bool has_ended(bionic_pthread_t thread)
{
	for (size_t i = 0; i < ARRAY_SIZE(ended); i++) {
		if (__atomic_load_n(&ended[i], __ATOMIC_SEQ_CST) == thread)
			return true;
	}
	return false;
}

static void set_ended(bionic_pthread_t thread)
{
	unsigned int i = __atomic_fetch_add(&ended_count, 1, __ATOMIC_SEQ_CST) % ARRAY_SIZE(ended);
	__atomic_store_n(&ended[i], thread, __ATOMIC_SEQ_CST);
}

static void clear_ended(bionic_pthread_t thread)
{
	for (size_t i = 0; i < ARRAY_SIZE(ended); i++) {
		bionic_pthread_t expected = thread;
		__atomic_compare_exchange_n(&ended[i], &expected, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	}
}

// Applications pass 0 after a failed pthread_create, and some use a thread after pthread_join.
static bool is_invalid(bionic_pthread_t thread, const char *function)
{
	if (!thread || !has_ended(thread))
		return !thread;
	int saved_errno = errno;
	uintptr_t page = sysconf(_SC_PAGESIZE);
	bool mapped = !msync((void *)((uintptr_t)thread & -page), page, MS_ASYNC);
	bool dead = !mapped || host_tid(thread) <= 0;
	errno = saved_errno;
	// A new thread can have the address. pthread_create clears the entry before it decreases the counter.
	if (!dead || __atomic_load_n(&threads_in_creation, __ATOMIC_SEQ_CST) || !has_ended(thread))
		return false;
	if (is_strict_since(26))
		fatal("invalid pthread_t %p passed to %s", (void *)thread, function);
	return true;
}

#define THREAD_FUNCTION(name, error, parameters, ...) \
	int bionic_##name parameters { return is_invalid(thread, #name) ? error : name((pthread_t)thread, ##__VA_ARGS__); }
THREAD_FUNCTION(pthread_getcpuclockid, ESRCH, (bionic_pthread_t thread, clockid_t *clock), clock)
THREAD_FUNCTION(pthread_getschedparam, ESRCH, (bionic_pthread_t thread, int *policy, struct sched_param *param), policy, param)
THREAD_FUNCTION(pthread_setschedparam, ESRCH, (bionic_pthread_t thread, int policy, const struct sched_param *param), policy, param)
THREAD_FUNCTION(pthread_setschedprio, ESRCH, (bionic_pthread_t thread, int priority), priority)
THREAD_FUNCTION(pthread_setname_np, ENOENT, (bionic_pthread_t thread, const char *name), name)
THREAD_FUNCTION(pthread_getname_np, ENOENT, (bionic_pthread_t thread, char *name, size_t size), name, size)

pid_t bionic_pthread_gettid_np(bionic_pthread_t thread)
{
	pid_t tid = is_invalid(thread, "pthread_gettid_np") ? -1 : host_tid(thread);
	if (tid == -1)
		errno = ESRCH;
	return tid;
}

int bionic_pthread_kill(bionic_pthread_t thread, int sig)
{
	// Since version 2.34, glibc reports success for a thread that has exited.
	return !is_invalid(thread, "pthread_kill") && host_tid(thread) > 0 ? pthread_kill((pthread_t)thread, sig) : ESRCH;
}

// Bionic refuses to detach or join a thread while another thread joins it.
static struct join {
	bionic_pthread_t thread;
	pid_t tid; // a new thread can get the address of a thread that has ended
	bool is_reused;
	struct join *next;
} *joins;
static pthread_mutex_t joins_lock = PTHREAD_MUTEX_INITIALIZER;

static void lock_joins(void)
{
	pthread_mutex_lock(&joins_lock);
}

static void unlock_joins(void)
{
	pthread_mutex_unlock(&joins_lock);
}

static void reset_joins(void)
{
	joins = NULL;
	threads_in_creation = 0;
	pthread_mutex_init(&joins_lock, NULL);
}

__attribute__((constructor)) static void protect_joins(void)
{
	pthread_atfork(lock_joins, unlock_joins, reset_joins);
}

static void reuse_address(bionic_pthread_t thread)
{
	lock_joins();
	for (struct join *join = joins; join; join = join->next)
		join->is_reused |= join->thread == thread;
	clear_ended(thread);
	unlock_joins();
}

static bool has_join(bionic_pthread_t thread, pid_t tid)
{
	struct join *join = joins;
	while (join && (join->thread != thread || join->tid != tid))
		join = join->next;
	return join && tid > 0;
}

int bionic_pthread_join(bionic_pthread_t thread, void **result)
{
	if (is_invalid(thread, "pthread_join"))
		return ESRCH;
	struct join self = { .thread = thread, .tid = host_tid(thread) };
	lock_joins();
	if (has_join(thread, self.tid)) {
		unlock_joins();
		return EINVAL;
	}
	self.next = joins;
	joins = &self;
	unlock_joins();
	int ret = pthread_join((pthread_t)thread, result);
	lock_joins();
	struct join **p = &joins;
	while (*p != &self)
		p = &(*p)->next;
	*p = self.next;
	// A new thread can get the address before pthread_join returns.
	if (!ret && !self.is_reused)
		set_ended(thread);
	unlock_joins();
	return ret;
}

int bionic_pthread_detach(bionic_pthread_t thread)
{
	if (is_invalid(thread, "pthread_detach"))
		return ESRCH;
	lock_joins();
	int ret = joins && has_join(thread, host_tid(thread)) ? EINVAL : pthread_detach((pthread_t)thread);
	unlock_joins();
	return ret;
}

// Each thread of Android has a stack for its signal handlers, so that a handler can report a stack overflow.
#define SIGNAL_STACK_SIZE (sizeof(long) * 4096)

/* The start of pthread_internal_t of Android 12. */
struct android_thread {
	void *next, *previous;
	pid_t tid;
	uint32_t cached_pid : 31;
	uint32_t is_vforked : 1;
	pid_t *host_pid; // the copy of the process number in glibc before 2.25, or NULL
};

#if defined(__GLIBC__) && (defined(__arm__) || defined(__x86_64__))
#define HAS_ANDROID_THREAD 1
#define THREAD_SLOT 1

static ptrdiff_t host_pid_offset;
static struct android_thread main_thread;
static void *(*allocate_block)(void);
static void (*free_block)(void *block);
__attribute__((used)) static void (*use_block)(void *block, void *thread);

/* On ARM, glibc does not use its field "private" in this slot. On x86-64 only a separate thread pointer has the slot. */
static struct android_thread **thread_slot(void)
{
#if defined(__arm__)
	return (struct android_thread **)__builtin_thread_pointer() + THREAD_SLOT;
#else
	struct android_thread **pointer = NULL;
	if (use_block)
		__asm__("mov %%gs:0, %0" : "=r"(pointer));
	return pointer ? pointer + THREAD_SLOT : NULL;
#endif
}

/* glibc before 2.25 has its thread structure below the thread pointer, and getpid reads the process number there. */
static void find_host_pid(void)
{
	const pid_t process = syscall(SYS_getpid);
	const uint64_t all = ~UINT64_C(0);
	uint64_t old;
	if (strverscmp(gnu_get_libc_version(), "2.25") >= 0)
		return;
	syscall(SYS_rt_sigprocmask, SIG_SETMASK, &all, &old, sizeof(all));
	for (ptrdiff_t offset = -(ptrdiff_t)sizeof(pid_t); offset >= -1112 && !host_pid_offset; offset -= sizeof(pid_t)) {
		pid_t *word = (pid_t *)((char *)__builtin_thread_pointer() + offset);
		if (*word != process)
			continue;
		__atomic_store_n(word, process ^ 1, __ATOMIC_SEQ_CST);
		if (getpid() == (process ^ 1))
			host_pid_offset = offset;
		__atomic_store_n(word, process, __ATOMIC_SEQ_CST);
	}
	syscall(SYS_rt_sigprocmask, SIG_SETMASK, &old, NULL, sizeof(old));
}

/* The linker gives the calling thread, and then each new thread, a block with its own thread pointer for Android code. */
bool pthread_bio_set_thread_blocks(void *(*allocate)(void), void (*use)(void *, void *), void (*free)(void *))
{
	void *block = allocate();
	if (!block)
		return false;
	struct android_thread **slot = thread_slot();
	use(block, slot ? *slot : &main_thread);
	use_block = use;
	free_block = free;
	allocate_block = allocate;
	return true;
}

static void set_android_thread(struct android_thread *thread)
{
	pid_t *host_pid = host_pid_offset ? (pid_t *)((char *)__builtin_thread_pointer() + host_pid_offset) : NULL;
	if (thread)
		*thread = (struct android_thread){ .tid = syscall(SYS_gettid), .cached_pid = getpid(), .host_pid = host_pid };
	struct android_thread **slot = thread_slot();
	if (slot)
		*slot = thread;
}

static void reset_android_thread(void)
{
	struct android_thread **slot = thread_slot();
	set_android_thread(slot ? *slot : NULL);
}

__attribute__((constructor)) static void initialize_main_thread(void)
{
	find_host_pid();
	set_android_thread(&main_thread);
	pthread_atfork(NULL, NULL, reset_android_thread);
}

/* The child uses the stack of the parent, so the return address must stay in a register. */
#if defined(__arm__)
__asm__(
	".pushsection .text\n"
	".global bionic_vfork\n"
	".type bionic_vfork, %function\n"
	".arm\n"
	".balign 4\n"
	"bionic_vfork:\n"
	"	mrc p15, 0, r3, c13, c0, 3\n"
	"	ldr r3, [r3, #4]\n"
	"	mov r2, #0\n"
	"	cmp r3, #0\n"
	"	beq 1f\n"
	"	ldr r2, [r3, #16]\n"
	"	ldr r1, [r3, #12]\n"
	"	mov r0, #0x80000000\n"
	"	str r0, [r3, #12]\n"
	"1:	cmp r2, #0\n"
	"	ldrne r0, [r2]\n"
	"	rsbne r0, r0, #0\n"
	"	strne r0, [r2]\n"
	"	mov ip, r7\n"
	"	mov r7, #190\n"
	"	swi #0\n"
	"	mov r7, ip\n"
	"	cmp r0, #0\n"
	"	bxeq lr\n"
	"	cmp r3, #0\n"
	"	strne r1, [r3, #12]\n"
	"	cmp r2, #0\n"
	"	ldrne r1, [r2]\n"
	"	rsbne r1, r1, #0\n"
	"	strne r1, [r2]\n"
	"	cmn r0, #4096\n"
	"	bxls lr\n"
	"	b vfork_error\n"
	".size bionic_vfork, . - bionic_vfork\n"
	".popsection\n");
_Static_assert(SYS_vfork == 190, "bionic_vfork has this number");
_Static_assert(offsetof(struct android_thread, host_pid) == 16, "bionic_vfork uses this word and the word before it");
#else
__asm__(
	".pushsection .text\n"
	".global bionic_vfork\n"
	".type bionic_vfork, @function\n"
	"bionic_vfork:\n"
	"	cmpq $0, use_block(%rip)\n"
	"	je vfork@PLT\n"
	"	mov %gs:8, %rdx\n"
	"	test %rdx, %rdx\n"
	"	je vfork@PLT\n"
	"	mov 20(%rdx), %esi\n"
	"	movl $0x80000000, 20(%rdx)\n"
	"	pop %rdi\n"
	"	mov $58, %eax\n"
	"	syscall\n"
	"	push %rdi\n"
	"	test %eax, %eax\n"
	"	je 1f\n"
	"	mov %esi, 20(%rdx)\n"
	"	cmp $-4095, %rax\n"
	"	jae 2f\n"
	"1:	ret\n"
	"2:	mov %eax, %edi\n"
	"	jmp vfork_error\n"
	".size bionic_vfork, . - bionic_vfork\n"
	".popsection\n");
_Static_assert(SYS_vfork == 58, "bionic_vfork has this number");
_Static_assert(offsetof(struct android_thread, tid) == 16, "bionic_vfork uses the word after it");
#endif

__attribute__((used)) static pid_t vfork_error(int error)
{
	errno = -error;
	return -1;
}
#else
static void set_android_thread(struct android_thread *thread)
{
}
#endif

struct start {
	void *(*function)(void *);
	void *arg;
	void *memory;
	size_t size;
	struct android_thread thread;
	bool blocks_signal_32;
	void *block;
};

static uint64_t change_signal_32(int how)
{
	const uint64_t signal_32 = UINT64_C(1) << 31;
	uint64_t old = 0;
	syscall(SYS_rt_sigprocmask, how, &signal_32, &old, sizeof(old));
	return old & signal_32;
}

static pthread_key_t signal_stack_key;

static void free_signal_stack(void *value)
{
	const struct start start = *(struct start *)value;
	stack_t current;
	if (!sigaltstack(NULL, &current) && current.ss_sp == (char *)start.memory + getpagesize())
		sigaltstack(&(stack_t){ .ss_flags = SS_DISABLE }, NULL);
	set_android_thread(NULL);
	munmap(start.memory, start.size);
}

__attribute__((constructor)) static void create_signal_stack_key(void)
{
	pthread_key_create(&signal_stack_key, free_signal_stack);
}

static void *start_thread(void *value)
{
	struct start *start = value;
	char *stack = (char *)start->memory + getpagesize();
	pthread_setspecific(signal_stack_key, start);
	sigaltstack(&(stack_t){ .ss_sp = stack, .ss_size = (char *)start - stack }, NULL);
#if HAS_ANDROID_THREAD
	// the new thread still has the thread pointer of its parent
	if (start->block)
		use_block(start->block, &start->thread);
#endif
	set_android_thread(&start->thread);
	if (start->blocks_signal_32)
		change_signal_32(SIG_BLOCK);
	return start->function(start->arg);
}

static struct start *allocate_signal_stack(void *(*function)(void *), void *arg)
{
	const size_t page = getpagesize(), size = page + SIGNAL_STACK_SIZE;
	char *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (memory == MAP_FAILED)
		return NULL;
	if (mprotect(memory, page, PROT_NONE)) {
		munmap(memory, size);
		return NULL;
	}
	struct start *start = (struct start *)(memory + size) - 1;
	*start = (struct start){ .function = function, .arg = arg, .memory = memory, .size = size };
	return start;
}

static int create_host_thread(bionic_pthread_t *thread, const pthread_attr_t *attr, void *(*function)(void *), void *arg)
{
	struct start *start = allocate_signal_stack(function, arg);
	if (!start)
		return EAGAIN;
#if HAS_ANDROID_THREAD
	if (allocate_block && !(start->block = allocate_block())) {
		munmap(start->memory, start->size);
		return EAGAIN;
	}
#endif
	// the first pthread_create of glibc 2.34 and later opens signal 32, but Android keeps it blocked
	static bool is_signal_open;
	if (!__atomic_load_n(&is_signal_open, __ATOMIC_ACQUIRE)) {
		start->blocks_signal_32 = change_signal_32(SIG_BLOCK);
		if (!start->blocks_signal_32)
			change_signal_32(SIG_UNBLOCK);
	}
	const bool blocks_signal_32 = start->blocks_signal_32;
	__atomic_fetch_add(&threads_in_creation, 1, __ATOMIC_SEQ_CST);
	int ret = pthread_create((pthread_t *)thread, attr, start_thread, start);
	if (ret) {
#if HAS_ANDROID_THREAD
		if (start->block)
			free_block(start->block);
#endif
		munmap(start->memory, start->size);
	} else {
		reuse_address(*thread);
	}
	if (blocks_signal_32)
		change_signal_32(SIG_BLOCK);
	__atomic_store_n(&is_signal_open, true, __ATOMIC_RELEASE);
	__atomic_fetch_sub(&threads_in_creation, 1, __ATOMIC_SEQ_CST);
	return ret;
}

static int create_thread(bionic_pthread_t *thread, const bionic_attr_t *attr, const pthread_attr_t *native, void *(*start)(void *), void *arg)
{
	int inherit = BIONIC_PTHREAD_INHERIT_SCHED;
	if (attr)
		bionic_pthread_attr_getinheritsched(attr, &inherit);
	if (inherit == BIONIC_PTHREAD_EXPLICIT_SCHED) {
		pthread_attr_t explicit = *native;
		int ret = pthread_attr_setinheritsched(&explicit, PTHREAD_EXPLICIT_SCHED);
		if (!ret)
			ret = pthread_attr_setschedpolicy(&explicit, attr->sched_policy);
		if (!ret)
			ret = pthread_attr_setschedparam(&explicit, &(struct sched_param){ .sched_priority = attr->sched_priority });
		if (!ret)
			ret = create_host_thread(thread, &explicit, start, arg);
#ifdef __LP64__
		return ret;
#else
		// 32-bit bionic creates the thread even if the kernel refuses the scheduler attributes.
		if (ret != EPERM && ret != EINVAL)
			return ret;
#endif
	}
	return create_host_thread(thread, native, start, arg);
}

int bionic_pthread_create(bionic_pthread_t *thread, const bionic_attr_t *attr, void* (*start)(void*), void *arg)
{
	assert(thread && (!attr || is_attr(attr)));
	if (!attr)
		return create_thread(thread, NULL, NULL, start, arg);

	// glibc rounds the size down, and it returns EINVAL if the size is too large for the address space.
	pthread_attr_t native = *attr->glibc;
	size_t size, page = sysconf(_SC_PAGESIZE);
	pthread_attr_getstacksize(&native, &size);
	if (size > PTRDIFF_MAX)
		return EAGAIN;
	// Without a stack of the caller, glibc reports an end address of 0, and musl reports an error.
	void *stack;
	if (size % page && (pthread_attr_getstack(&native, &stack, &size) || !((uintptr_t)stack + size)))
		pthread_attr_setstacksize(&native, (size + page - 1) & -page);
	int ret = create_thread(thread, attr, &native, start, arg);
	// glibc 2.24 of Tizen 5.5 takes the guard from the stack, and it refuses a guard that is larger than the stack.
	size_t guard;
	if (ret == EINVAL && !pthread_attr_getguardsize(&native, &guard) && !pthread_attr_getstacksize(&native, &size) && guard >= size && size + guard > guard) {
		pthread_attr_setstacksize(&native, size + guard);
		ret = create_thread(thread, attr, &native, start, arg);
	}
	return ret;
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* notification threads with attributes of the guest */

static struct sigevent *event_to_host(const struct sigevent *event, struct sigevent *host)
{
	if (!event)
		return NULL;
	*host = *event;
	if (event->sigev_notify == SIGEV_THREAD && event->sigev_notify_attributes) {
		const bionic_attr_t *attr = (const bionic_attr_t *)event->sigev_notify_attributes;
		assert(is_attr(attr));
		host->sigev_notify_attributes = attr->glibc;
	}
	return host;
}

int bionic_timer_create(clockid_t clock, struct sigevent *event, timer_t *timer)
{
	struct sigevent host;
	// Newer kernels have more clocks than Android.
	if (clock > CLOCK_TAI) {
		errno = EINVAL;
		return -1;
	}
	return timer_create(clock, event_to_host(event, &host), timer);
}

int bionic_mq_notify(mqd_t queue, const struct sigevent *event)
{
	struct sigevent host;
	return mq_notify(queue, event_to_host(event, &host));
}

/* mutexattr */

int bionic_pthread_mutexattr_init(bionic_mutexattr_t *attr)
{
	assert(attr);
	return pthread_mutexattr_init(&attr->glibc);
}

int bionic_pthread_mutexattr_destroy(bionic_mutexattr_t *attr)
{
	assert(attr);
	return pthread_mutexattr_destroy(&attr->glibc);
}

int bionic_pthread_mutexattr_settype(bionic_mutexattr_t *attr, int type)
{
	assert(attr);
	return pthread_mutexattr_settype(&attr->glibc, type);
}

int bionic_pthread_mutexattr_gettype(const bionic_mutexattr_t *attr, int *type)
{
	assert(attr);
	return pthread_mutexattr_gettype(&attr->glibc, type);
}

int bionic_pthread_mutexattr_setpshared(bionic_mutexattr_t *attr, int pshared)
{
	assert(attr);
	return pthread_mutexattr_setpshared(&attr->glibc, pshared);
}

int bionic_pthread_mutexattr_getpshared(const bionic_mutexattr_t *attr, int *pshared)
{
	assert(attr);
	return pthread_mutexattr_getpshared(&attr->glibc, pshared);
}

int bionic_pthread_mutexattr_setprotocol(bionic_mutexattr_t *attr, int protocol)
{
	assert(attr);
	return pthread_mutexattr_setprotocol(&attr->glibc, protocol);
}

int bionic_pthread_mutexattr_getprotocol(const bionic_mutexattr_t *attr, int *protocol)
{
	assert(attr);
	return pthread_mutexattr_getprotocol(&attr->glibc, protocol);
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* mutex */

// 32-bit bionic returns EINVAL for a NULL mutex, because old applications need it. 64-bit bionic reads the address.
#ifdef __LP64__
#define CHECK_MUTEX(mutex)
#else
#define CHECK_MUTEX(mutex) if (!(mutex)) return EINVAL
#endif

// A mutex or a condition holds the bits of its static initializer until the first use, and DESTROYED at the end.
// The first page is never mapped, so these values cannot be addresses.
#define IS_TAG(value) __builtin_expect((uintptr_t)(value) < 0x10000, 0)
#define DESTROYED 0xffff

// The static initializer is in the first word, which is not part of a displaced pointer.
static uintptr_t static_tag(const void *obj, const void *host)
{
	return host || HOST_SLOT(obj) == obj ? (uintptr_t)host : *(const uint32_t *)obj;
}

struct host_mutex {
	pthread_mutex_t native;
	bool has_priority;
};

// A static mutex holds only the Bionic type bits until the first use. Publish
// only fully initialized objects, even when two threads race on the first lock.
static __attribute__((noinline, cold)) int init_static_mutex(bionic_mutex_t *mutex, pthread_mutex_t *initial, const char *function)
{
	uintptr_t tag = static_tag(mutex, initial);
	if (tag == DESTROYED) {
		if (is_strict_since(28))
			fatal("%s called on a destroyed mutex (%p)", function, (void *)mutex);
		return EBUSY;
	}
	for (size_t i = 0; i < ARRAY_SIZE(bionic_mutex_init_map); i++) {
		if (tag != (uintptr_t)bionic_mutex_init_map[i].bionic.__private[0])
			continue;

		pthread_mutex_t *m = calloc(1, sizeof(struct host_mutex));
		if (!m)
			return ENOMEM;
		memcpy(m, &bionic_mutex_init_map[i].glibc, sizeof(*m));
		if (!__atomic_compare_exchange_n(&HOST(mutex), &initial, m, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
			free(m);
		return 0;
	}
	return EINVAL;
}

// 32-bit Android has numbers for 65536 mutexes of this type.
enum { MAX_PRIORITY_MUTEXES = 65536 };
#ifdef __LP64__
static inline bool add_priority_mutex(void) { return true; }
static inline void remove_priority_mutex(void) { }
#else
static int priority_mutexes;

static bool add_priority_mutex(void)
{
	if (__atomic_fetch_add(&priority_mutexes, 1, __ATOMIC_RELAXED) < MAX_PRIORITY_MUTEXES)
		return true;
	__atomic_fetch_sub(&priority_mutexes, 1, __ATOMIC_RELAXED);
	return false;
}

static void remove_priority_mutex(void)
{
	__atomic_fetch_sub(&priority_mutexes, 1, __ATOMIC_RELAXED);
}
#endif

static inline int ensure_mutex(bionic_mutex_t *mutex, const char *function)
{
	pthread_mutex_t *host = LOAD_HOST(mutex);
	return IS_TAG(host) ? init_static_mutex(mutex, host, function) : 0;
}

int bionic_pthread_mutex_destroy(bionic_mutex_t *mutex)
{
	assert(mutex);
	if (HOST(mutex) == (void *)DESTROYED)
		return ensure_mutex(mutex, "pthread_mutex_destroy");
	if (!IS_TAG(HOST(mutex))) {
#ifndef __GLIBC__
		// musl destroys a locked mutex without an error
		if (pthread_mutex_trylock(HOST(mutex)) == EBUSY)
			return EBUSY;
#endif
		int ret = pthread_mutex_destroy(HOST(mutex));
		if (ret)
			return ret;
		if (((struct host_mutex *)HOST(mutex))->has_priority)
			remove_priority_mutex();
		free(HOST(mutex));
	}
	HOST(mutex) = (void *)DESTROYED;
	return 0;
}

int bionic_pthread_mutex_init(bionic_mutex_t *mutex, const bionic_mutexattr_t *attr)
{
	assert(mutex);
	int type = PTHREAD_MUTEX_NORMAL, shared = PTHREAD_PROCESS_PRIVATE, protocol = PTHREAD_PRIO_NONE;
	if (attr) {
		pthread_mutexattr_gettype(&attr->glibc, &type);
		pthread_mutexattr_getpshared(&attr->glibc, &shared);
		pthread_mutexattr_getprotocol(&attr->glibc, &protocol);
	}
	// Such a mutex has the contents of a static one.
	if (shared == PTHREAD_PROCESS_PRIVATE && protocol == PTHREAD_PRIO_NONE) {
		*mutex = (bionic_mutex_t){ .__private = { (type & 3) << 14 } };
		return 0;
	}

	bool has_priority = protocol == PTHREAD_PRIO_INHERIT;
	struct host_mutex *host = malloc(sizeof(*host));
	if (!host || (has_priority && !add_priority_mutex())) {
		free(host);
		return ENOMEM;
	}
	host->has_priority = has_priority;
	int ret = pthread_mutex_init(&host->native, &attr->glibc);
	if (ret) {
		if (has_priority)
			remove_priority_mutex();
		free(host);
		return ret;
	}
	*mutex = (bionic_mutex_t){0};
	HOST(mutex) = &host->native;
	return 0;
}

int
bionic_pthread_mutex_lock(bionic_mutex_t *mutex)
{
	CHECK_MUTEX(mutex);
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_lock");
	if (mutex_err)
		return mutex_err;
	return pthread_mutex_lock(LOAD_HOST(mutex));
}

int bionic_pthread_mutex_trylock(bionic_mutex_t *mutex)
{
	assert(mutex);
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_trylock");
	if (mutex_err)
		return mutex_err;
	return pthread_mutex_trylock(LOAD_HOST(mutex));
}

int bionic_pthread_mutex_unlock(bionic_mutex_t *mutex)
{
	CHECK_MUTEX(mutex);
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_unlock");
	if (mutex_err)
		return mutex_err;
	return pthread_mutex_unlock(LOAD_HOST(mutex));
}

static int lock_until(bionic_mutex_t *mutex, clockid_t clock, const struct timespec *abs_timeout, const char *function)
{
	assert(mutex);
	int err = ensure_mutex(mutex, function);
	struct timespec deadline;
	if (!err && clock != CLOCK_REALTIME) {
		err = convert_deadline(clock, CLOCK_REALTIME, abs_timeout, &deadline);
		abs_timeout = &deadline;
	}
	return err ? err : pthread_mutex_timedlock(LOAD_HOST(mutex), abs_timeout);
}

int bionic_pthread_mutex_timedlock(bionic_mutex_t *mutex, const struct timespec *abs_timeout)
{
	return lock_until(mutex, CLOCK_REALTIME, abs_timeout, "pthread_mutex_timedlock");
}

int bionic_pthread_mutex_clocklock(bionic_mutex_t *mutex, clockid_t clock, const struct timespec *abs_timeout)
{
	return lock_until(mutex, clock, abs_timeout, "pthread_mutex_clocklock");
}

int bionic_pthread_mutex_timedlock_monotonic_np(bionic_mutex_t *mutex, const struct timespec *abs_timeout)
{
	return lock_until(mutex, CLOCK_MONOTONIC, abs_timeout, "pthread_mutex_timedlock_monotonic_np");
}

int bionic_pthread_mutex_lock_timeout_np(bionic_mutex_t *mutex, unsigned ms)
{
	struct timespec deadline = deadline_after_ms(CLOCK_REALTIME, ms);
	int ret = lock_until(mutex, CLOCK_REALTIME, &deadline, "pthread_mutex_lock_timeout_np");
	return ret == ETIMEDOUT ? EBUSY : ret;
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* condattr */

int bionic_pthread_condattr_init(bionic_condattr_t *attr)
{
	assert(attr);
	return pthread_condattr_init(&attr->glibc);
}

int bionic_pthread_condattr_destroy(bionic_condattr_t *attr)
{
	assert(attr);
	return pthread_condattr_destroy(&attr->glibc);
}

int bionic_pthread_condattr_setclock(bionic_condattr_t *attr, clockid_t clock_id)
{
	assert(attr);
	return pthread_condattr_setclock(&attr->glibc, clock_id);
}

int bionic_pthread_condattr_getclock(const bionic_condattr_t *attr, clockid_t *clock_id)
{
	assert(attr);
	return pthread_condattr_getclock(&attr->glibc, clock_id);
}

int bionic_pthread_condattr_setpshared(bionic_condattr_t *attr, int pshared)
{
	assert(attr);
	return pthread_condattr_setpshared(&attr->glibc, pshared);
}

int bionic_pthread_condattr_getpshared(const bionic_condattr_t *attr, int *pshared)
{
	assert(attr);
	return pthread_condattr_getpshared(&attr->glibc, pshared);
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* cond */

// Older glibc lacks pthread_cond_clockwait and a getter for a live
// condition's clock. Keep it alongside the host object, outside the guest ABI.
// As in bionic, bit 0 of a condition shows that processes share it, and bit 1 shows CLOCK_MONOTONIC.
#define COND_FLAGS 3
#define HOST_COND(cond) ((pthread_cond_t *)((uintptr_t)LOAD_HOST(cond) & ~(uintptr_t)COND_FLAGS))

struct host_cond {
	pthread_cond_t native;
	clockid_t clock;
};

static __attribute__((noinline, cold)) int init_static_cond(bionic_cond_t *cond, pthread_cond_t *initial)
{
	// PTHREAD_COND_INITIALIZER_MONOTONIC_NP sets bit 1.
	uintptr_t tag = static_tag(cond, initial);
	if (tag && tag != 2)
		return EINVAL;

	struct host_cond *host = malloc(sizeof(*host));
	if (!host)
		return ENOMEM;
	host->clock = tag ? CLOCK_MONOTONIC : CLOCK_REALTIME;
	pthread_cond_t *c = &host->native;
	int ret;
	if (tag) {
		pthread_condattr_t attr;
		ret = pthread_condattr_init(&attr);
		if (!ret) {
			ret = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
			if (!ret)
				ret = pthread_cond_init(c, &attr);
			pthread_condattr_destroy(&attr);
		}
	} else {
		ret = pthread_cond_init(c, NULL);
	}
	if (ret || !__atomic_compare_exchange_n(&HOST(cond), &initial, (pthread_cond_t *)((uintptr_t)c | tag), false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
		if (!ret)
			pthread_cond_destroy(c);
		free(host);
	}
	return ret;
}

static inline int ensure_cond(bionic_cond_t *cond)
{
	pthread_cond_t *host = LOAD_HOST(cond);
	return IS_TAG(host) ? init_static_cond(cond, host) : 0;
}

int bionic_pthread_cond_destroy(bionic_cond_t *cond)
{
	assert(cond);
	if (!IS_TAG(HOST(cond))) {
		pthread_cond_t *native = HOST_COND(cond);
		int ret = pthread_cond_destroy(native);
		if (ret)
			return ret;
		free(native);
	}
	HOST(cond) = (void *)DESTROYED;
	return 0;
}

int bionic_pthread_cond_init(bionic_cond_t *cond, const bionic_condattr_t *attr)
{
	struct host_cond *host = malloc(sizeof(*host));
	if (!host)
		return ENOMEM;
	host->clock = CLOCK_REALTIME;
	int shared = PTHREAD_PROCESS_PRIVATE;
	int ret = attr ? pthread_condattr_getclock(&attr->glibc, &host->clock) : 0;
	if (attr && !ret)
		ret = pthread_condattr_getpshared(&attr->glibc, &shared);
	if (!ret)
		ret = pthread_cond_init(&host->native, attr ? &attr->glibc : NULL);
	if (ret) {
		free(host);
		return ret;
	}
	*cond = (bionic_cond_t){0};
	uintptr_t flags = (shared == PTHREAD_PROCESS_SHARED) | (host->clock == CLOCK_MONOTONIC) << 1;
	HOST(cond) = (pthread_cond_t *)((uintptr_t)&host->native | flags);
	return 0;
}

int bionic_pthread_cond_broadcast(bionic_cond_t *cond)
{
	assert(cond);
	int cond_err = ensure_cond(cond);
	if (cond_err)
		return cond_err;
	return pthread_cond_broadcast(HOST_COND(cond));
}

int bionic_pthread_cond_signal(bionic_cond_t *cond)
{
	assert(cond);
	int cond_err = ensure_cond(cond);
	if (cond_err)
		return cond_err;
	return pthread_cond_signal(HOST_COND(cond));
}

int
bionic_pthread_cond_wait(bionic_cond_t *cond, bionic_mutex_t *mutex) {
	assert(cond && mutex);
	int cond_err = ensure_cond(cond);
	if (cond_err)
		return cond_err;
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_unlock");
	if (mutex_err)
		return mutex_err;
	return pthread_cond_wait(HOST_COND(cond), LOAD_HOST(mutex));
}

int bionic_pthread_cond_clockwait(bionic_cond_t *cond, bionic_mutex_t *mutex, clockid_t clock_id, const struct timespec *abs_timeout) {
	assert(cond && mutex);
	int cond_err = ensure_cond(cond);
	if (cond_err)
		return cond_err;
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_unlock");
	if (mutex_err)
		return mutex_err;
#if HAVE_CLOCKWAIT
	return pthread_cond_clockwait(HOST_COND(cond), LOAD_HOST(mutex), clock_id, abs_timeout);
#else
	struct timespec deadline;
	int err = convert_deadline(clock_id, ((struct host_cond *)HOST_COND(cond))->clock, abs_timeout, &deadline);
	return err ? err : pthread_cond_timedwait(HOST_COND(cond), LOAD_HOST(mutex), &deadline);
#endif
}

int bionic_pthread_cond_timedwait(bionic_cond_t *cond, bionic_mutex_t *mutex, const struct timespec *abs_timeout)
{
	assert(cond && mutex);
	int cond_err = ensure_cond(cond);
	if (cond_err)
		return cond_err;
	int mutex_err = ensure_mutex(mutex, "pthread_mutex_unlock");
	if (mutex_err)
		return mutex_err;
	return pthread_cond_timedwait(HOST_COND(cond), LOAD_HOST(mutex), abs_timeout);
}

int bionic_pthread_cond_timedwait_relative_np(bionic_cond_t *cond, bionic_mutex_t *mutex, const struct timespec *reltime)
{
	assert(cond && mutex && reltime);
	if (reltime->tv_nsec < 0 || reltime->tv_nsec >= 1000000000)
		return EINVAL;
	struct timespec tv = deadline_after(CLOCK_MONOTONIC, reltime);
	return bionic_pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, &tv);
}

int bionic_pthread_cond_timeout_np(bionic_cond_t *cond, bionic_mutex_t *mutex, unsigned ms)
{
	struct timespec deadline = deadline_after_ms(CLOCK_MONOTONIC, ms);
	return bionic_pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, &deadline);
}

int bionic_pthread_cond_timedwait_monotonic_np(bionic_cond_t *cond, bionic_mutex_t *mutex, const struct timespec *abstime)
{
	assert(abstime);
	return bionic_pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, abstime);
}

int bionic_pthread_cond_timedwait_monotonic(bionic_cond_t *cond, bionic_mutex_t *mutex, const struct timespec *abstime)
{
	return bionic_pthread_cond_timedwait_monotonic_np(cond, mutex, abstime);
}

/* glibc 2.28 to 2.35 holds a lock during its fork handlers, so a handler there cannot call dlclose or pthread_atfork. */
struct fork_handler {
	void (*prepare)(void);
	void (*parent)(void);
	void (*child)(void);
	void *dso;
	bool removed;
	struct fork_handler *prev, *next;
};

static pthread_mutex_t fork_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static struct fork_handler *fork_first, *fork_last;
static unsigned fork_depth;
static struct fork_handler *host_fork_end;
static __thread bool in_guest_fork;

static void sweep_fork_handlers(void)
{
	if (fork_depth)
		return;
	for (struct fork_handler *h = fork_first, *next; h; h = next) {
		next = h->next;
		if (!h->removed)
			continue;
		*(h->prev ? &h->prev->next : &fork_first) = h->next;
		*(h->next ? &h->next->prev : &fork_last) = h->prev;
		free(h);
	}
}

/* The lock stays held until the handlers of the parent or the child finish. */
static struct fork_handler *prepare_fork(void)
{
	pthread_mutex_lock(&fork_lock);
	fork_depth++;
	struct fork_handler *end = fork_last;
	for (struct fork_handler *h = end; h; h = h->prev) {
		if (!h->removed && h->prepare)
			h->prepare();
	}
	return end;
}

/* A handler that the prepare handlers added comes after `end` and does not run. */
static void finish_fork(struct fork_handler *end, bool child)
{
	if (child) {
		/* The owner of the lock is the thread id of the parent. */
		fork_lock = (pthread_mutex_t)PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
		pthread_mutex_lock(&fork_lock);
	}
	for (struct fork_handler *h = end ? fork_first : NULL; h; h = h == end ? NULL : h->next) {
		void (*function)(void) = child ? h->child : h->parent;
		if (!h->removed && function)
			function();
	}
	fork_depth--;
	sweep_fork_handlers();
	pthread_mutex_unlock(&fork_lock);
}

static void host_fork_prepare(void)
{
	if (!in_guest_fork)
		host_fork_end = prepare_fork();
}

static void host_fork_parent(void)
{
	if (!in_guest_fork)
		finish_fork(host_fork_end, false);
}

static void host_fork_child(void)
{
	if (!in_guest_fork)
		finish_fork(host_fork_end, true);
}

static int host_fork_error;

static void register_host_fork(void)
{
	host_fork_error = pthread_atfork(host_fork_prepare, host_fork_parent, host_fork_child);
}

int bionic___register_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void), void *dso)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, register_host_fork);
	if (host_fork_error)
		return host_fork_error;
	struct fork_handler *h = malloc(sizeof(*h));
	if (!h)
		return ENOMEM;
	pthread_mutex_lock(&fork_lock);
	*h = (struct fork_handler){ .prepare = prepare, .parent = parent, .child = child, .dso = dso, .prev = fork_last };
	*(fork_last ? &fork_last->next : &fork_first) = h;
	fork_last = h;
	pthread_mutex_unlock(&fork_lock);
	return 0;
}

int bionic_pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
	return bionic___register_atfork(prepare, parent, child, NULL);
}

pid_t bionic_fork(void)
{
	struct fork_handler *end = prepare_fork();
	in_guest_fork = true;
	pid_t pid = fork();
	in_guest_fork = false;
	int error = errno;
	finish_fork(end, pid == 0);
	errno = error;
	return pid;
}

int bionic_clone(int (*fn)(void *), void *stack, int flags, void *arg, ...)
{
	if (fn && !stack) {
		errno = EINVAL;
		return -1;
	}

	int *parent_tid = NULL, *child_tid = NULL;
	void *tls = NULL;
	va_list args;
	va_start(args, arg);
	if (flags & (CLONE_PARENT_SETTID | CLONE_SETTLS | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID))
		parent_tid = va_arg(args, int *);
	if (flags & (CLONE_SETTLS | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID))
		tls = va_arg(args, void *);
	if (flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID))
		child_tid = va_arg(args, int *);
	va_end(args);

	if (fn)
		return clone(fn, (void *)((uintptr_t)stack & ~(uintptr_t)15), flags, arg, parent_tid, tls, child_tid);

	/* The host keeps the process and thread numbers in memory, and only its own fork corrects them in the child. */
	if (!stack && !(flags & ~(CLONE_PARENT_SETTID | CLONE_CHILD_SETTID | CSIGNAL)) && (flags & CSIGNAL) == SIGCHLD) {
		in_guest_fork = true;
		pid_t pid = fork();
		in_guest_fork = false;
		if (pid == 0 && (flags & CLONE_CHILD_SETTID))
			*child_tid = syscall(SYS_gettid);
		if (pid > 0 && (flags & CLONE_PARENT_SETTID))
			*parent_tid = pid;
		return pid;
	}

#ifdef __x86_64__
	return syscall(SYS_clone, flags, stack, parent_tid, child_tid, tls);
#else
	return syscall(SYS_clone, flags, stack, parent_tid, tls, child_tid);
#endif
}

void __cxa_finalize(void *dso);

void bionic___cxa_finalize(void *dso)
{
	__cxa_finalize(dso);
	if (!dso)
		return;
	pthread_mutex_lock(&fork_lock);
	for (struct fork_handler *h = fork_first; h; h = h->next)
		h->removed |= h->dso == dso;
	sweep_fork_handlers();
	pthread_mutex_unlock(&fork_lock);
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* barrier of Android 12, because pthread_barrier_destroy of glibc waits for the threads at the barrier */

typedef struct {
	uint32_t init_count; // 0 in a destroyed barrier
	uint32_t releasing; // 1 while the threads of a cycle leave the barrier
	uint32_t wait_count;
	uint32_t shared;
	uint32_t __reserved[4];
} bionic_barrier_t;

static void barrier_wait_while(bionic_barrier_t *barrier, uint32_t releasing)
{
	int saved_errno = errno;
	while (__atomic_load_n(&barrier->releasing, __ATOMIC_ACQUIRE) == releasing)
		syscall(SYS_futex, &barrier->releasing, barrier->shared ? FUTEX_WAIT : FUTEX_WAIT_PRIVATE, releasing, NULL);
	errno = saved_errno;
}

static void barrier_set(bionic_barrier_t *barrier, uint32_t releasing)
{
	// Another thread can destroy the barrier and release its memory after the store.
	int saved_errno = errno, operation = barrier->shared ? FUTEX_WAKE : FUTEX_WAKE_PRIVATE;
	__atomic_store_n(&barrier->releasing, releasing, __ATOMIC_RELEASE);
	syscall(SYS_futex, &barrier->releasing, operation, INT_MAX);
	errno = saved_errno;
}

int bionic_pthread_barrier_init(bionic_barrier_t *barrier, const pthread_barrierattr_t *attr, unsigned count)
{
	if (!count)
		return EINVAL;
	int shared = PTHREAD_PROCESS_PRIVATE;
	if (attr)
		pthread_barrierattr_getpshared(attr, &shared);
	*barrier = (bionic_barrier_t){ .init_count = count, .shared = shared == PTHREAD_PROCESS_SHARED };
	return 0;
}

int bionic_pthread_barrier_wait(bionic_barrier_t *barrier)
{
	barrier_wait_while(barrier, 1);
	uint32_t count = __atomic_load_n(&barrier->wait_count, __ATOMIC_RELAXED);
	do {
		if (count >= barrier->init_count)
			return EINVAL;
	} while (!__atomic_compare_exchange_n(&barrier->wait_count, &count, count + 1, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));

	bool last = count + 1 == barrier->init_count;
	if (!last)
		barrier_wait_while(barrier, 0);
	else if (count)
		barrier_set(barrier, 1);
	if (__atomic_fetch_sub(&barrier->wait_count, 1, __ATOMIC_RELEASE) == 1)
		barrier_set(barrier, 0);
	return last ? PTHREAD_BARRIER_SERIAL_THREAD : 0;
}

int bionic_pthread_barrier_destroy(bionic_barrier_t *barrier)
{
	if (!barrier->init_count)
		return EINVAL;
	barrier_wait_while(barrier, 1);
	if (__atomic_load_n(&barrier->wait_count, __ATOMIC_RELAXED))
		return EBUSY;
	barrier->init_count = 0;
	return 0;
}

/* The host gives out key 0, which an app also has in a static key before pthread_key_create. */
#define KEY_VALID (1u << 31)
#define BIONIC_PTHREAD_KEYS_MAX 128

static int key_count;

int bionic_pthread_key_create(bionic_key_t *key, void (*destructor)(void *))
{
	pthread_key_t host_key;
	int error = EAGAIN;
	if (__atomic_fetch_add(&key_count, 1, __ATOMIC_RELAXED) < BIONIC_PTHREAD_KEYS_MAX)
		error = pthread_key_create(&host_key, destructor);
	if (error)
		__atomic_fetch_sub(&key_count, 1, __ATOMIC_RELAXED);
	else
		*key = (bionic_key_t)(host_key | KEY_VALID);
	return error;
}

int bionic_pthread_key_delete(bionic_key_t key)
{
	int error = (unsigned int)key & KEY_VALID ? pthread_key_delete((unsigned int)key & ~KEY_VALID) : EINVAL;
	if (!error)
		__atomic_fetch_sub(&key_count, 1, __ATOMIC_RELAXED);
	return error;
}

void *bionic_pthread_getspecific(bionic_key_t key)
{
	if (__builtin_expect(!((unsigned int)key & KEY_VALID), 0))
		return NULL;
	return pthread_getspecific((unsigned int)key & ~KEY_VALID);
}

int bionic_pthread_setspecific(bionic_key_t key, const void *value)
{
	return (unsigned int)key & KEY_VALID ? pthread_setspecific((unsigned int)key & ~KEY_VALID, value) : EINVAL;
}

/* C11 threads: bionic defines their types as the pthread types */

enum { THRD_SUCCESS, THRD_BUSY, THRD_ERROR, THRD_NOMEM, THRD_TIMEDOUT };
enum { MTX_PLAIN = 1, MTX_RECURSIVE = 2, MTX_TIMED = 4 };

static int thrd_result(int error)
{
	switch (error) {
	case 0: return THRD_SUCCESS;
	case EBUSY: return THRD_BUSY;
	case ENOMEM: return THRD_NOMEM;
	case ETIMEDOUT: return THRD_TIMEDOUT;
	default: return THRD_ERROR;
	}
}

int bionic_mtx_init(bionic_mutex_t *mutex, int type)
{
	int kind = type & ~MTX_RECURSIVE;
	if (kind != MTX_PLAIN && kind != MTX_TIMED)
		return THRD_ERROR;
	bionic_mutexattr_t attr;
	bionic_pthread_mutexattr_init(&attr);
	bionic_pthread_mutexattr_settype(&attr, type & MTX_RECURSIVE ? PTHREAD_MUTEX_RECURSIVE : PTHREAD_MUTEX_NORMAL);
	return thrd_result(bionic_pthread_mutex_init(mutex, &attr));
}

void bionic_mtx_destroy(bionic_mutex_t *mutex)
{
	bionic_pthread_mutex_destroy(mutex);
}

int bionic_mtx_lock(bionic_mutex_t *mutex)
{
	return thrd_result(bionic_pthread_mutex_lock(mutex));
}

int bionic_mtx_trylock(bionic_mutex_t *mutex)
{
	return thrd_result(bionic_pthread_mutex_trylock(mutex));
}

int bionic_mtx_timedlock(bionic_mutex_t *mutex, const struct timespec *abs_timeout)
{
	return thrd_result(bionic_pthread_mutex_timedlock(mutex, abs_timeout));
}

int bionic_mtx_unlock(bionic_mutex_t *mutex)
{
	return thrd_result(bionic_pthread_mutex_unlock(mutex));
}

int bionic_cnd_init(bionic_cond_t *cond)
{
	return thrd_result(bionic_pthread_cond_init(cond, NULL));
}

void bionic_cnd_destroy(bionic_cond_t *cond)
{
	bionic_pthread_cond_destroy(cond);
}

int bionic_cnd_signal(bionic_cond_t *cond)
{
	return thrd_result(bionic_pthread_cond_signal(cond));
}

int bionic_cnd_broadcast(bionic_cond_t *cond)
{
	return thrd_result(bionic_pthread_cond_broadcast(cond));
}

int bionic_cnd_wait(bionic_cond_t *cond, bionic_mutex_t *mutex)
{
	return thrd_result(bionic_pthread_cond_wait(cond, mutex));
}

int bionic_cnd_timedwait(bionic_cond_t *cond, bionic_mutex_t *mutex, const struct timespec *abs_timeout)
{
	return thrd_result(bionic_pthread_cond_timedwait(cond, mutex, abs_timeout));
}

struct thrd_start {
	int (*function)(void *);
	void *arg;
};

static void *thrd_main(void *arg)
{
	struct thrd_start start = *(struct thrd_start *)arg;
	free(arg);
	return (void *)(intptr_t)start.function(start.arg);
}

int bionic_thrd_create(bionic_pthread_t *thread, int (*function)(void *), void *arg)
{
	struct thrd_start *start = malloc(sizeof(*start));
	if (!start)
		return THRD_NOMEM;
	*start = (struct thrd_start){ function, arg };
	int ret = bionic_pthread_create(thread, NULL, thrd_main, start);
	if (ret)
		free(start);
	return thrd_result(ret);
}

__attribute__((noreturn)) void bionic_thrd_exit(int result)
{
#ifdef __GLIBC__
	bionic_pthread_exit((void *)(intptr_t)result);
#else
	pthread_exit((void *)(intptr_t)result);
#endif
	__builtin_unreachable();
}

int bionic_thrd_join(bionic_pthread_t thread, int *result)
{
	void *value;
	int ret = bionic_pthread_join(thread, &value);
	if (ret)
		return THRD_ERROR;
	if (result)
		*result = (intptr_t)value;
	return THRD_SUCCESS;
}

int bionic_thrd_detach(bionic_pthread_t thread)
{
	return thrd_result(bionic_pthread_detach(thread));
}

bionic_pthread_t bionic_thrd_current(void)
{
	return (bionic_pthread_t)pthread_self();
}

int bionic_thrd_equal(bionic_pthread_t a, bionic_pthread_t b)
{
	return a == b;
}

void bionic_thrd_yield(void)
{
	sched_yield();
}

int bionic_thrd_sleep(const struct timespec *duration, struct timespec *remaining)
{
	if (!nanosleep(duration, remaining))
		return 0;
	return errno == EINTR ? -1 : -2;
}

void bionic_call_once(bionic_once_t *flag, void (*function)(void))
{
	pthread_once((pthread_once_t *)flag, function);
}

int bionic_tss_create(bionic_key_t *key, void (*destructor)(void *))
{
	return thrd_result(bionic_pthread_key_create(key, destructor));
}

void bionic_tss_delete(bionic_key_t key)
{
	bionic_pthread_key_delete(key);
}

void *bionic_tss_get(bionic_key_t key)
{
	return bionic_pthread_getspecific(key);
}

int bionic_tss_set(bionic_key_t key, void *value)
{
	return thrd_result(bionic_pthread_setspecific(key, value));
}

/* ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- *
 * ---------------------------------------------------------------------------------------------- */

/* functions for the memory tools of Android */

#ifndef __arm__
__attribute__((noinline))
#else
__attribute__((used, visibility("hidden")))
#endif
size_t chase_frames(uintptr_t *buffer, size_t count, uintptr_t frame)
{
	static __thread uintptr_t stack_end;
	stack_t alternate;
	uintptr_t end;
	if (!sigaltstack(NULL, &alternate) && (alternate.ss_flags & SS_ONSTACK)) {
		end = (uintptr_t)alternate.ss_sp + alternate.ss_size;
	} else {
		pthread_attr_t attr;
		void *stack;
		size_t size;
		if (!stack_end && !pthread_getattr_np(pthread_self(), &attr)) {
			if (!pthread_attr_getstack(&attr, &stack, &size))
				stack_end = (uintptr_t)stack + size;
			pthread_attr_destroy(&attr);
		}
		end = stack_end;
	}

	for (size_t frames = 0;;) {
		const uintptr_t *record = (const uintptr_t *)frame;
		uintptr_t next = record[0], address = record[1];
#ifdef __aarch64__
		__asm__("mov x30, %0; hint #7; mov %0, x30" : "+r"(address) :: "x30"); // xpaclri
#endif
		if (frames < count)
			buffer[frames] = address;
		frames++;
		if (next < frame + 2 * sizeof(uintptr_t) || next >= end || next % sizeof(uintptr_t))
			return frames;
		frame = next;
	}
}

#ifdef __arm__
// Android code has its frame record at r7, and gcc has no such record.
__attribute__((naked, target("thumb"))) size_t bionic_android_unsafe_frame_pointer_chase(uintptr_t *buffer, size_t count)
{
	__asm__("push {r7, lr}\n"
		"mov r7, sp\n"
		"mov r2, sp\n"
		"bl chase_frames\n"
		"pop {r7, pc}");
}
#else
size_t bionic_android_unsafe_frame_pointer_chase(uintptr_t *buffer, size_t count)
{
	return chase_frames(buffer, count, (uintptr_t)__builtin_frame_address(0));
}
#endif

#define SIGNAL_RUN_ON_ALL_THREADS 40

static struct {
	pthread_mutex_t lock;
	bool (*function)(void *);
	void *arg;
	_Atomic pid_t tid; // the thread that must run the function
	_Atomic bool succeeded;
} everywhere = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void run_in_thread(int signal)
{
	int saved_errno = errno;
	pid_t tid = syscall(SYS_gettid);
	if (everywhere.tid == tid) {
		if (!everywhere.function(everywhere.arg))
			everywhere.succeeded = false;
		// A late signal finds no request, because this thread does not need the function again.
		if (__sync_bool_compare_and_swap((pid_t *)&everywhere.tid, tid, 0))
			syscall(SYS_futex, &everywhere.tid, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
	}
	errno = saved_errno;
}

static bool blocks_signal(pid_t tid)
{
	char path[64], status[4096];
	snprintf(path, sizeof(path), "/proc/self/task/%d/status", tid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t size = read(fd, status, sizeof(status) - 1);
	close(fd);
	status[size > 0 ? size : 0] = 0;
	char *mask = strstr(status, "\nSigBlk:");
	return mask && strtoull(mask + strlen("\nSigBlk:"), NULL, 16) >> (SIGNAL_RUN_ON_ALL_THREADS - 1) & 1;
}

static bool run_on_thread(pid_t tid)
{
	pid_t process = getpid();
	everywhere.tid = tid;
	if (syscall(SYS_tgkill, process, tid, SIGNAL_RUN_ON_ALL_THREADS)) {
		everywhere.tid = 0;
		return errno == ESRCH;
	}
	for (int blocked = 0; everywhere.tid;) {
		syscall(SYS_futex, &everywhere.tid, FUTEX_WAIT_PRIVATE, tid, &(struct timespec){ .tv_nsec = 10000000 }, NULL, 0);
		if (!everywhere.tid)
			break;
		// A thread blocks all signals while it ends. A host thread can block them forever.
		if (syscall(SYS_tgkill, process, tid, 0) || (blocks_signal(tid) ? ++blocked : (blocked = 0)) == 100) {
			pid_t expected = tid;
			if (atomic_compare_exchange_strong(&everywhere.tid, &expected, 0))
				return blocked < 100;
		}
	}
	return true;
}

bool bionic_android_run_on_all_threads(bool (*function)(void *), void *arg)
{
	if (!function(arg))
		return false;

	pthread_mutex_lock(&everywhere.lock);
	everywhere.function = function;
	everywhere.arg = arg;
	everywhere.succeeded = true;

	// The handler stays, because the signal can arrive late at a thread that blocks it.
	struct sigaction action = { .sa_handler = run_in_thread, .sa_flags = SA_RESTART };
	sigfillset(&action.sa_mask);
	DIR *tasks = NULL;
	pid_t *done = NULL, self = syscall(SYS_gettid);
	size_t count = 0, capacity = 0;
	bool ok = !sigaction(SIGNAL_RUN_ON_ALL_THREADS, &action, NULL) && (tasks = opendir("/proc/self/task"));
	// A thread can start another thread, so the search ends if a complete pass finds no new thread.
	for (bool found = true; ok && found;) {
		found = false;
		rewinddir(tasks);
		for (struct dirent *entry; ok && (entry = readdir(tasks));) {
			pid_t tid = atoi(entry->d_name);
			size_t i = 0;
			while (i < count && done[i] != tid)
				i++;
			if (tid <= 0 || tid == self || i < count)
				continue;
			if (count == capacity) {
				capacity = capacity ? capacity * 2 : 64;
				pid_t *larger = realloc(done, capacity * sizeof(*done));
				if (!larger) {
					ok = false;
					break;
				}
				done = larger;
			}
			done[count++] = tid;
			found = true;
			ok = run_on_thread(tid);
		}
	}
	ok = ok && everywhere.succeeded;
	free(done);
	if (tasks)
		closedir(tasks);
	pthread_mutex_unlock(&everywhere.lock);
	return ok;
}
