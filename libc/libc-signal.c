#include "../wrapper/verbose.h"
#include "libc-chk.h"
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <unistd.h>

// The host sigset_t has 128 bytes. bionic has an unsigned long, and sigset64_t with the 64 bits of the kernel.
// https://android.googlesource.com/platform/bionic/+/master/docs/32-bit-abi.md
typedef unsigned long bionic_sigset_t;
typedef struct {
	unsigned long bits[64 / LONG_BIT];
} bionic_sigset64_t;
#define WIDE(set) ((set) ? &(bionic_sigset64_t){ { *(set) } } : NULL)

// The host C library uses these signals for thread cancellation and setuid, and never blocks them.
#define HOST_RESERVED ((uint64_t)3 << 31)

struct bionic_sigaction {
#ifdef __LP64__
	int sa_flags;
	void (*handler)(int);
	bionic_sigset_t sa_mask;
#else
	void (*handler)(int);
	bionic_sigset_t sa_mask;
	int sa_flags;
#endif
	void (*sa_restorer)(void);
};

struct bionic_sigaction64 {
#ifdef __LP64__
	int sa_flags;
	void (*handler)(int);
	bionic_sigset64_t sa_mask;
	void (*sa_restorer)(void);
#else
	void (*handler)(int);
	int sa_flags;
	void (*sa_restorer)(void);
	bionic_sigset64_t sa_mask;
#endif
};

// ART handles faults of managed code first, and keeps the handler of the application for the other faults. Android puts
// libsigchain before libc for this purpose. The ART of ATL has these functions with a prefix, so host code avoids them.
typedef int (*sigaction_function)(int, const struct sigaction *, struct sigaction *);
typedef int (*sigprocmask_function)(int, const sigset_t *, sigset_t *);
static sigaction_function chain_sigaction;
static sigprocmask_function chain_sigprocmask;

__attribute__((constructor)) static void find_signal_chain(void)
{
	sigprocmask_function mask = (sigprocmask_function)dlsym(RTLD_DEFAULT, "sigchain_sigprocmask");
	sigaction_function action = (sigaction_function)dlsym(RTLD_DEFAULT, "sigchain_sigaction");
	__atomic_store_n(&chain_sigprocmask, mask, __ATOMIC_RELAXED);
	__atomic_store_n(&chain_sigaction, action, __ATOMIC_RELAXED);
}

static int host_sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
	// ART can load after this library
	if (act && !__atomic_load_n(&chain_sigaction, __ATOMIC_RELAXED))
		find_signal_chain();
	sigaction_function chain = __atomic_load_n(&chain_sigaction, __ATOMIC_RELAXED);
	return chain ? chain(sig, act, old) : sigaction(sig, act, old);
}

static const sigset_t *to_host(const bionic_sigset64_t *set, sigset_t *host)
{
	uint64_t bits;
	if (!set)
		return NULL;
	memcpy(&bits, set, sizeof(bits));
	bits &= ~HOST_RESERVED;
	sigemptyset(host);
	memcpy(host, &bits, sizeof(bits));
	return host;
}

static bionic_sigset64_t to_guest(const sigset_t *host)
{
	bionic_sigset64_t set;
	memcpy(&set, host, sizeof(set));
	return set;
}

static int change_set(unsigned long *set, size_t bits, int sig, int add)
{
	unsigned bit = (unsigned)sig - 1;
	if (!set || bit >= bits) {
		errno = EINVAL;
		return -1;
	}
	if (add)
		set[bit / LONG_BIT] |= 1UL << bit % LONG_BIT;
	else
		set[bit / LONG_BIT] &= ~(1UL << bit % LONG_BIT);
	return 0;
}

static int is_member(const unsigned long *set, size_t bits, int sig)
{
	unsigned bit = (unsigned)sig - 1;
	if (!set || bit >= bits) {
		errno = EINVAL;
		return -1;
	}
	return set[bit / LONG_BIT] >> bit % LONG_BIT & 1;
}

int bionic_sigaddset(bionic_sigset_t *set, int sig)
{
	return change_set(set, LONG_BIT, sig, 1);
}

