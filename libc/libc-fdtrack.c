#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "libc-fdsan.h"
#include "libc-fdtrack.h"

enum { EVENT_CREATE, EVENT_CLOSE };

struct android_fdtrack_event {
	int fd;
	uint8_t type;
	union {
		struct {
			const char *function_name;
		} create;
	} data;
};

typedef void (*fdtrack_hook)(struct android_fdtrack_event *);

static _Atomic fdtrack_hook hook;
static atomic_bool globally_disabled;
static __thread bool thread_disabled;

bool bionic_android_fdtrack_compare_exchange_hook(fdtrack_hook *expected, fdtrack_hook value)
{
	return atomic_compare_exchange_strong(&hook, expected, value);
}

void bionic_android_fdtrack_set_globally_enabled(bool enabled)
{
	globally_disabled = !enabled;
}

bool bionic_android_fdtrack_get_enabled(void)
{
	return !thread_disabled && !globally_disabled;
}

bool bionic_android_fdtrack_set_enabled(bool enabled)
{
	bool previous = !thread_disabled;
	thread_disabled = !enabled;
	return previous;
}

void fdtrack_fork(void)
{
	globally_disabled = true;
}

static void send_event(struct android_fdtrack_event event)
{
	fdtrack_hook current = atomic_load_explicit(&hook, memory_order_acquire);
	if (__builtin_expect(!current, true) || event.fd == -1 || !bionic_android_fdtrack_get_enabled() || fdsan_is_vforked())
		return;
	int error = errno;
	thread_disabled = true;
	current(&event);
	thread_disabled = false;
	errno = error;
}

int fdtrack_create(int fd, const char *function)
{
	send_event((struct android_fdtrack_event){ .fd = fd, .type = EVENT_CREATE, .data.create.function_name = function });
	return fd;
}

void fdtrack_close(int fd)
{
	send_event((struct android_fdtrack_event){ .fd = fd, .type = EVENT_CLOSE });
}

/* The kernel of Samsung TVs sends a SIGABRT that nothing can catch to a process that gets EMFILE. Only this kernel has the file. */
static bool kernel_aborts_full_table(void)
{
	static atomic_int state;
	int known = atomic_load_explicit(&state, memory_order_relaxed);
	if (__builtin_expect(!known, false)) {
		known = access("/proc/coredump_control", F_OK) ? 1 : 2;
		atomic_store_explicit(&state, known, memory_order_relaxed);
	}
	return known == 2;
}

static bool is_free(int fd)
{
	return fcntl(fd, F_GETFD) == -1;
}

bool fd_table_is_full(int first, int count)
{
	int error = errno;
	struct rlimit limit;
	bool full = false;
	if (kernel_aborts_full_table() && !getrlimit(RLIMIT_NOFILE, &limit) && first >= 0 && (rlim_t)first < limit.rlim_cur) {
		int end = limit.rlim_cur < INT_MAX ? (int)limit.rlim_cur : INT_MAX;
		/* The kernel gives the lowest free number, so the end of the table is in use only in a process with very many files. */
		for (int fd = end - 1; fd >= first && count > 0; fd--)
			count -= is_free(fd);
		full = count > 0;
	}
	errno = full ? EMFILE : error;
	return full;
}

static int create_pair(int result, const int fds[2], const char *function)
{
	if (!result) {
		fdtrack_create(fds[0], function);
		fdtrack_create(fds[1], function);
	}
	return result;
}

int bionic_dup(int fd)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : dup(fd), "dup");
}

/* Apps that log their stdout and stderr redirect them into a pipe, but the Android log of the host writes to stderr, so every line would go round in a circle. */
static bool keep_output = true;

void libc_bio_set_keep_output(bool keep)
{
	keep_output = keep;
}

static bool is_kept(int fd)
{
	return keep_output && (fd == STDOUT_FILENO || fd == STDERR_FILENO);
}

