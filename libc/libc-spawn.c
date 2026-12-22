// As in Android 12, the child reports each fault with the exit status 127.
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef SYS_setresuid32
#define SYS_SET_USER SYS_setresuid32
#define SYS_SET_GROUP SYS_setresgid32
#else
#define SYS_SET_USER SYS_setresuid
#define SYS_SET_GROUP SYS_setresgid
#endif

enum {
	SPAWN_RESETIDS = 0x1,
	SPAWN_SETPGROUP = 0x2,
	SPAWN_SETSIGDEF = 0x4,
	SPAWN_SETSIGMASK = 0x8,
	SPAWN_SETSCHEDPARAM = 0x10,
	SPAWN_SETSCHEDULER = 0x20,
	SPAWN_USEVFORK = 0x40,
	SPAWN_SETSID = 0x80,
	SPAWN_FLAGS = 0xff,
};

typedef struct {
	short flags;
	pid_t group;
	int priority;
	int policy;
	uint64_t sigmask;
	uint64_t sigdefault;
} *bionic_spawnattr_t;

struct file_action {
	struct file_action *next;
	enum { OPEN, CLOSE, DUP2, CHDIR, FCHDIR } type;
	int fd, new_fd;
	int flags;
	mode_t mode;
	char path[];
};

typedef struct {
	struct file_action *first;
	struct file_action **last;
} *bionic_file_actions_t;

// The child can share the memory of the parent, so it uses the system calls without the bookkeeping of the host.
static bool prepare_signals(const bionic_spawnattr_t attr)
{
	uint64_t defaults = attr && attr->flags & SPAWN_SETSIGDEF ? attr->sigdefault : 0;
	for (int sig = 1; sig <= 64; sig++) {
		// The handler is the first member of the structure of the kernel.
		uintptr_t action[8] = { 0 };
		if (sig == SIGKILL || sig == SIGSTOP)
			continue;
		if (syscall(SYS_rt_sigaction, sig, NULL, action, sizeof(uint64_t)))
			return false;
		bool handled = action[0] != (uintptr_t)SIG_DFL && action[0] != (uintptr_t)SIG_IGN;
		if (!handled && !(defaults >> (sig - 1) & 1))
			continue;
		memset(action, 0, sizeof(action));
		if (syscall(SYS_rt_sigaction, sig, action, NULL, sizeof(uint64_t)))
			return false;
	}
	return true;
}

static bool apply_attributes(const bionic_spawnattr_t attr)
{
	if (attr->flags & SPAWN_SETPGROUP && setpgid(0, attr->group))
		return false;
	if (attr->flags & SPAWN_SETSID && setsid() == -1)
		return false;
	if (attr->flags & SPAWN_SETSCHEDULER) {
		if (syscall(SYS_sched_setscheduler, 0, attr->policy, &attr->priority))
			return false;
	} else if (attr->flags & SPAWN_SETSCHEDPARAM && syscall(SYS_sched_setparam, 0, &attr->priority)) {
		return false;
	}
	return !(attr->flags & SPAWN_RESETIDS) || (!syscall(SYS_SET_USER, -1, getuid(), -1) && !syscall(SYS_SET_GROUP, -1, getgid(), -1));
}

static bool apply_file_actions(const struct file_action *action)
{
	for (; action; action = action->next) {
		int fd = action->fd;
		switch (action->type) {
		case OPEN:
			fd = open64(action->path, action->flags, action->mode);
			if (dup2(fd, action->new_fd) < 0)
				return false;
			if (fd != action->new_fd)
				close(fd);
			break;
		case CLOSE:
			close(fd);
			break;
		case DUP2:
			if (dup2(fd, action->new_fd) < 0)
				return false;
			break;
		case CHDIR:
			if (chdir(action->path))
				return false;
			break;
		case FCHDIR:
			if (fchdir(fd))
				return false;
			break;
		}
	}
	return true;
}

static int spawn(pid_t *pid, const char *path, const bionic_file_actions_t *actions, const bionic_spawnattr_t *attrs, char *const argv[], char *const env[],
                 int (*exec)(const char *, char *const[], char *const[]))
{
	const bionic_spawnattr_t attr = attrs ? *attrs : NULL;
	short flags = attr ? attr->flags : 0;
	uint64_t all = ~UINT64_C(0), old;
	syscall(SYS_rt_sigprocmask, SIG_SETMASK, &all, &old, sizeof(all));
	// The host needs signals 32 and 33, so the child keeps their state.
	const uint64_t reserved = UINT64_C(3) << 31;
	const uint64_t mask = flags & SPAWN_SETSIGMASK ? (attr->sigmask & ~reserved) | (old & reserved) : old;

	// Android uses fork here, which copies the page tables of a large process.
	pid_t child = vfork();
	int error = errno;
	if (!child) {
		if (prepare_signals(attr) && (!attr || apply_attributes(attr)) && (!actions || apply_file_actions((*actions)->first))) {
			syscall(SYS_rt_sigprocmask, SIG_SETMASK, &mask, NULL, sizeof(mask));
			exec(path, argv, env ? env : environ);
		}
		_exit(127);
	}

	syscall(SYS_rt_sigprocmask, SIG_SETMASK, &old, NULL, sizeof(old));
	if (child < 0)
		return error;
	if (pid)
		*pid = child;
	return 0;
}