int bionic_sigaddset64(bionic_sigset64_t *set, int sig)
{
	return change_set(set ? set->bits : NULL, 64, sig, 1);
}

int bionic_sigdelset(bionic_sigset_t *set, int sig)
{
	return change_set(set, LONG_BIT, sig, 0);
}

int bionic_sigdelset64(bionic_sigset64_t *set, int sig)
{
	return change_set(set ? set->bits : NULL, 64, sig, 0);
}

int bionic_sigismember(const bionic_sigset_t *set, int sig)
{
	return is_member(set, LONG_BIT, sig);
}

int bionic_sigismember64(const bionic_sigset64_t *set, int sig)
{
	return is_member(set ? set->bits : NULL, 64, sig);
}

static int set_all(void *set, size_t size, int byte)
{
	if (!set) {
		errno = EINVAL;
		return -1;
	}
	memset(set, byte, size);
	return 0;
}

int bionic_sigemptyset(bionic_sigset_t *set)
{
	return set_all(set, sizeof(*set), 0);
}

int bionic_sigemptyset64(bionic_sigset64_t *set)
{
	return set_all(set, sizeof(*set), 0);
}

int bionic_sigfillset(bionic_sigset_t *set)
{
	return set_all(set, sizeof(*set), 0xff);
}

int bionic_sigfillset64(bionic_sigset64_t *set)
{
	return set_all(set, sizeof(*set), 0xff);
}

// glibc unblocks signal 32 each time it sets the complete mask. Bionic keeps its state.
static void keep_signal_32(int how, const void *set, const sigset_t *old)
{
	uint64_t bits, signal_32 = 1ULL << 31;
	memcpy(&bits, old, sizeof(bits));
	if (set && how == SIG_SETMASK && bits & signal_32)
		syscall(SYS_rt_sigprocmask, SIG_BLOCK, &signal_32, NULL, sizeof(signal_32));
}

int bionic_pthread_sigmask64(int how, const bionic_sigset64_t *set, bionic_sigset64_t *oldset)
{
	sigset_t host, old;
	int ret = pthread_sigmask(how, to_host(set, &host), &old);
	if (!ret)
		keep_signal_32(how, set, &old);
	if (!ret && oldset)
		*oldset = to_guest(&old);
	return ret;
}

int bionic_pthread_sigmask(int how, const bionic_sigset_t *set, bionic_sigset_t *oldset)
{
	bionic_sigset64_t old;
	int ret = bionic_pthread_sigmask64(how, WIDE(set), oldset ? &old : NULL);
	if (!ret && oldset)
		*oldset = old.bits[0];
	return ret;
}

int bionic_sigprocmask64(int how, const bionic_sigset64_t *set, bionic_sigset64_t *oldset)
{
	sigset_t host, old;
	sigprocmask_function chain = __atomic_load_n(&chain_sigprocmask, __ATOMIC_RELAXED);
	int ret = (chain ? chain : sigprocmask)(how, to_host(set, &host), &old);
	if (!ret)
		keep_signal_32(how, set, &old);
	if (!ret && oldset)
		*oldset = to_guest(&old);
	return ret;
}

int bionic_sigprocmask(int how, const bionic_sigset_t *set, bionic_sigset_t *oldset)
{
	bionic_sigset64_t old;
	int ret = bionic_sigprocmask64(how, WIDE(set), oldset ? &old : NULL);
	if (!ret && oldset)
		*oldset = old.bits[0];
	return ret;
}

static int change_low_signals(int how, int mask)
{
	bionic_sigset64_t set = { { (unsigned int)mask } }, old;
	bionic_sigprocmask64(how, &set, &old);
	return old.bits[0];
}

int bionic_sigsetmask(int mask)
{
	return change_low_signals(SIG_SETMASK, mask);
}

int bionic_sigblock(int mask)
{
	return change_low_signals(SIG_BLOCK, mask);
}

int bionic_sigpending64(bionic_sigset64_t *set)
{
	sigset_t host;
	int ret = sigpending(&host);
	if (!ret)
		*set = to_guest(&host);
	return ret;
}