int bionic_dup2(int old_fd, int new_fd)
{
	return fdtrack_create(is_kept(new_fd) ? new_fd : dup2(old_fd, new_fd), "dup2");
}

int bionic_dup3(int old_fd, int new_fd, int flags)
{
	return fdtrack_create(is_kept(new_fd) ? new_fd : dup3(old_fd, new_fd, flags), "dup3");
}

int bionic_fcntl(int fd, int command, ...)
{
	va_list args;
	va_start(args, command);
	void *arg = va_arg(args, void *);
	va_end(args);

	if ((command == F_DUPFD || command == F_DUPFD_CLOEXEC) && fd_table_is_full((int)(intptr_t)arg, 1))
		return -1;
	int result = fcntl(fd, command, arg);
	if (command == F_DUPFD)
		return fdtrack_create(result, "F_DUPFD");
	if (command == F_DUPFD_CLOEXEC)
		return fdtrack_create(result, "F_DUPFD_CLOEXEC");
	return result;
}

int bionic_pipe(int fds[2])
{
	return create_pair(fd_table_is_full(0, 2) ? -1 : pipe(fds), fds, "pipe");
}

int bionic_pipe2(int fds[2], int flags)
{
	return create_pair(fd_table_is_full(0, 2) ? -1 : pipe2(fds, flags), fds, "pipe2");
}

int bionic_socket(int domain, int type, int protocol)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : socket(domain, type, protocol), "socket");
}

int bionic_socketpair(int domain, int type, int protocol, int fds[2])
{
	return create_pair(fd_table_is_full(0, 2) ? -1 : socketpair(domain, type, protocol, fds), fds, "socketpair");
}

int bionic_accept(int fd, struct sockaddr *address, socklen_t *size)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : accept(fd, address, size), "accept4");
}

int bionic_accept4(int fd, struct sockaddr *address, socklen_t *size, int flags)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : accept4(fd, address, size, flags), "accept4");
}

int bionic_epoll_create(int size)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : epoll_create(size), "epoll_create");
}

int bionic_epoll_create1(int flags)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : epoll_create1(flags), "epoll_create1");
}

int bionic_eventfd(unsigned int value, int flags)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : eventfd(value, flags), "eventfd");
}

// These numbers are the same on all architectures, and the headers of glibc 2.24 do not have them.
int bionic_pidfd_open(pid_t pid, unsigned int flags)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : syscall(434, pid, flags), "pidfd_open");
}

int bionic_pidfd_getfd(int fd, int target, unsigned int flags)
{
	return fdtrack_create(fd_table_is_full(0, 1) ? -1 : syscall(438, fd, target, flags), "pidfd_getfd");
}

static void track_message(struct msghdr *message, const char *function)
{
	if (!atomic_load_explicit(&hook, memory_order_relaxed))
		return;
	for (struct cmsghdr *header = CMSG_FIRSTHDR(message); header; header = CMSG_NXTHDR(message, header)) {
		if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS)
			continue;
		for (size_t offset = 0; offset + sizeof(int) <= header->cmsg_len - CMSG_LEN(0); offset += sizeof(int)) {
			int fd;
			memcpy(&fd, CMSG_DATA(header) + offset, sizeof(fd));
			fdtrack_create(fd, function);
		}
	}
}

ssize_t bionic_recvmsg(int fd, struct msghdr *message, int flags)
{
	ssize_t size = recvmsg(fd, message, flags);
	if (size >= 0)
		track_message(message, "recvmsg");
	return size;
}

int bionic_recvmmsg(int fd, struct mmsghdr *messages, unsigned int count, int flags, struct timespec *timeout)
{
	int received = recvmmsg(fd, messages, count, flags, timeout);
	for (int i = 0; i < received; i++)
		track_message(&messages[i].msg_hdr, "recvmmsg");
	return received;
}

int bionic_getifaddrs(struct ifaddrs **list)
{
	return fd_table_is_full(0, 1) ? -1 : getifaddrs(list);
}
