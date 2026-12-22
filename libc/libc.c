#include "../wrapper/verbose.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netdb.h> // h_errno
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/user.h> // PAGE_SIZE, PAGE_SHIFT

#ifndef PAGE_SIZE
#define PAGE_SIZE PAGESIZE
#endif

struct bionic_dirent {
	uint64_t d_ino;
	int64_t d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[256];
};

// Stuff that doesn't exist in glibc

#define PROP_NAME_MAX  32
#define PROP_VALUE_MAX 92

pid_t gettid(void)
{
	return syscall(SYS_gettid);
}

int tgkill(int tgid, int tid, int sig)
{
	verbose("%d, %d, %d", tgid, tid, sig);
	return syscall(SYS_tgkill, tgid, tid, sig);
}

// libbacktrace sends signal 33, and bionic_sigaction installs its handler for SIGRTMIN. glibc uses 33 for setuid.
int bionic_tgkill(int tgid, int tid, int sig)
{
	return tgkill(tgid, tid, sig == 33 ? SIGRTMIN : sig);
}

int tkill(int tid, int sig)
{
	verbose("%d, %d", tid, sig);
	return syscall(SYS_tkill, tid, sig);
}

// Stuff needed for runtime compatibility, but not neccessary for linking
// Also stuff that exists in glibc, but needs to be wrapped for runtime compatibility

// Some defines from app-stdio.c as per GNU linker's manual for --wrap:
//    You may wish to provide a __real_malloc function as well, so that links without the
//    --wrap option will succeed. If you do this, you should not put the definition of
//    __real_malloc in the same file as __wrap_malloc; if you do, the assembler may resolve
//    the call before the linker has a chance to wrap it to malloc.

size_t __real_IO_file_xsputn(FILE *f, const void *buf, size_t n) { return 0; }

#include "libc-ctype.h"

#ifndef __attribute_const__
#define __attribute_const__ __attribute__((const))
#endif

const unsigned int bionic___page_size = PAGE_SIZE;

__attribute_const__ int *
bionic___errno(void)
{
	return __errno_location();
}

__attribute_const__ int *
bionic___get_h_errno(void)
{
	return &h_errno;
}

// this doesn't seem to be needed for 64bit glibc or musl
// 32bit glibc seems to work without as well but it doesn't hurt
#ifndef __LP64__
typedef int32_t bionic_time_t;

struct bionic_timespec {
	bionic_time_t tv_sec;
	long tv_nsec;
};

struct bionic_stat {
	unsigned long long st_dev;
	unsigned int pad0;
	unsigned long __st_ino;
	unsigned int st_mode;
	int st_nlink;
	int st_uid;
	int st_gid;
	unsigned long long st_rdev;
	unsigned int pad3;
	long long st_size;
	unsigned long st_blksize;
	unsigned long long st_blocks;
	struct bionic_timespec st_atim;
	struct bionic_timespec st_mtim;
	struct bionic_timespec st_ctim;
	unsigned long long st_ino;
};

int bionic_stat(const char *restrict path, struct bionic_stat *restrict buf)
{
	verbose("%s", path);
	struct stat native_stat;

	if (stat(path, &native_stat) != 0)
		return -1;
	*buf = (struct bionic_stat) {
		.st_dev = native_stat.st_dev,
		.st_ino = native_stat.st_ino,
		.st_mode = native_stat.st_mode,
		.st_nlink = native_stat.st_nlink,
		.st_uid = native_stat.st_uid,
		.st_gid = native_stat.st_gid,
		.st_rdev = native_stat.st_rdev,
		.st_size = native_stat.st_size,
		.st_blksize = native_stat.st_blksize,
		.st_blocks = native_stat.st_blocks,
		.st_atim.tv_sec = (bionic_time_t)native_stat.st_atim.tv_sec,
		.st_atim.tv_nsec = native_stat.st_atim.tv_nsec,
		.st_mtim.tv_sec = (bionic_time_t)native_stat.st_mtim.tv_sec,
		.st_mtim.tv_nsec = native_stat.st_mtim.tv_nsec,
		.st_ctim.tv_sec = (bionic_time_t)native_stat.st_ctim.tv_sec,
		.st_ctim.tv_nsec = native_stat.st_ctim.tv_nsec,
	};
	return 0;
}
#else
int bionic_stat(const char *restrict path, struct stat *restrict buf)
{
	verbose("%s", path);
	return stat(path, buf);
}
#endif

