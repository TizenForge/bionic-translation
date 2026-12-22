// Names that are not in the NDK headers of Android 12, but that old libraries and the system libraries import.
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <linux/futex.h>
#include <linux/membarrier.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

bool bionic___system_property_wait(const void *, uint32_t, uint32_t *, const struct timespec *);

/* The runtime of the host program can register the process for a barrier, and Android code must see only its own registration. */
static long membarrier(long command, long flags, long cpu)
{
	static _Atomic long registered;
	const long result = syscall(SYS_membarrier, command, flags, cpu);
	if (result)
		return result;
	switch (command) {
	case MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED:
	case MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE:
		registered |= command;
		break;
	case MEMBARRIER_CMD_PRIVATE_EXPEDITED:
	case MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE:
		// the number of each registration is two times the number of its barrier
		if (!(registered & command << 1)) {
			errno = EPERM;
			return -1;
		}
	}
	return 0;
}

/* The callers use the prototype with "...", and all supported calling conventions give these parameters the same places. */
long bionic_syscall(long number, long a, long b, long c, long d, long e, long f)
{
	return __builtin_expect(number == SYS_membarrier, 0) ? membarrier(a, b, c) : syscall(number, a, b, c, d, e, f);
}

ssize_t bionic_process_madvise(int pidfd, const struct iovec *iov, size_t count, int advice, unsigned int flags)
{
	return syscall(440, pidfd, iov, count, advice, flags);
}

size_t bionic_malloc_backtrace(void *pointer, uintptr_t *frames, size_t count)
{
	return 0;
}

int bionic___system_property_set_filename(const char *name)
{
	return -1;
}

uint32_t bionic___system_property_wait_any(uint32_t old_serial)
{
	uint32_t new_serial;
	bionic___system_property_wait(NULL, old_serial, &new_serial, NULL);
	return new_serial;
}

#ifndef __LP64__

// The time structures of these callers have 32 bits, as in the old system calls.
#define RAW(type, name, number, parameters, ...) type bionic_##name parameters { return syscall(number, ##__VA_ARGS__); }

RAW(int, __accept4, SYS_accept4, (int fd, void *address, void *length, int flags), fd, address, length, flags)
RAW(int, __epoll_pwait, SYS_epoll_pwait, (int fd, void *events, int count, int timeout, const void *mask, size_t size), fd, events, count, timeout, mask, size)
RAW(int, __fcntl64, SYS_fcntl64, (int fd, int command, void *argument), fd, command, argument)
RAW(int, __fstatfs64, SYS_fstatfs64, (int fd, size_t size, void *result), fd, size, result)
RAW(int, __getcpu, SYS_getcpu, (unsigned *cpu, unsigned *node, void *cache), cpu, node, cache)
RAW(int, __getcwd, SYS_getcwd, (char *buffer, size_t size), buffer, size)
RAW(int, __getdents64, SYS_getdents64, (unsigned fd, void *entries, unsigned size), fd, entries, size)
RAW(int, getdents, SYS_getdents64, (unsigned fd, void *entries, unsigned size), fd, entries, size)
RAW(int, __getpriority, SYS_getpriority, (int which, int who), which, who)
RAW(int, __ioctl, SYS_ioctl, (int fd, int request, void *argument), fd, request, argument)
RAW(int, __llseek, SYS__llseek, (int fd, unsigned long high, unsigned long low, void *result, int whence), fd, high, low, result, whence)
RAW(int, __openat, SYS_openat, (int fd, const char *path, int flags, int mode), fd, path, flags, mode)
RAW(int, __ppoll, SYS_ppoll, (void *fds, unsigned count, void *timeout, const void *mask, size_t size), fds, count, timeout, mask, size)
RAW(int, __pselect6, SYS_pselect6, (int count, void *in, void *out, void *except, void *timeout, void *mask), count, in, out, except, timeout, mask)
RAW(int, __ptrace, SYS_ptrace, (int request, int pid, void *address, void *data), request, pid, address, data)
RAW(int, __reboot, SYS_reboot, (int magic, int magic2, int command, void *argument), magic, magic2, command, argument)
RAW(int, __rt_sigaction, SYS_rt_sigaction, (int signal, const void *action, void *old, size_t size), signal, action, old, size)
RAW(int, __rt_sigpending, SYS_rt_sigpending, (void *set, size_t size), set, size)
RAW(int, __rt_sigprocmask, SYS_rt_sigprocmask, (int how, const void *set, void *old, size_t size), how, set, old, size)
RAW(int, __rt_sigsuspend, SYS_rt_sigsuspend, (const void *set, size_t size), set, size)
RAW(int, __rt_sigtimedwait, SYS_rt_sigtimedwait, (const void *set, void *info, const void *timeout, size_t size), set, info, timeout, size)
RAW(int, __sched_getaffinity, SYS_sched_getaffinity, (int pid, size_t size, void *set), pid, size, set)
RAW(int, __set_tid_address, SYS_set_tid_address, (int *address), address)
RAW(int, __statfs64, SYS_statfs64, (const char *path, size_t size, void *result), path, size, result)
RAW(int, __timer_create, SYS_timer_create, (int clock, void *event, int *timer), clock, event, timer)
RAW(int, __timer_delete, SYS_timer_delete, (int timer), timer)
RAW(int, __timer_getoverrun, SYS_timer_getoverrun, (int timer), timer)
RAW(int, __timer_gettime, SYS_timer_gettime, (int timer, void *value), timer, value)
RAW(int, __timer_settime, SYS_timer_settime, (int timer, int flags, const void *value, void *old), timer, flags, value, old)
RAW(int, __wait4, SYS_wait4, (int pid, int *status, int options, void *usage), pid, status, options, usage)
RAW(int, __waitid, SYS_waitid, (int which, int id, void *info, int options, void *usage), which, id, info, options, usage)
#ifdef __arm__
RAW(int, __arm_fadvise64_64, SYS_arm_fadvise64_64, (int fd, int advice, int64_t offset, int64_t length), fd, advice, offset, length)
#endif

