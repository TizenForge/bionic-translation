#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "libc-fdsan.h"
#include "libc-fdtrack.h"

enum { OWNER_FILE = 1, OWNER_DIR = 2, OWNER_GENERIC = 255 };
enum { LEVEL_DISABLED, LEVEL_WARN_ONCE, LEVEL_WARN_ALWAYS, LEVEL_FATAL };

#define BLOCK_SIZE 1024

typedef _Atomic uint64_t owner_tag;

static owner_tag first_block[BLOCK_SIZE];
static owner_tag *_Atomic blocks[1024] = { first_block };
// Android starts with LEVEL_FATAL, but host libraries can close a descriptor without a record here.
static _Atomic int error_level = LEVEL_DISABLED;
static pid_t process;

static void reset_process(void)
{
	process = syscall(SYS_getpid);
	error_level = LEVEL_DISABLED;
}

static void reset_child(void)
{
	reset_process();
	fdtrack_fork();
}

__attribute__((constructor))
static void init_fdsan(void)
{
	reset_process();
	pthread_atfork(NULL, NULL, reset_child);
}

// A vfork child shares the records with its parent, but not the descriptors.
bool fdsan_is_vforked(void)
{
	return syscall(SYS_getpid) != process;
}

static owner_tag *find_tag(int fd, bool create)
{
	size_t index = (unsigned)fd / BLOCK_SIZE;
	if (fd < 0 || index >= sizeof(blocks) / sizeof(blocks[0]))
		return NULL;
	owner_tag *block = blocks[index];
	if (!block && create) {
		// close must be safe in a signal handler, so malloc is not possible.
		owner_tag *new_block = mmap(NULL, BLOCK_SIZE * sizeof(owner_tag), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (new_block == MAP_FAILED)
			return NULL;
		if (atomic_compare_exchange_strong(&blocks[index], &block, new_block))
			block = new_block;
		else
			munmap(new_block, BLOCK_SIZE * sizeof(owner_tag));
	}
	return block ? &block[fd % BLOCK_SIZE] : NULL;
}

__attribute__((format(printf, 1, 2)))
static void report(const char *format, ...)
{
	int level = error_level;
	if (level == LEVEL_DISABLED)
		return;
	char message[512];
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	fprintf(stderr, "fdsan: %s\n", message);
	if (level == LEVEL_FATAL)
		abort();
	if (level == LEVEL_WARN_ONCE)
		atomic_compare_exchange_strong(&error_level, &level, LEVEL_DISABLED);
}

uint64_t bionic_android_fdsan_create_owner_tag(int type, uint64_t tag)
{
	if (tag && (type & 0xff) != type) {
		fprintf(stderr, "invalid android_fdsan_owner_type value: %x\n", type);
		abort();
	}
	return tag ? (uint64_t)type << 56 | (tag & 0xffffffffffffff) : 0;
}

const char *bionic_android_fdsan_get_tag_type(uint64_t tag)
{
	static const char *const names[] = {
		NULL, "FILE*", "DIR*", "unique_fd", "sqlite", "FileInputStream", "FileOutputStream", "RandomAccessFile",
		"ParcelFileDescriptor", "ART FdFile", "DatagramSocketImpl", "SocketImpl", "ZipArchive",
	};
	unsigned type = tag >> 56;
	if (type && type < sizeof(names) / sizeof(names[0]))
		return names[type];
	// A native pointer can have all high bits set.
	if (type == OWNER_GENERIC && tag >> 48 != 0xffff)
		return "Java object of unknown type";
	return "native object of unknown type";
}

uint64_t bionic_android_fdsan_get_tag_value(uint64_t tag)
{
	return (int64_t)(tag << 8) >> 8;
}

uint64_t bionic_android_fdsan_get_owner_tag(int fd)
{
	owner_tag *tag = find_tag(fd, false);
	return tag ? *tag : 0;
}

int bionic_android_fdsan_get_error_level(void)
{
	return error_level;
}

int bionic_android_fdsan_set_error_level(int level)
{
	return fdsan_is_vforked() ? error_level : atomic_exchange(&error_level, level);
}

#define OWNER "%s 0x%" PRIx64
#define OWNER_ARGS(tag) bionic_android_fdsan_get_tag_type(tag), bionic_android_fdsan_get_tag_value(tag)

static bool replace_tag(int fd, uint64_t expected, uint64_t new_tag, uint64_t *actual)
{
	owner_tag *tag = find_tag(fd, expected || new_tag);
	*actual = expected;
	return !tag || atomic_compare_exchange_strong(tag, actual, new_tag);
}

void bionic_android_fdsan_exchange_owner_tag(int fd, uint64_t expected, uint64_t new_tag)
{
	uint64_t actual;
	if (fd < 0 || fdsan_is_vforked() || replace_tag(fd, expected, new_tag, &actual))
		return;
	if (expected && actual)
		report("failed to exchange ownership of file descriptor: fd %d is owned by " OWNER ", was expected to be owned by " OWNER,
		       fd, OWNER_ARGS(actual), OWNER_ARGS(expected));
	else if (expected)
		report("failed to exchange ownership of file descriptor: fd %d is unowned, was expected to be owned by " OWNER, fd, OWNER_ARGS(expected));
	else
		report("failed to exchange ownership of file descriptor: fd %d is owned by " OWNER ", was expected to be unowned", fd, OWNER_ARGS(actual));
}

static void release(int fd, uint64_t expected)
{
	uint64_t actual;
	if (replace_tag(fd, expected, 0, &actual))
		return;
	if (expected && actual)
		report("attempted to close file descriptor %d, expected to be owned by " OWNER ", actually owned by " OWNER, fd, OWNER_ARGS(expected), OWNER_ARGS(actual));
	else if (expected)
		report("attempted to close file descriptor %d, expected to be owned by " OWNER ", actually unowned", fd, OWNER_ARGS(expected));
	else
		report("attempted to close file descriptor %d, expected to be unowned, actually owned by " OWNER, fd, OWNER_ARGS(actual));
}

int bionic_android_fdsan_close_with_tag(int fd, uint64_t expected)
{
	fdtrack_close(fd); // first, because another thread can get the number after close
	bool check = fd >= 0 && (expected || bionic_android_fdsan_get_owner_tag(fd)) && !fdsan_is_vforked();
	if (check)
		release(fd, expected);
	int result = close(fd);
	if (check && expected && result == -1 && errno == EBADF) {
		report("double-close of file descriptor %d detected", fd);
		errno = EBADF;
	}
	return result;
}

int bionic_close(int fd)
{
	int result = bionic_android_fdsan_close_with_tag(fd, 0);
	// Linux closes the descriptor also if a signal interrupts the call.
	return result == -1 && errno == EINTR ? 0 : result;
}

/* A host library can open a stream or a directory without an owner, so the release accepts this state. */
static void release_known(int fd, uint64_t expected)
{
	if (bionic_android_fdsan_get_owner_tag(fd) && !fdsan_is_vforked())
		release(fd, expected);
}

/* A record of an older owner is wrong for a new descriptor. It remains if a host library closes the old descriptor. */
static void own_new(int fd, uint64_t new_tag)
{
	owner_tag *tag = fdsan_is_vforked() ? NULL : find_tag(fd, true);
	if (tag)
		*tag = new_tag;
}

static uint64_t file_tag(FILE *f)
{
	return bionic_android_fdsan_create_owner_tag(OWNER_FILE, (uintptr_t)f);
}

FILE *fdsan_own_file(FILE *f)
{
	if (f)
		bionic_android_fdsan_exchange_owner_tag(fileno(f), 0, file_tag(f));
	return f;
}

FILE *fdsan_own_new_file(FILE *f)
{
	if (f)
		own_new(fileno(f), file_tag(f));
	return f;
}

void fdsan_release_file(FILE *f)
{
	int error = errno, fd = f ? fileno(f) : -1;
	errno = error;
	release_known(fd, file_tag(f));
}

static uint64_t directory_tag(DIR *directory)
{
	return bionic_android_fdsan_create_owner_tag(OWNER_DIR, (uintptr_t)directory);
}

DIR *bionic_opendir(const char *path)
{
	DIR *directory = fd_table_is_full(0, 1) ? NULL : open_directory(path);
	if (directory)
		own_new(dirfd(directory), directory_tag(directory));
	return directory;
}

DIR *bionic_fdopendir(int fd)
{
	DIR *directory = fdopendir(fd);
	if (directory)
		bionic_android_fdsan_exchange_owner_tag(fd, 0, directory_tag(directory));
	return directory;
}

int bionic_closedir(DIR *directory)
{
	if (!directory) {
		errno = EINVAL;
		return -1;
	}
	release_known(dirfd(directory), directory_tag(directory));
	return closedir(directory);
}