int bionic_lstat(const char *restrict path, struct stat *restrict buf)
{
	verbose("%s", path);
	return lstat(path, buf);
}

int bionic_fstat(int fd, struct stat *buf)
{
	verbose("%d", fd);
	return fstat(fd, buf);
}

int bionic_fstatat(int dirfd, const char *pathname, void *buf, int flags)
{
	verbose("%d, %s", dirfd, pathname);
	return fstatat(dirfd, pathname, buf, flags);
}

// glibc before 2.33 exports none of these.
#ifdef __LP64__
#define bionic_stat_buf stat
#else
#define bionic_stat_buf bionic_stat
#endif
int bionic_stat64(const char *restrict path, struct bionic_stat_buf *restrict buf)
{
	return bionic_stat(path, buf);
}

int bionic_lstat64(const char *restrict path, struct stat *restrict buf)
{
	return bionic_lstat(path, buf);
}

int bionic_fstat64(int fd, struct stat *buf)
{
	return bionic_fstat(fd, buf);
}

int bionic_fstatat64(int dirfd, const char *path, void *buf, int flags)
{
	return bionic_fstatat(dirfd, path, buf, flags);
}

// Keep the lifetime of each result tied to its DIR stream. On 32-bit
// glibc the Android layout matches dirent64 even without large-file flags.
#ifdef __GLIBC__
typedef struct dirent64 host_dirent;
#else
typedef struct dirent host_dirent;
#endif
#define CHECK_DIRENT(field) \
	_Static_assert(offsetof(host_dirent, field) == offsetof(struct bionic_dirent, field) && \
	               sizeof(((host_dirent *)0)->field) == sizeof(((struct bionic_dirent *)0)->field), \
	               "incompatible dirent " #field)
CHECK_DIRENT(d_ino);
CHECK_DIRENT(d_off);
CHECK_DIRENT(d_reclen);
CHECK_DIRENT(d_type);
CHECK_DIRENT(d_name);
#undef CHECK_DIRENT
_Static_assert(sizeof(host_dirent) == sizeof(struct bionic_dirent), "incompatible dirent size");

struct bionic_dirent *
bionic_readdir(DIR *dirp)
{
	assert(dirp);
#ifdef __GLIBC__
	return (struct bionic_dirent *)readdir64(dirp);
#else
	return (struct bionic_dirent *)readdir(dirp);
#endif
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
int bionic_readdir_r(DIR *dirp, struct bionic_dirent *entry, struct bionic_dirent **result)
{
	assert(dirp && entry && result);
	host_dirent *de = NULL;
#ifdef __GLIBC__
	int ret = readdir64_r(dirp, (host_dirent *)entry, &de);
#else
	int ret = readdir_r(dirp, (host_dirent *)entry, &de);
#endif
	*result = ret || !de ? NULL : entry;
	return ret;
}
#pragma GCC diagnostic pop

int bionic___isfinitef(float f)
{
	return isfinite(f);
}

int bionic___isfinite(double f)
{
	return isfinite(f);
}

void bionic___assert2(const char *file, int line, const char *function, const char *failed_expression)
{
	fprintf(stderr, "%s:%d: %s: assertion \"%s\" failed\n", file, line, function, failed_expression);
	abort();
}

// The host function has the expression as its first argument.
void bionic___assert(const char *file, int line, const char *failed_expression)
{
	fprintf(stderr, "%s:%d: assertion \"%s\" failed\n", file, line, failed_expression);
	abort();
}

uintptr_t bionic___stack_chk_guard;

#if defined(__arm__) || defined(__x86_64__)
__attribute__((visibility("hidden"))) uint32_t setjmp_cookie;

__attribute__((visibility("hidden"), noreturn))
void setjmp_cookie_mismatch(void)
{
	fprintf(stderr, "setjmp cookie mismatch\n");
	abort();
}

__attribute__((visibility("hidden"), noreturn))
void setjmp_checksum_mismatch(void)
{
	fprintf(stderr, "setjmp checksum mismatch\n");
	abort();
}
#endif

__attribute__((constructor))
static void init_random_values(void)
{
	const char *random = (const char *)getauxval(AT_RANDOM);
#if defined(__arm__) || defined(__x86_64__)
	memcpy(&setjmp_cookie, random + 8, sizeof(setjmp_cookie));
	setjmp_cookie &= ~1u; // the low bit is the save flag
#endif
#if defined(__x86_64__)
	// x86 code compares with the thread memory, so the global guard must be equal to it.
	__asm__("mov %%fs:0x28, %0" : "=r"(bionic___stack_chk_guard));
#elif defined(__i386__)
	__asm__("mov %%gs:0x14, %0" : "=r"(bionic___stack_chk_guard));
#else
	memcpy(&bionic___stack_chk_guard, random, sizeof(bionic___stack_chk_guard));
	bionic___stack_chk_guard &= ~(uintptr_t)0xff; // a zero byte stops string functions
#endif
}

__attribute__((noreturn))
void bionic___stack_chk_fail(void)
{
	fprintf(stderr, "stack corruption detected (-fstack-protector), called from %p\n", __builtin_return_address(0));
	abort();
}

static void
__libc_fini(int signal, void *array)
{
	void **fini_array = (void **)array;

	if (!array || (size_t)fini_array[0] != (size_t)~0)
		return;

	fini_array += 1;

	int count;
	for (count = 0; fini_array[count]; ++count)
		;

	for (; count > 0; --count) {
		const union {
			void *ptr;
			void (*fun)(void);
		} fini = {.ptr = fini_array[count]};

		if ((size_t)fini.ptr != (size_t)~0)
			fini.fun();
	}
}

struct bionic_structors {
	void (**preinit_array)(void);
	void (**init_array)(void);
	void (**fini_array)(void);
};

static const struct bionic_structors *__structors;
static void __atexit_libc_fini() { __libc_fini(0, __structors->fini_array); }

__attribute__((noreturn)) void
bionic___libc_init(void *raw_args, void (*onexit)(void), int (*slingshot)(int, char **, char **), struct bionic_structors const *const structors)
{
	// linker has already called the constructors

	uintptr_t *args = raw_args;
	int argc = args[0];
	char **argv = (char **)(args + 1);

	__structors = structors;
	if (structors->fini_array && atexit(__atexit_libc_fini)) {
		fprintf(stderr, "__cxa_atexit failed\n");
		abort();
	}

	exit(slingshot(argc, argv, argv + argc + 1));
}

#ifndef __LP64__
int bionic_clock_gettime(clockid_t clockid, struct bionic_timespec *bionic_tp)
{
	struct timespec tp;
	if (clock_gettime(clockid, &tp) != 0)
		return -1;
	bionic_tp->tv_sec = (bionic_time_t)tp.tv_sec;
	bionic_tp->tv_nsec = tp.tv_nsec;
	return 0;
}

/* Older NDK headers inline mmap64 as a direct call to the bionic syscall stub __mmap2, which takes the offset in 4096-byte units. */
void *bionic___mmap2(void *addr, size_t length, int prot, int flags, int fd, size_t pgoffset)
{
	return mmap64(addr, length, prot, flags, fd, (off64_t)pgoffset << 12);
}
#endif

#ifdef VERBOSE_FUNCTIONS
#include "libc-verbose.h"
#endif
