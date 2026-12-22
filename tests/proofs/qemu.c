/*
 * The behavior of Linux that QEMU does not give to a program. This program uses only the host C library and no file of the
 * shim. Each check has the names of the tests that need it. A computer or a TV prints "ok" for each check.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <unistd.h>

static int set_value(void *value)
{
	*(int *)value = 42;
	return 123;
}

static bool clone_shares_memory(void)
{
	static char stack[65536] __attribute__((aligned(16)));
	int value = 0, status;
	pid_t pid = clone(set_value, stack + sizeof(stack), CLONE_VM, &value);
	return waitpid(pid, &status, __WCLONE) == pid && value == 42;
}

static bool ptrace_exists(void)
{
	int status;
	pid_t pid = fork();
	if (!pid)
		_exit(ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0);
	return waitpid(pid, &status, 0) == pid && status == 0;
}

static bool unmapped_page_has_no_protection(void)
{
	void *page = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(page, 4096);
	return mprotect(page, 4096, PROT_NONE) && errno == ENOMEM;
}

static bool half_of_memory_is_refused(void)
{
	return mmap(NULL, (size_t)PTRDIFF_MAX + 1, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED;
}

static bool half_of_memory_is_refused_by_mremap(void)
{
	void *page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return mremap(page, 4096, (size_t)PTRDIFF_MAX + 1, MREMAP_MAYMOVE) == MAP_FAILED;
}

static bool stack_limit_changes(void)
{
	struct rlimit old, new, result;
	getrlimit(RLIMIT_STACK, &old);
	new = (struct rlimit){ 1024, old.rlim_max };
	bool changes = !setrlimit(RLIMIT_STACK, &new) && !getrlimit(RLIMIT_STACK, &result) && result.rlim_cur == 1024;
	setrlimit(RLIMIT_STACK, &old);
	return changes;
}

static bool priority_is_visible(void)
{
	long priority = -1;
	FILE *f = fopen("/proc/self/stat", "r");
	if (f && fscanf(f, "%*d (%*[^)]) %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %ld", &priority) != 1)
		priority = -1;
	return priority == 20;
}

static bool process_has_one_thread(void)
{
	int count = 0;
	DIR *tasks = opendir("/proc/self/task");
	for (struct dirent *task; (task = readdir(tasks));)
		count += task->d_name[0] != '.';
	closedir(tasks);
	return count == 1;
}

static bool signal_numbers_are_equal(void)
{
	uint64_t set = 1ull << (40 - 1), old;
	unsigned long long blocked = 0;
	char line[256];
	syscall(SYS_rt_sigprocmask, SIG_BLOCK, &set, &old, sizeof(set));
	FILE *f = fopen("/proc/self/status", "r");
	while (fgets(line, sizeof(line), f))
		sscanf(line, "SigBlk: %llx", &blocked);
	fclose(f);
	syscall(SYS_rt_sigprocmask, SIG_SETMASK, &old, NULL, sizeof(old));
	return blocked & set;
}

static uint64_t handler_mask;

static void save_mask(int signal)
{
	syscall(SYS_rt_sigprocmask, SIG_BLOCK, NULL, &handler_mask, sizeof(handler_mask));
}

static bool handler_has_full_mask(void)
{
	struct sigaction action = { .sa_handler = save_mask };
	memset(&action.sa_mask, 0xff, sizeof(action.sa_mask));
	sigaction(SIGUSR1, &action, NULL);
	raise(SIGUSR1);
	return handler_mask == (~0ull & ~(1ull << (SIGKILL - 1)) & ~(1ull << (SIGSTOP - 1)));
}

static int compare_addresses(struct dl_phdr_info *info, size_t size, void *zeros)
{
	*(int *)zeros += !info->dlpi_addr && strstr(info->dlpi_name, "vdso");
	return 0;
}

static bool vdso_has_address(void)
{
	int zeros = 0;
	dl_iterate_phdr(compare_addresses, &zeros);
	return !zeros;
}

static bool brk_is_limited(void)
{
	return (unsigned long)syscall(SYS_brk, -1L) != (unsigned long)-1 && brk((void *)-1) == -1;
}

#define ERROR(expression, error) (errno = 0, (expression) == -1 && errno == (error))

static bool msgctl_checks_number(void)
{
	return ERROR(msgctl(-1, IPC_STAT, NULL), EINVAL);
}

static bool msgrcv_checks_number(void)
{
	return ERROR(msgrcv(-1, NULL, 0, 0, 0), EINVAL);
}

static bool semop_checks_number(void)
{
	return ERROR(semop(-1, NULL, 0), EINVAL);
}

static bool semtimedop_checks_number(void)
{
	return ERROR(semtimedop(-1, NULL, 0, NULL), EINVAL);
}

static bool shmctl_checks_number(void)
{
	return ERROR(shmctl(-1, IPC_STAT, NULL), EINVAL);
}

static bool recvmmsg_checks_descriptor(void)
{
	return ERROR(recvmmsg(-1, NULL, 0, 0, NULL), EBADF);
}

static bool sendmmsg_checks_descriptor(void)
{
	return ERROR(sendmmsg(-1, NULL, 0, 0), EBADF);
}

static bool sysinfo_has_full_size(void)
{
	struct sysinfo info;
	unsigned long long kilobytes = 0;
	FILE *f = fopen("/proc/meminfo", "r");
	if (!f || fscanf(f, "MemTotal: %llu", &kilobytes) != 1 || sysinfo(&info))
		return false;
	return (unsigned long long)info.totalram * info.mem_unit / 1024 == kilobytes;
}

static void *nothing(void *argument)
{
	return argument;
}

static bool full_map_gives_error(void)
{
	pthread_t thread;
	pthread_attr_t attributes;
	int limit = 0;
	FILE *f = fopen("/proc/sys/vm/max_map_count", "r");
	if (!f || fscanf(f, "%d", &limit) != 1)
		return false;
	// glibc keeps the stacks of old threads, and none of them has this size
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 64 << 20);
	// the tests have 90 seconds
	alarm(90);
	// neighbors with different permissions stay separate
	for (int i = 0; i <= limit; i++) {
		if (mmap(NULL, 4096, i % 2 ? PROT_READ : PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED)
			return pthread_create(&thread, &attributes, nothing, NULL) != 0;
	}
	return false;
}

#define CHECK(function, tests) { function, #function, tests }

int main(void)
{
	static const struct {
		bool (*function)(void);
		const char *name, *tests;
	} checks[] = {
		CHECK(ptrace_exists, "PtraceResumptionTest.*, sys_ptrace.*"),
		CHECK(clone_shares_memory, "sched.clone"),
		CHECK(unmapped_page_has_no_protection, "dlfcn.dlclose_unload"),
		CHECK(half_of_memory_is_refused, "sys_mman.mmap_PTRDIFF_MAX"),
		CHECK(half_of_memory_is_refused_by_mremap, "sys_mman.mremap_PTRDIFF_MAX"),
		CHECK(stack_limit_changes, "pthread.pthread_attr_getstack__main_thread, unistd.sysconf_SC_ARG_MAX"),
		CHECK(priority_is_visible, "pthread.pthread_mutex_pi_wakeup"),
		CHECK(process_has_one_thread, "pthread.run_on_all_threads"),
		CHECK(signal_numbers_are_equal, "spawn.posix_spawn_POSIX_SPAWN_SETSIGDEF, spawn.posix_spawn_POSIX_SPAWN_SETSIGMASK"),
		CHECK(handler_has_full_mask, "signal.sigaction_filter, signal.sigaction64_filter"),
		CHECK(vdso_has_address, "link.r_debug"),
		CHECK(brk_is_limited, "unistd.brk_ENOMEM"),
		CHECK(msgctl_checks_number, "sys_msg.msgctl_failure"),
		CHECK(msgrcv_checks_number, "sys_msg.msgrcv_failure"),
		CHECK(semop_checks_number, "sys_sem.semop_failure"),
		CHECK(semtimedop_checks_number, "sys_sem.semtimedop_failure"),
		CHECK(shmctl_checks_number, "sys_shm.shmctl_failure"),
		CHECK(recvmmsg_checks_descriptor, "sys_socket.recvmmsg_error"),
		CHECK(sendmmsg_checks_descriptor, "sys_socket.sendmmsg_error"),
		CHECK(sysinfo_has_full_size, "sys_sysinfo.smoke"),
		CHECK(full_map_gives_error, "pthread.pthread_create__mmap_failures"),
	};
	int different = 0;
	setvbuf(stdout, NULL, _IONBF, 0);
	for (size_t i = 0; i < sizeof(checks) / sizeof(*checks); i++) {
		// each check gets its own process, because some of them damage it
		int status;
		pid_t pid = fork();
		if (!pid)
			_exit(!checks[i].function());
		waitpid(pid, &status, 0);
		printf("%-4s %s: %s\n", status ? "FAIL" : "ok", checks[i].name, checks[i].tests);
		different += status != 0;
	}
	printf("%d of %zu checks differ from a kernel\n", different, sizeof(checks) / sizeof(*checks));
	return different != 0;
}
