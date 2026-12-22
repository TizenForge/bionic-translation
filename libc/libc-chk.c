// SPDX-License-Identifier: MIT AND Apache-2.0

// portions of this file Copyright (C) The Android Open Source Project

// The _FORTIFY_SOURCE functions, with the checks and the messages of Android 12.

#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libc-chk.h"

void fortify_fatal(const char *format, ...)
{
	char message[512];
	va_list ap;
	va_start(ap, format);
	int length = vsnprintf(message, sizeof(message) - 1, format, ap);
	va_end(ap);
	if (length > (int)sizeof(message) - 2)
		length = sizeof(message) - 2;
	message[length++] = '\n';
	// The caller can hold the lock of a stream.
	if (write(STDERR_FILENO, "FORTIFY: ", 9) < 0 || write(STDERR_FILENO, message, length) < 0)
		abort();
	abort();
}

#define CHECK_ACCESS(name, action, claim, actual) do { \
	if (__builtin_expect((size_t)(claim) > (actual), 0)) \
		fortify_fatal(name ": prevented %zu-byte " action " %zu-byte buffer", (size_t)(claim), (size_t)(actual)); \
} while (0)
#define CHECK_WRITE(name, claim, actual) CHECK_ACCESS(name, "write into", claim, actual)
#define CHECK_READ(name, claim, actual) CHECK_ACCESS(name, "read from", claim, actual)

static inline void check_fd_set(const char *name, int fd, size_t size)
{
	if (__builtin_expect(fd < 0, 0))
		fortify_fatal("%s: file descriptor %d < 0", name, fd);
	if (__builtin_expect(fd >= FD_SETSIZE, 0))
		fortify_fatal("%s: file descriptor %d >= FD_SETSIZE %d", name, fd, FD_SETSIZE);
	if (__builtin_expect(size < sizeof(fd_set), 0))
		fortify_fatal("%s: set size %zu is too small to be an fd_set", name, size);
}

int bionic___FD_ISSET_chk(int fd, const fd_set *set, size_t size)
{
	check_fd_set("FD_ISSET", fd, size);
	return FD_ISSET(fd, set);
}

void bionic___FD_CLR_chk(int fd, fd_set *set, size_t size)
{
	check_fd_set("FD_CLR", fd, size);
	FD_CLR(fd, set);
}

void bionic___FD_SET_chk(int fd, fd_set *set, size_t size)
{
	check_fd_set("FD_SET", fd, size);
	FD_SET(fd, set);
}

char *bionic_fgets(char *, int, FILE *);
size_t bionic_fread(void *, size_t, size_t, FILE *);
size_t bionic_fwrite(const void *, size_t, size_t, FILE *);

char *bionic___fgets_chk(char *dst, int size, FILE *stream, size_t dst_len)
{
	CHECK_WRITE("fgets", size, dst_len);
	return bionic_fgets(dst, size, stream);
}

size_t bionic___fread_chk(void *buf, size_t size, size_t count, FILE *stream, size_t buf_size)
{
	size_t total;
	// the normal function reports an overflow of the product
	if (!__builtin_mul_overflow(size, count, &total))
		CHECK_WRITE("fread", total, buf_size);
	return bionic_fread(buf, size, count, stream);
}

size_t bionic___fwrite_chk(const void *buf, size_t size, size_t count, FILE *stream, size_t buf_size)
{
	size_t total;
	if (!__builtin_mul_overflow(size, count, &total))
		CHECK_READ("fwrite", total, buf_size);
	return bionic_fwrite(buf, size, count, stream);
}

char *bionic___getcwd_chk(char *buf, size_t size, size_t buf_size)
{
	CHECK_WRITE("getcwd", size, buf_size);
	return getcwd(buf, size);
}

void *bionic___memchr_chk(const void *s, int c, size_t n, size_t size)
{
	CHECK_READ("memchr", n, size);
	return (void *)memchr(s, c, n);
}

void *bionic___memrchr_chk(const void *s, int c, size_t n, size_t size)
{
	CHECK_READ("memrchr", n, size);
	return (void *)memrchr(s, c, n);
}

void *bionic___memcpy_chk(void *dst, const void *src, size_t n, size_t dst_len)
{
	CHECK_COUNT("memcpy", "count", n);
	CHECK_WRITE("memcpy", n, dst_len);
	return memcpy(dst, src, n);
}

void *bionic___mempcpy_chk(void *dst, const void *src, size_t n, size_t dst_len)
{
	CHECK_COUNT("mempcpy", "count", n);
	CHECK_WRITE("mempcpy", n, dst_len);
	return mempcpy(dst, src, n);
}

void *bionic___memmove_chk(void *dst, const void *src, size_t n, size_t dst_len)
{
	CHECK_WRITE("memmove", n, dst_len);
	return memmove(dst, src, n);
}

