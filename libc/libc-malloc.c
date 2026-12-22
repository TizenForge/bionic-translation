#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libc-malloc.h"
#include "libc-stdio.h"

#ifdef __GLIBC__
struct bionic_mallinfo {
	size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost;
};

struct bionic_mallinfo bionic_mallinfo(void)
{
	struct bionic_mallinfo info;
#ifdef __LP64__
	// Only mallinfo2 of glibc 2.33 and later has fields of 64 bits.
	struct bionic_mallinfo (*mallinfo2)(void) = dlsym(RTLD_DEFAULT, "mallinfo2");
	if (mallinfo2) {
		info = mallinfo2();
		info.uordblks += info.hblkhd;
		return info;
	}
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
	struct mallinfo host = mallinfo();
#pragma GCC diagnostic pop
	info = (struct bionic_mallinfo){
		(unsigned int)host.arena, (unsigned int)host.ordblks, (unsigned int)host.smblks, (unsigned int)host.hblks,
		(unsigned int)host.hblkhd, (unsigned int)host.usmblks, (unsigned int)host.fsmblks, (unsigned int)host.uordblks,
		(unsigned int)host.fordblks, (unsigned int)host.keepcost,
	};
	// Bionic counts every allocated byte in uordblks, and glibc omits the blocks that have their own mapping.
	info.uordblks += info.hblkhd;
	return info;
}

// Programs for Android know this format of jemalloc, and not the format of glibc.
int bionic_malloc_info(int options, FILE *f)
{
	if (options) {
		errno = EINVAL;
		return -1;
	}
	struct bionic_mallinfo info = bionic_mallinfo();
	fprintf(bionic_file_to_glibc_file(f),
		"<malloc version=\"jemalloc-1\"><heap nr=\"0\"><allocated-large>0</allocated-large><allocated-huge>%zu</allocated-huge>"
		"<allocated-bins>%zu</allocated-bins><bins-total>%zu</bins-total></heap></malloc>",
		info.hblkhd, info.uordblks - info.hblkhd, info.ordblks);
	return 0;
}
#endif

#define BIONIC_M_DECAY_TIME (-100)
#define BIONIC_M_PURGE (-101)
#define BIONIC_M_SET_HEAP_TAGGING_LEVEL (-204)

// The negative numbers have other meanings on the host.
int bionic_mallopt(int param, int value)
{
	switch (param) {
	case BIONIC_M_SET_HEAP_TAGGING_LEVEL:
		return !value; // only the level without tags exists on ARM32
	case BIONIC_M_DECAY_TIME:
		return 1;
	case BIONIC_M_PURGE:
#ifdef __GLIBC__
		malloc_trim(0);
#endif
		return 1;
	default:
		return 0;
	}
}

enum { LIMITED = 1, DISABLED = 2 };

static atomic_int restrictions;
static pthread_mutex_t disable_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t limit;
static _Atomic size_t allocated;

static inline bool is_restricted(void)
{
	return __builtin_expect(atomic_load_explicit(&restrictions, memory_order_relaxed), 0);
}

static void wait_until_enabled(void)
{
	if (restrictions & DISABLED) {
		pthread_mutex_lock(&disable_lock);
		pthread_mutex_unlock(&disable_lock);
	}
}

static bool has_room(size_t size)
{
	wait_until_enabled();
	size_t total;
	if (!(restrictions & LIMITED) || (!__builtin_add_overflow(allocated, size, &total) && total <= limit))
		return true;
	errno = ENOMEM;
	return false;
}

static void subtract(size_t size)
{
	// A host function can make a block without a record here.
	size_t old = allocated;
	while (!atomic_compare_exchange_weak(&allocated, &old, old > size ? old - size : 0))
		;
}

static void *count(void *block)
{
	if (block)
		allocated += malloc_usable_size(block);
	return block;
}

// "allocation" must run after the check of the limit.
#define LIMIT(size, allocation) (is_restricted() ? has_room(size) ? count(allocation) : NULL : (allocation))

void *bionic_malloc(size_t size)
{
	return LIMIT(size, malloc(size));
}

void *bionic_calloc(size_t count_, size_t size)
{
	size_t total;
	if (is_restricted() && __builtin_mul_overflow(count_, size, &total)) {
		errno = ENOMEM;
		return NULL;
	}
	return LIMIT(count_ * size, calloc(count_, size));
}

