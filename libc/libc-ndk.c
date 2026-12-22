/* Functions of the NDK that the host does not have. */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

#include "libc-stdio.h"

// <string.h> of the NDK gives this name to the basename that does not change its argument
const char *bionic___gnu_basename(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

const char *getprogname(void);

// A host program can have a name with a directory, for example on Tizen. The name is empty if the program has no arguments.
const char *bionic_getprogname(void)
{
	const char *name = getprogname();
	return name && *name ? bionic___gnu_basename(name) : "<unknown>";
}

int bionic_at_quick_exit(void (*function)(void))
{
	return at_quick_exit(function);
}

void *bionic_memset_explicit(void *dst, int c, size_t size)
{
	memset(dst, c, size);
	__asm__ volatile("" :: "r"(dst) : "memory");
	return dst;
}

int bionic_tcgetwinsize(int fd, struct winsize *size)
{
	return ioctl(fd, TIOCGWINSZ, size);
}

int bionic_tcsetwinsize(int fd, const struct winsize *size)
{
	return ioctl(fd, TIOCSWINSZ, size);
}

int bionic_isfinite(double x)
{
	return __builtin_isfinite(x);
}

int bionic_isnormal(double x)
{
	return __builtin_isnormal(x);
}

int bionic___isthreaded = 1;

#ifdef __GLIBC__
void bionic___fseterr(FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	flockfile(f);
	f->_flags |= 0x20; // _IO_ERR_SEEN
	funlockfile(f);
}

size_t bionic___freadahead(FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	size_t size = f->_IO_read_end - f->_IO_read_ptr;
	if (f->_flags & 0x100) // _IO_IN_BACKUP
		size += f->_IO_save_end - f->_IO_save_base;
	return size;
}
#endif

#if defined(__arm__)
int bionic___atomic_cmpxchg(int old, int new, volatile int *pointer)
{
	return __sync_val_compare_and_swap(pointer, old, new) != old;
}

int bionic___atomic_swap(int new, volatile int *pointer)
{
	return __atomic_exchange_n(pointer, new, __ATOMIC_SEQ_CST);
}

int bionic___atomic_dec(volatile int *pointer)
{
	return __sync_fetch_and_sub(pointer, 1);
}

int bionic___atomic_inc(volatile int *pointer)
{
	return __sync_fetch_and_add(pointer, 1);
}
#endif

/* libbsd passes a 64-bit offset to the seek function, and the function of a 32-bit app takes 32 bits. */
struct functions {
	void *cookie;
	int (*read)(void *, char *, int);
	int (*write)(void *, const char *, int);
	long (*seek)(void *, long, int);
	int64_t (*seek64)(void *, int64_t, int);
	int (*close)(void *);
};

static ssize_t read_cookie(void *data, char *buffer, size_t size)
{
	struct functions *f = data;
	return f->read(f->cookie, buffer, size > INT32_MAX ? INT32_MAX : (int)size);
}

static ssize_t write_cookie(void *data, const char *buffer, size_t size)
{
	struct functions *f = data;
	int written = f->write(f->cookie, buffer, size > INT32_MAX ? INT32_MAX : (int)size);
	return written < 0 ? 0 : written; // fopencookie reports an error with 0
}

static int seek_cookie(void *data, int64_t *offset, int whence)
{
	struct functions *f = data;
	int64_t result;
	if (f->seek64) {
		result = f->seek64(f->cookie, *offset, whence);
	} else if (f->seek) {
		if (*offset != (long)*offset) {
			errno = EOVERFLOW;
			return -1;
		}
		result = f->seek(f->cookie, (long)*offset, whence);
	} else {
		errno = ESPIPE;
		return -1;
	}
	if (result < 0) {
		if (result != -1) // a 32-bit position above 2 GiB
			errno = EOVERFLOW;
		return -1;
	}
	*offset = result;
	return 0;
}

static int close_cookie(void *data)
{
	struct functions *f = data;
	int result = f->close ? f->close(f->cookie) : 0;
	free(f);
	return result;
}

static FILE *open_functions(struct functions functions)
{
	if (!functions.read && !functions.write) {
		errno = EINVAL;
		return NULL;
	}
	struct functions *data = malloc(sizeof(*data));
	if (!data)
		return NULL;
	*data = functions;
	FILE *f = fopencookie(data, !functions.write ? "r" : functions.read ? "r+" : "w", (cookie_io_functions_t){
		.read = functions.read ? read_cookie : NULL,
		.write = functions.write ? write_cookie : NULL,
		.seek = seek_cookie,
		.close = close_cookie,
	});
	if (!f)
		free(data);
	return f;
}

FILE *bionic_funopen(const void *cookie, int (*read)(void *, char *, int), int (*write)(void *, const char *, int),
                     long (*seek)(void *, long, int), int (*close)(void *))
{
	return open_functions((struct functions){ (void *)cookie, read, write, seek, NULL, close });
}

FILE *bionic_funopen64(const void *cookie, int (*read)(void *, char *, int), int (*write)(void *, const char *, int),
                       int64_t (*seek)(void *, int64_t, int), int (*close)(void *))
{
	return open_functions((struct functions){ (void *)cookie, read, write, NULL, seek, close });
}

// This number is the same on all architectures, and the headers of glibc 2.24 do not have it.
int bionic_pidfd_send_signal(int fd, int sig, siginfo_t *info, unsigned int flags)
{
	return syscall(424, fd, sig, info, flags);
}

int bionic_mlock2(const void *address, size_t size, int flags)
{
	return syscall(SYS_mlock2, address, size, flags);
}