int bionic_sigpending(bionic_sigset_t *set)
{
	bionic_sigset64_t wide;
	int ret = bionic_sigpending64(&wide);
	if (!ret)
		*set = wide.bits[0];
	return ret;
}

int bionic_sigsuspend64(const bionic_sigset64_t *set)
{
	sigset_t host;
	return sigsuspend(to_host(set, &host));
}

int bionic_sigsuspend(const bionic_sigset_t *set)
{
	return bionic_sigsuspend64(WIDE(set));
}

// The sigpause symbol of the host is the BSD function, which takes a mask.
static int change_mask(int how, int sig)
{
	bionic_sigset64_t set = { 0 };
	return bionic_sigaddset64(&set, sig) ? -1 : bionic_sigprocmask64(how, &set, NULL);
}

/* The functions of glibc 2.24 set the complete mask again, and this unblocks signal 32. */
int bionic_sighold(int sig)
{
	return change_mask(SIG_BLOCK, sig);
}

int bionic_sigrelse(int sig)
{
	return change_mask(SIG_UNBLOCK, sig);
}

int bionic_sigpause(int sig)
{
	bionic_sigset64_t set;
	bionic_sigprocmask64(SIG_BLOCK, NULL, &set);
	return bionic_sigdelset64(&set, sig) ? -1 : bionic_sigsuspend64(&set);
}

int bionic_sigwait64(const bionic_sigset64_t *set, int *sig)
{
	sigset_t host;
	return sigwait(to_host(set, &host), sig);
}

int bionic_sigwait(const bionic_sigset_t *set, int *sig)
{
	return bionic_sigwait64(WIDE(set), sig);
}

int bionic_sigtimedwait64(const bionic_sigset64_t *set, siginfo_t *info, const struct timespec *timeout)
{
	sigset_t host;
	return sigtimedwait(to_host(set, &host), info, timeout);
}

int bionic_sigtimedwait(const bionic_sigset_t *set, siginfo_t *info, const struct timespec *timeout)
{
	return bionic_sigtimedwait64(WIDE(set), info, timeout);
}

int bionic_sigwaitinfo64(const bionic_sigset64_t *set, siginfo_t *info)
{
	sigset_t host;
	return sigwaitinfo(to_host(set, &host), info);
}

int bionic_sigwaitinfo(const bionic_sigset_t *set, siginfo_t *info)
{
	return bionic_sigwaitinfo64(WIDE(set), info);
}

int bionic_signalfd64(int fd, const bionic_sigset64_t *set, int flags)
{
	sigset_t host;
	return signalfd(fd, to_host(set, &host), flags);
}

int bionic_signalfd(int fd, const bionic_sigset_t *set, int flags)
{
	return bionic_signalfd64(fd, WIDE(set), flags);
}

int bionic_ppoll64(struct pollfd *fds, nfds_t count, const struct timespec *timeout, const bionic_sigset64_t *set)
{
	sigset_t host;
	return ppoll(fds, count, timeout, to_host(set, &host));
}

int bionic_ppoll(struct pollfd *fds, nfds_t count, const struct timespec *timeout, const bionic_sigset_t *set)
{
	return bionic_ppoll64(fds, count, timeout, WIDE(set));
}

int bionic___ppoll_chk(struct pollfd *fds, nfds_t count, const struct timespec *timeout, const bionic_sigset_t *set, size_t size)
{
	check_pollfds("ppoll", size, count);
	return bionic_ppoll(fds, count, timeout, set);
}

int bionic___ppoll64_chk(struct pollfd *fds, nfds_t count, const struct timespec *timeout, const bionic_sigset64_t *set, size_t size)
{
	check_pollfds("ppoll64", size, count);
	return bionic_ppoll64(fds, count, timeout, set);
}

int bionic_pselect64(int max, fd_set *read, fd_set *write, fd_set *error, const struct timespec *timeout, const bionic_sigset64_t *set)
{
	sigset_t host;
	return pselect(max, read, write, error, timeout, to_host(set, &host));
}

int bionic_pselect(int max, fd_set *read, fd_set *write, fd_set *error, const struct timespec *timeout, const bionic_sigset_t *set)
{
	return bionic_pselect64(max, read, write, error, timeout, WIDE(set));
}