void bionic_free(void *block)
{
	if (is_restricted()) {
		wait_until_enabled();
		subtract(malloc_usable_size(block));
	}
	free(block);
}

static void *limited_realloc(void *old, size_t size)
{
	size_t old_size = malloc_usable_size(old);
	if (size > old_size && !has_room(size - old_size)) {
		bionic_free(old); // Android loses the old block too
		errno = ENOMEM;
		return NULL;
	}
	wait_until_enabled();
	void *block = realloc(old, size);
	if (block || !size)
		subtract(old_size);
	return count(block);
}

void *bionic_realloc(void *old, size_t size)
{
	return is_restricted() ? limited_realloc(old, size) : realloc(old, size);
}

void *bionic_reallocarray(void *old, size_t count_, size_t size)
{
	size_t total;
	if (__builtin_mul_overflow(count_, size, &total)) {
		errno = ENOMEM;
		return NULL;
	}
	return bionic_realloc(old, total);
}

void *bionic_memalign(size_t alignment, size_t size)
{
	return LIMIT(size, memalign(alignment, size));
}

// glibc before 2.38 accepts an alignment that is not a power of two.
void *bionic_aligned_alloc(size_t alignment, size_t size)
{
	if (!alignment || alignment & (alignment - 1) || size % alignment) {
		errno = EINVAL;
		return NULL;
	}
	return LIMIT(size, aligned_alloc(alignment, size));
}

int bionic_posix_memalign(void **result, size_t alignment, size_t size)
{
	if (is_restricted() && !has_room(size))
		return ENOMEM;
	int error = posix_memalign(result, alignment, size);
	if (!error && is_restricted())
		count(*result);
	return error;
}

#ifndef __LP64__
void *bionic_valloc(size_t size)
{
	return bionic_memalign(getpagesize(), size);
}

void *bionic_pvalloc(size_t size)
{
	size_t page = getpagesize(), rounded = (size + page - 1) & -page;
	if (rounded < size) {
		errno = ENOMEM;
		return NULL;
	}
	return bionic_memalign(page, rounded);
}
#endif

void bionic_malloc_disable(void)
{
	pthread_mutex_lock(&disable_lock);
	prepare_iteration();
	atomic_fetch_or(&restrictions, DISABLED);
}

void bionic_malloc_enable(void)
{
	atomic_fetch_and(&restrictions, ~DISABLED);
	pthread_mutex_unlock(&disable_lock);
}

bool malloc_is_disabled(void)
{
	return restrictions & DISABLED;
}

enum {
	M_INIT_ZYGOTE_CHILD_PROFILING = 1,
	M_RESET_HOOKS = 2,
	M_SET_ALLOCATION_LIMIT_BYTES = 3,
	M_SET_ZYGOTE_CHILD = 4,
	M_GET_PROCESS_PROFILEABLE = 9,
};

#define SIGNAL_PROFILER 36

static void ignore_profiler(int signal)
{
}

static bool set_limit(const void *arg, size_t arg_size)
{
	static atomic_bool is_set;
	if (!arg || arg_size != sizeof(limit)) {
		errno = EINVAL;
		return false;
	}
	if (atomic_exchange(&is_set, true))
		return false;
	memcpy(&limit, arg, sizeof(limit));
#ifdef __GLIBC__
	allocated = bionic_mallinfo().uordblks;
#endif
	atomic_fetch_or(&restrictions, LIMITED);
	return true;
}

bool bionic_android_mallopt(int option, void *arg, size_t arg_size)
{
	switch (option) {
	case M_INIT_ZYGOTE_CHILD_PROFILING:
		if (arg || arg_size)
			break;
		// No profiler exists here, but the system sends this signal to each profileable process.
		return !sigaction(SIGNAL_PROFILER, &(struct sigaction){ .sa_handler = ignore_profiler, .sa_flags = SA_RESTART }, NULL);
	case M_RESET_HOOKS:
	case M_SET_ZYGOTE_CHILD:
		if (arg || arg_size)
			break;
		return true;
	case M_SET_ALLOCATION_LIMIT_BYTES:
		return set_limit(arg, arg_size);
	case M_GET_PROCESS_PROFILEABLE:
		if (!arg || arg_size != sizeof(bool))
			break;
		*(bool *)arg = false;
		return true;
	default:
		errno = ENOTSUP;
		return false;
	}
	errno = EINVAL;
	return false;
}