int bionic_posix_spawn(pid_t *pid, const char *path, const bionic_file_actions_t *actions, const bionic_spawnattr_t *attr, char *const argv[], char *const env[])
{
	return spawn(pid, path, actions, attr, argv, env, execve);
}

int bionic_posix_spawnp(pid_t *pid, const char *file, const bionic_file_actions_t *actions, const bionic_spawnattr_t *attr, char *const argv[], char *const env[])
{
	return spawn(pid, file, actions, attr, argv, env, execvpe);
}

int bionic_posix_spawnattr_init(bionic_spawnattr_t *attr)
{
	*attr = calloc(1, sizeof(**attr));
	return *attr ? 0 : ENOMEM;
}

int bionic_posix_spawnattr_destroy(bionic_spawnattr_t *attr)
{
	free(*attr);
	*attr = NULL;
	return 0;
}

int bionic_posix_spawnattr_setflags(bionic_spawnattr_t *attr, short flags)
{
	if (flags & ~SPAWN_FLAGS)
		return EINVAL;
	(*attr)->flags = flags;
	return 0;
}

#define GETTER(name, field, type) \
	int bionic_posix_spawnattr_get##name(const bionic_spawnattr_t *attr, type *value) \
	{ \
		*value = (*attr)->field; \
		return 0; \
	}
#define SETTER(name, field, type) \
	int bionic_posix_spawnattr_set##name(bionic_spawnattr_t *attr, type value) \
	{ \
		(*attr)->field = value; \
		return 0; \
	}
GETTER(flags, flags, short)
GETTER(pgroup, group, pid_t)
SETTER(pgroup, group, pid_t)
GETTER(schedpolicy, policy, int)
SETTER(schedpolicy, policy, int)
// The structure of bionic has only the priority.
GETTER(schedparam, priority, int)

int bionic_posix_spawnattr_setschedparam(bionic_spawnattr_t *attr, const int *priority)
{
	(*attr)->priority = *priority;
	return 0;
}

#define SIGNAL_SET(name, suffix, type) \
	GETTER(name##suffix, name, type) \
	int bionic_posix_spawnattr_set##name##suffix(bionic_spawnattr_t *attr, const type *set) \
	{ \
		(*attr)->name = *set; \
		return 0; \
	}
SIGNAL_SET(sigmask, , unsigned long)
SIGNAL_SET(sigmask, 64, uint64_t)
SIGNAL_SET(sigdefault, , unsigned long)
SIGNAL_SET(sigdefault, 64, uint64_t)

int bionic_posix_spawn_file_actions_init(bionic_file_actions_t *actions)
{
	*actions = calloc(1, sizeof(**actions));
	if (!*actions)
		return ENOMEM;
	(*actions)->last = &(*actions)->first;
	return 0;
}

int bionic_posix_spawn_file_actions_destroy(bionic_file_actions_t *actions)
{
	struct file_action *action = (*actions)->first;
	while (action) {
		struct file_action *next = action->next;
		free(action);
		action = next;
	}
	free(*actions);
	*actions = NULL;
	return 0;
}

static int add_file_action(bionic_file_actions_t actions, int type, int fd, int new_fd, const char *path, int flags, mode_t mode)
{
	struct file_action *action = malloc(sizeof(*action) + strlen(path) + 1);
	if (!action)
		return ENOMEM;
	*action = (struct file_action){ .type = type, .fd = fd, .new_fd = new_fd, .flags = flags, .mode = mode };
	strcpy(action->path, path);
	*actions->last = action;
	actions->last = &action->next;
	return 0;
}

int bionic_posix_spawn_file_actions_addopen(bionic_file_actions_t *actions, int fd, const char *path, int flags, mode_t mode)
{
	return fd < 0 ? EBADF : add_file_action(*actions, OPEN, -1, fd, path, flags, mode);
}

int bionic_posix_spawn_file_actions_addclose(bionic_file_actions_t *actions, int fd)
{
	return fd < 0 ? EBADF : add_file_action(*actions, CLOSE, fd, -1, "", 0, 0);
}

int bionic_posix_spawn_file_actions_adddup2(bionic_file_actions_t *actions, int fd, int new_fd)
{
	return fd < 0 || new_fd < 0 ? EBADF : add_file_action(*actions, DUP2, fd, new_fd, "", 0, 0);
}

int bionic_posix_spawn_file_actions_addchdir_np(bionic_file_actions_t *actions, const char *path)
{
	return add_file_action(*actions, CHDIR, -1, -1, path, 0, 0);
}

int bionic_posix_spawn_file_actions_addfchdir_np(bionic_file_actions_t *actions, int fd)
{
	return fd < 0 ? EBADF : add_file_action(*actions, FCHDIR, fd, -1, "", 0, 0);
}