void *bionic___memset_chk(void *dst, int c, size_t n, size_t dst_len)
{
	CHECK_COUNT("memset", "count", n);
	CHECK_WRITE("memset", n, dst_len);
	return memset(dst, c, n);
}

void check_pollfds(const char *name, size_t size, nfds_t count)
{
	size_t length = size / sizeof(struct pollfd);
	if (__builtin_expect(length < count, 0))
		fortify_fatal("%s: %zu-element pollfd array too small for %u fds", name, length, (unsigned)count);
}

int bionic___poll_chk(struct pollfd *fds, nfds_t count, int timeout, size_t size)
{
	check_pollfds("poll", size, count);
	return poll(fds, count, timeout);
}

ssize_t bionic___read_chk(int fd, void *buf, size_t count, size_t buf_size)
{
	CHECK_COUNT("read", "count", count);
	CHECK_WRITE("read", count, buf_size);
	return read(fd, buf, count);
}

ssize_t bionic___write_chk(int fd, const void *buf, size_t count, size_t buf_size)
{
	CHECK_COUNT("write", "count", count);
	CHECK_READ("write", count, buf_size);
	return write(fd, buf, count);
}

#define POSITIONED(name, type) \
	ssize_t bionic___pread##name##_chk(int fd, void *buf, size_t count, type offset, size_t buf_size) \
	{ \
		CHECK_COUNT("pread" #name, "count", count); \
		CHECK_WRITE("pread" #name, count, buf_size); \
		return pread(fd, buf, count, offset); \
	} \
	ssize_t bionic___pwrite##name##_chk(int fd, const void *buf, size_t count, type offset, size_t buf_size) \
	{ \
		CHECK_COUNT("pwrite" #name, "count", count); \
		CHECK_READ("pwrite" #name, count, buf_size); \
		return pwrite(fd, buf, count, offset); \
	}
POSITIONED(, long)
POSITIONED(64, int64_t)

ssize_t bionic___readlink_chk(const char *path, char *buf, size_t size, size_t buf_size)
{
	CHECK_COUNT("readlink", "size", size);
	CHECK_WRITE("readlink", size, buf_size);
	return readlink(path, buf, size);
}

ssize_t bionic___readlinkat_chk(int fd, const char *path, char *buf, size_t size, size_t buf_size)
{
	CHECK_COUNT("readlinkat", "size", size);
	CHECK_WRITE("readlinkat", size, buf_size);
	return readlinkat(fd, path, buf, size);
}

ssize_t bionic___recvfrom_chk(int fd, void *buf, size_t size, size_t buf_size, int flags, struct sockaddr *address, socklen_t *length)
{
	CHECK_WRITE("recvfrom", size, buf_size);
	return recvfrom(fd, buf, size, flags, address, length);
}

ssize_t bionic___sendto_chk(int fd, const void *buf, size_t size, size_t buf_size, int flags, const struct sockaddr *address, socklen_t length)
{
	CHECK_READ("sendto", size, buf_size);
	return sendto(fd, buf, size, flags, address, length);
}

size_t bionic___strlen_chk(const char *s, size_t size)
{
	size_t length = strlen(s);
	if (__builtin_expect(length >= size, 0))
		fortify_fatal("strlen: detected read past end of buffer");
	return length;
}

char *bionic___strcpy_chk(char *dst, const char *src, size_t dst_len)
{
	size_t size = strlen(src) + 1;
	CHECK_WRITE("strcpy", size, dst_len);
	return memcpy(dst, src, size);
}

char *bionic___stpcpy_chk(char *dst, const char *src, size_t dst_len)
{
	size_t size = strlen(src) + 1;
	CHECK_WRITE("stpcpy", size, dst_len);
	return (char *)memcpy(dst, src, size) + size - 1;
}

char *bionic___strcat_chk(char *dst, const char *src, size_t dst_len)
{
	size_t used = bionic___strlen_chk(dst, dst_len), size = strlen(src) + 1;
	if (__builtin_expect(size > dst_len - used, 0))
		fortify_fatal("strcat: prevented write past end of %zu-byte buffer", dst_len);
	memcpy(dst + used, src, size);
	return dst;
}

char *bionic___strncat_chk(char *dst, const char *src, size_t n, size_t dst_len)
{
	if (!n)
		return dst;
	size_t used = bionic___strlen_chk(dst, dst_len), length = strnlen(src, n);
	if (__builtin_expect(length >= dst_len - used, 0))
		fortify_fatal("strncat: prevented write past end of buffer");
	memcpy(dst + used, src, length);
	dst[used + length] = 0;
	return dst;
}

char *bionic___strncpy_chk(char *dst, const char *src, size_t n, size_t dst_len)
{
	CHECK_WRITE("strncpy", n, dst_len);
	return strncpy(dst, src, n);
}

char *bionic___stpncpy_chk(char *dst, const char *src, size_t n, size_t dst_len)
{
	CHECK_WRITE("stpncpy", n, dst_len);
	return stpncpy(dst, src, n);
}

static inline void check_source(const char *name, const char *src, size_t n, size_t src_len)
{
	// The terminator also belongs to the bytes that the copy reads.
	if (__builtin_expect(n > src_len && strnlen(src, src_len) == src_len, 0))
		fortify_fatal("%s: detected read past end of %zu-byte buffer", name, src_len);
}

char *bionic___strncpy_chk2(char *dst, const char *src, size_t n, size_t dst_len, size_t src_len)
{
	CHECK_WRITE("strncpy", n, dst_len);
	check_source("strncpy", src, n, src_len);
	return strncpy(dst, src, n);
}

char *bionic___stpncpy_chk2(char *dst, const char *src, size_t n, size_t dst_len, size_t src_len)
{
	CHECK_WRITE("stpncpy", n, dst_len);
	check_source("stpncpy", src, n, src_len);
	return stpncpy(dst, src, n);
}

// glibc has strlcpy and strlcat only from 2.38.
size_t bionic___strlcpy_chk(char *dst, const char *src, size_t size, size_t dst_len)
{
	CHECK_WRITE("strlcpy", size, dst_len);
	size_t length = strlen(src);
	if (size) {
		size_t n = length < size - 1 ? length : size - 1;
		memcpy(dst, src, n);
		dst[n] = 0;
	}
	return length;
}

size_t bionic___strlcat_chk(char *dst, const char *src, size_t size, size_t dst_len)
{
	CHECK_WRITE("strlcat", size, dst_len);
	size_t used = strnlen(dst, size), length = strlen(src);
	if (used < size) {
		size_t count = length < size - used ? length : size - used - 1;
		memcpy(dst + used, src, count);
		dst[used + count] = 0;
	}
	return used + length;
}

char *bionic___strchr_chk(const char *p, int ch, size_t size)
{
	for (;; ++p, size--) {
		if (__builtin_expect(!size, 0))
			fortify_fatal("strchr: prevented read past end of buffer");
		if (*p == (char)ch)
			return (char *)p;
		if (!*p)
			return NULL;
	}
}

char *bionic___strrchr_chk(const char *p, int ch, size_t size)
{
	for (const char *save = NULL;; ++p, size--) {
		if (__builtin_expect(!size, 0))
			fortify_fatal("strrchr: prevented read past end of buffer");
		if (*p == (char)ch)
			save = p;
		if (!*p)
			return (char *)save;
	}
}

mode_t bionic___umask_chk(mode_t mode)
{
	if (__builtin_expect((mode & 0777) != mode, 0))
		fortify_fatal("umask: called with invalid mask %o", mode);
	return umask(mode);
}

int bionic_open(const char *path, int flags, ...);
int bionic_openat(int dirfd, const char *path, int flags, ...);

static inline void check_open(int flags)
{
	if (__builtin_expect(flags & O_CREAT || (flags & O_TMPFILE) == O_TMPFILE, 0))
		fortify_fatal("open: called with O_CREAT/O_TMPFILE but no mode");
}

int bionic___open_2(const char *path, int flags)
{
	check_open(flags);
	return bionic_open(path, flags);
}

int bionic___openat_2(int fd, const char *path, int flags)
{
	check_open(flags);
	return bionic_openat(fd, path, flags);
}

int bionic_vsnprintf(char *, size_t, const char *, va_list);

int bionic___vsnprintf_chk(char *dst, size_t size, int flags, size_t dst_len, const char *format, va_list ap)
{
	(void)flags;
	CHECK_WRITE("vsnprintf", size, dst_len);
	return bionic_vsnprintf(dst, size, format, ap);
}

int bionic___snprintf_chk(char *dst, size_t size, int flags, size_t dst_len, const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	int result = bionic___vsnprintf_chk(dst, size, flags, dst_len, format, ap);
	va_end(ap);
	return result;
}

int bionic___vsprintf_chk(char *dst, int flags, size_t dst_len, const char *format, va_list ap)
{
	(void)flags;
	// The compiler uses SIZE_MAX for an unknown size.
	int result = bionic_vsnprintf(dst, dst_len == SIZE_MAX ? SSIZE_MAX : dst_len, format, ap);
	CHECK_WRITE("vsprintf", result + 1, dst_len);
	return result;
}

int bionic___sprintf_chk(char *dst, int flags, size_t dst_len, const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	int result = bionic___vsprintf_chk(dst, flags, dst_len, format, ap);
	va_end(ap);
	return result;
}