int bionic_epoll_pwait64(int fd, struct epoll_event *events, int max, int timeout, const bionic_sigset64_t *set)
{
	sigset_t host;
	return epoll_pwait(fd, events, max, timeout, to_host(set, &host));
}

int bionic_epoll_pwait(int fd, struct epoll_event *events, int max, int timeout, const bionic_sigset_t *set)
{
	return bionic_epoll_pwait64(fd, events, max, timeout, WIDE(set));
}

int bionic_sigaction64(int sig, const struct bionic_sigaction64 *act, struct bionic_sigaction64 *oact)
{
	verbose("%d, %p, %p", sig, (void *)act, (void *)oact);

	// THREAD_SIGNAL on android used by libbacktrace
	if (sig == 33)
		sig = SIGRTMIN;

	struct sigaction host = {0}, old;
	if (act) {
		host.sa_handler = act->handler;
		host.sa_flags = act->sa_flags;
		// Android also blocks the reserved signals while the handler runs.
		memcpy(&host.sa_mask, &act->sa_mask, sizeof(act->sa_mask));
	}
	int ret = host_sigaction(sig, act ? &host : NULL, oact ? &old : NULL);
	if (!ret && oact)
		*oact = (struct bionic_sigaction64){
			.handler = old.sa_handler,
			.sa_flags = old.sa_flags,
			.sa_restorer = old.sa_restorer,
			.sa_mask = to_guest(&old.sa_mask),
		};
	return ret;
}

int bionic_sigaction(int sig, const struct bionic_sigaction *act, struct bionic_sigaction *oact)
{
	struct bionic_sigaction64 wide, old;
	if (act)
		wide = (struct bionic_sigaction64){
			.handler = act->handler,
			.sa_flags = act->sa_flags,
			.sa_mask = { { act->sa_mask } },
		};
	int ret = bionic_sigaction64(sig, act ? &wide : NULL, oact ? &old : NULL);
	if (!ret && oact)
		*oact = (struct bionic_sigaction){
			.handler = old.handler,
			.sa_flags = old.sa_flags,
			.sa_restorer = old.sa_restorer,
			.sa_mask = old.sa_mask.bits[0],
		};
	return ret;
}

void (*bionic_signal(int sig, void (*handler)(int)))(int)
{
	struct bionic_sigaction64 act = { .handler = handler, .sa_flags = SA_RESTART }, old;
	return bionic_sigaction64(sig, &act, &old) ? SIG_ERR : old.handler;
}

void (*bionic_bsd_signal(int sig, void (*handler)(int)))(int)
{
	return bionic_signal(sig, handler);
}

const char* const sys_siglist[NSIG] = {
	NULL,
	"Hangup",
	"Interrupt",
	"Quit",
	"Illegal instruction",
	"Trap",
	"Aborted",
	"Bus error",
	"Floating point exception",
	"Killed",
	"User signal 1",
	"Segmentation fault",
	"User signal 2",
	"Broken pipe",
	"Alarm clock",
	"Terminated",
	"Stack fault",
	"Child exited",
	"Continue",
	"Stopped (signal)",
	"Stopped",
	"Stopped (tty input)",
	"Stopped (tty output)",
	"Urgent I/O condition",
	"CPU time limit exceeded",
	"File size limit exceeded",
	"Virtual timer expired",
	"Profiling timer expired",
	"Window size changed",
	"I/O possible",
	"Power failure",
	"Bad system call",
};

const char* const sys_signame[NSIG] = {
	NULL,
	"HUP",
	"INT",
	"QUIT",
	"ILL",
	"TRAP",
	"ABRT",
	"BUS",
	"FPE",
	"KILL",
	"USR1",
	"SEGV",
	"USR2",
	"PIPE",
	"ALRM",
	"TERM",
	"STKFLT",
	"CHLD",
	"CONT",
	"STOP",
	"TSTP",
	"TTIN",
	"TTOU",
	"URG",
	"XCPU",
	"XFSZ",
	"VTALRM",
	"PROF",
	"WINCH",
	"IO",
	"PWR",
	"SYS",
};