void bionic___exit(int status)
{
	syscall(SYS_exit, status);
	__builtin_unreachable();
}

int bionic___futex_wait(volatile void *futex, int value, const void *timeout)
{
	int saved = errno, result = syscall(SYS_futex, futex, FUTEX_WAIT, value, timeout, NULL, 0);
	if (result == -1)
		result = -errno;
	errno = saved;
	return result;
}

int bionic___futex_wake(volatile void *futex, int count)
{
	int saved = errno, result = syscall(SYS_futex, futex, FUTEX_WAKE, count, NULL, NULL, 0);
	if (result == -1)
		result = -errno;
	errno = saved;
	return result;
}

long bionic___set_errno(int error)
{
	errno = error;
	return -1;
}

const unsigned int bionic___page_shift = 12;
int bionic___sdidinit = 1;
void *bionic___dso_handle;

void bionic___sinit(void)
{
}

int bionic_pthread_gettid_np(pthread_t);

int bionic___pthread_gettid(pthread_t thread)
{
	return bionic_pthread_gettid_np(thread);
}

pthread_t bionic___get_thread(void)
{
	return pthread_self();
}

// The thread pointer of the host has no slots for the guest, so each thread has its own array.
void **bionic___get_tls(void)
{
	static __thread void *slots[16];
	slots[0] = slots;
	slots[1] = (void *)pthread_self();
	return slots;
}

void *bionic_dlmalloc(size_t size)
{
	return malloc(size);
}

size_t bionic_dlmalloc_usable_size(void *pointer)
{
	return malloc_usable_size(pointer);
}

void bionic_dlmalloc_inspect_all(void (*callback)(void *, void *, size_t, void *), void *argument)
{
}

int bionic_dlmalloc_trim(size_t pad)
{
	return 0;
}

void bionic_get_malloc_leak_info(uint8_t **info, size_t *overall_size, size_t *info_size, size_t *total_memory, size_t *backtrace_size)
{
	if (!info || !overall_size || !info_size || !total_memory || !backtrace_size)
		return;
	*info = NULL;
	*overall_size = *info_size = *total_memory = *backtrace_size = 0;
}

void bionic_free_malloc_leak_info(uint8_t *info)
{
	free(info);
}

void bionic_memswap(void *a, void *b, size_t size)
{
	for (char *p = a, *q = b, *end = p + size; p < end; p++, q++) {
		char byte = *p;
		*p = *q;
		*q = byte;
	}
}

char *bionic_strtotimeval(const char *text, struct timeval *time)
{
	char *end;
	time->tv_sec = strtoumax(text, &end, 10);
	long fraction = 0;
	if (*end == '.') {
		int digits = 0;
		for (end++; isdigit((unsigned char)*end); end++) {
			if (++digits < 7)
				fraction = fraction * 10 + (*end - '0');
		}
		for (; digits < 6; digits++)
			fraction *= 10;
	}
	time->tv_usec = fraction;
	return end;
}

static int digit_value(int c)
{
	if (isdigit(c))
		return c - '0';
	c |= 0x20;
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

uintmax_t bionic_strntoumax(const char *text, char **end_pointer, int base, size_t size)
{
	const unsigned char *p = (const unsigned char *)text, *end = p + size;
	bool minus = false;
	while (p < end && isspace(*p))
		p++;
	if (p < end && (*p == '-' || *p == '+'))
		minus = *p++ == '-';
	bool prefix = p + 2 < end && p[0] == '0' && (p[1] | 0x20) == 'x';
	if (prefix && (base == 0 || base == 16)) {
		p += 2;
		base = 16;
	} else if (base == 0) {
		base = p + 1 < end && *p == '0' ? 8 : 10;
	}
	uintmax_t value = 0;
	for (int digit; p < end && (digit = digit_value(*p)) >= 0 && digit < base; p++)
		value = value * base + digit;
	if (end_pointer)
		*end_pointer = (char *)p;
	return minus ? -value : value;
}

intmax_t bionic_strntoimax(const char *text, char **end_pointer, int base, size_t size)
{
	return bionic_strntoumax(text, end_pointer, base, size);
}

#ifdef __arm__
#define BITS2(n) n, n + 1, n + 1, n + 2
#define BITS4(n) BITS2(n), BITS2(n + 1), BITS2(n + 1), BITS2(n + 2)
#define BITS6(n) BITS4(n), BITS4(n + 1), BITS4(n + 1), BITS4(n + 2)
const unsigned char bionic___popcount_tab[256] = { BITS6(0), BITS6(1), BITS6(1), BITS6(2) };

__attribute__((pcs("aapcs"))) int bionic___cmpdf2(double a, double b)
{
	return a < b ? -1 : a == b ? 0 : 1;
}

__attribute__((pcs("aapcs"))) int bionic___cmpsf2(float a, float b)
{
	return a < b ? -1 : a == b ? 0 : 1;
}

long long bionic___gnu_ldivmod_helper(long long a, long long b, long long *remainder)
{
	long long quotient = a / b;
	*remainder = a - b * quotient;
	return quotient;
}

unsigned long long bionic___gnu_uldivmod_helper(unsigned long long a, unsigned long long b, unsigned long long *remainder)
{
	unsigned long long quotient = a / b;
	*remainder = a - b * quotient;
	return quotient;
}
#endif

#endif
