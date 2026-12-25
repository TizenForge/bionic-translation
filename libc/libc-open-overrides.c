#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "libc-fdsan.h"
#include "libc-fdtrack.h"
#include "libc-malloc.h"

#define OPEN_NEEDS_MODE(flags) ((flags) & O_CREAT || ((flags) & O_TMPFILE) == O_TMPFILE)

/* nop */
static bool apply_path_overrides(char **path) {
	return false;
}

typedef bool (apply_path_overrides_func_type)(char **);
static apply_path_overrides_func_type *apply_path_overrides_func = apply_path_overrides;

/* call this to set an overrides function */
void libc_bio_set_apply_path_overrides_func(apply_path_overrides_func_type *func)
{
	apply_path_overrides_func = func;
}

/* Some apps refuse to run when /proc/self/status shows a tracer, so the guest gets a copy without one. */
static int open_status(const char *path, int flags)
{
	char status[8192];
	size_t size = 0;
	ssize_t count;
	int fd = open(path, flags);
	if (fd < 0)
		return fd;
	while (size < sizeof(status) - 1 && (count = read(fd, status + size, sizeof(status) - 1 - size)) > 0)
		size += count;
	status[size] = 0;

	char *tracer = strstr(status, "\nTracerPid:\t");
	tracer = tracer ? tracer + strlen("\nTracerPid:\t") : NULL;
	if (tracer && *tracer != '0') {
		size_t digits = strspn(tracer, "0123456789");
		*tracer = '0';
		memmove(tracer + 1, tracer + digits, status + size + 1 - (tracer + digits));
		size -= digits - 1;
		int copy = syscall(SYS_memfd_create, "status", flags & O_CLOEXEC ? 1 : 0);
		if (copy >= 0 && write(copy, status, size) == (ssize_t)size) {
			close(fd);
			fd = copy;
		} else if (copy >= 0) {
			close(copy);
		}
	}
	lseek(fd, 0, SEEK_SET);
	return fd;
}

// Other threads change the heap until malloc_disable() stops the allocator, so only then the map can show it.
static bool shows_heap(const char *path)
{
	char own_path[32];
	if (!path || !malloc_is_disabled())
		return false;
	snprintf(own_path, sizeof(own_path), "/proc/%d/maps", getpid());
	return !strcmp(path, "/proc/self/maps") || !strcmp(path, own_path);
}

static int open_mode(int dirfd, const char *path, int flags, mode_t mode)
{
	if (fd_table_is_full(0, 1))
		return -1;
	char *real_path = (char *)path;
	// A relative path belongs to dirfd, and the override function knows only the working directory.
	bool free_path = path && (dirfd == AT_FDCWD || *path == '/') && apply_path_overrides_func(&real_path);
	int fd;
	if (real_path && !strcmp(real_path, "/proc/self/status"))
		fd = open_status(real_path, flags);
	else
		fd = openat(dirfd, real_path, flags, mode);
	if (fd >= 0 && shows_heap(real_path))
		fd = name_heap_in_maps(fd, flags);

	if (free_path) {
		int saved = errno;
		free(real_path);
		errno = saved;
	}
	return fd;
}

#define READ_MODE(flags, mode) \
	mode_t mode = 0; \
	if (OPEN_NEEDS_MODE(flags)) { \
		va_list arg; \
		va_start(arg, flags); \
		mode = va_arg(arg, int); \
		va_end(arg); \
	}

/* open and fopen overrides */
int bionic_open(const char *path, int flags, ...)
{
	READ_MODE(flags, mode)
	return fdtrack_create(open_mode(AT_FDCWD, path, flags, mode), "open");
}

int bionic_open64(const char *path, int flags, ...)
{
	READ_MODE(flags, mode)
	return fdtrack_create(open_mode(AT_FDCWD, path, flags, mode), "open");
}

int bionic_openat(int dirfd, const char *path, int flags, ...)
{
	READ_MODE(flags, mode)
	return fdtrack_create(open_mode(dirfd, path, flags, mode), "openat");
}

int bionic_openat64(int dirfd, const char *path, int flags, ...)
{
	READ_MODE(flags, mode)
	return fdtrack_create(open_mode(dirfd, path, flags, mode), "openat");
}

int bionic_creat(const char *path, mode_t mode)
{
	return fdtrack_create(open_mode(AT_FDCWD, path, O_CREAT | O_TRUNC | O_WRONLY, mode), "open");
}

int bionic_creat64(const char *path, mode_t mode)
{
	return bionic_creat(path, mode);
}

FILE *bionic_fopen(const char *path, const char *restrict mode)
{
	if (fd_table_is_full(0, 1))
		return NULL;
	char *real_path = (char *)path;
	bool free_path = path && apply_path_overrides_func(&real_path);
	FILE *file = fopen(real_path, mode);
	if (free_path) {
		int saved = errno;
		free(real_path);
		errno = saved;
	}
	return fdsan_own_new_file(file);
}

DIR *open_directory(const char *path)
{
	char *real_path = (char *)path;
	bool free_path = path && apply_path_overrides_func(&real_path);
	DIR *directory = opendir(real_path);
	if (free_path) {
		int saved = errno;
		free(real_path);
		errno = saved;
	}
	return directory;
}

FILE *bionic_fopen64(const char *path, const char *restrict mode)
{
	return bionic_fopen(path, mode);
}
