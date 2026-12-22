#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <libgen.h>
#include <linux/capability.h>
#include <nss.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "suites.h"

static char *format(const char *pattern, ...)
{
	char *text;
	va_list arguments;
	va_start(arguments, pattern);
	if (vasprintf(&text, pattern, arguments) < 0)
		abort();
	va_end(arguments);
	return text;
}

static bool write_file(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	bool written = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
	if (fd >= 0)
		close(fd);
	return written;
}

#define TEST_LIBRARIES "/data/local/tmp/lib/bionic-loader-test-libs"

static void bind_entries(const char *from, const char *to, const char *without)
{
	DIR *dir = opendir(*from ? from : "/");
	for (struct dirent *entry; dir && (entry = readdir(dir));) {
		char *source = format("%s/%s", from, entry->d_name), *target = format("%s/%s", to, entry->d_name), link[4096];
		struct stat info;
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") || strstr(without, format(" %s ", entry->d_name)) || lstat(source, &info))
			continue;
		if (S_ISLNK(info.st_mode)) {
			ssize_t length = readlink(source, link, sizeof(link) - 1);
			link[length > 0 ? length : 0] = 0;
			if (symlink(link, target))
				fprintf(stderr, "suites: cannot link %s: %s\n", source, strerror(errno));
			continue;
		}
		if (S_ISDIR(info.st_mode))
			mkdir(target, 0755);
		else
			close(open(target, O_CREAT | O_WRONLY | O_CLOEXEC, 0644));
		if (mount(source, target, NULL, MS_BIND | MS_REC, NULL))
			fprintf(stderr, "suites: cannot bind %s: %s\n", source, strerror(errno));
	}
	if (dir)
		closedir(dir);
}

static void link_entries(const char *from, const char *to)
{
	DIR *dir = opendir(from);
	for (struct dirent *entry; dir && (entry = readdir(dir));) {
		if (symlink(format("%s/%s", from, entry->d_name), format("%s/%s", to, entry->d_name)) && errno != EEXIST)
			fprintf(stderr, "suites: cannot link %s: %s\n", entry->d_name, strerror(errno));
	}
	if (dir)
		closedir(dir);
}

/* The tests create files and links beside the libraries, and the package is read-only. */
static void copy_tree(const char *from, const char *to)
{
	static char buffer[65536];
	DIR *dir = opendir(from);
	mkdir(to, 0755);
	for (struct dirent *entry; dir && (entry = readdir(dir));) {
		char *source = format("%s/%s", from, entry->d_name), *target = format("%s/%s", to, entry->d_name);
		struct stat info;
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") || stat(source, &info))
			continue;
		if (S_ISDIR(info.st_mode)) {
			copy_tree(source, target);
			continue;
		}
		int in = open(source, O_RDONLY | O_CLOEXEC), out = open(target, O_CREAT | O_WRONLY | O_CLOEXEC, 0755);
		ssize_t size;
		while ((size = read(in, buffer, sizeof(buffer))) > 0 && write(out, buffer, size) == size) {
		}
		if (in < 0 || out < 0 || size)
			fprintf(stderr, "suites: cannot copy %s: %s\n", source, strerror(errno));
		close(in);
		close(out);
	}
	if (dir)
		closedir(dir);
}

static int remove_entry(const char *path, const struct stat *info, int type, struct FTW *position)
{
	return remove(path);
}

static int wait_for(pid_t pid)
{
	int status;
	pid_t ended;
	while ((ended = waitpid(-1, &status, 0)) != pid) {
		if (ended < 0 && errno != EINTR)
			return 127;
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* Continues in a child process, because the caller of unshare() stays in its old PID namespace. */
static bool enter_child(void)
{
	pid_t pid = fork();
	if (pid > 0)
		_exit(wait_for(pid));
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	return pid == 0;
}

/* The CTS needs directories of Android, and the root of the TV is read-only. Returns the step that fails, or NULL. */
static const char *enter_sandbox(const char *root, const char *temporary, const char *libraries, const char *libc, const char *properties, const char *app_dir, const char *system_libraries)
{
	uid_t uid = getuid();
	gid_t gid = getgid();
	/* Root keeps its capabilities for the tests, and a user namespace would limit them. */
	if (unshare((uid ? CLONE_NEWUSER : 0) | CLONE_NEWNS | CLONE_NEWPID))
		return "unshare";
	if (uid) {
		write_file("/proc/self/setgroups", "deny");
		if (!write_file("/proc/self/uid_map", format("%d %d 1", uid, uid)))
			return "uid_map";
		if (!write_file("/proc/self/gid_map", format("%d %d 1", gid, gid)))
			return "gid_map";
	}
	/* The first process of the namespace ignores most signals, so the suite is the second one. */
	if (!enter_child() || !enter_child())
		return "fork";
	mkdir(root, 0755);
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL))
		return "private mounts";
	if (mount("tmpfs", root, "tmpfs", 0, "mode=755"))
		return "tmpfs";

	/* The tests need their own /dev for the property service of Android. */
	bind_entries("", root, " data dev proc ");
	/* /proc of the TV has the name "none" in the list of mounts, and the CTS looks for "proc". */
	mkdir(format("%s/proc", root), 0555);
	if (mount("proc", format("%s/proc", root), "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
		return "proc";
	mkdir(format("%s/dev", root), 0755);
	bind_entries("/dev", format("%s/dev", root), " socket __properties__ pts ptmx ");
	/* The kernel gives a terminal the name of this file, and Android has a device instead of a symbolic link. */
	char *pts = format("%s/dev/pts", root), *ptmx = format("%s/dev/ptmx", root);
	mkdir(pts, 0755);
	close(open(ptmx, O_CREAT | O_WRONLY | O_CLOEXEC, 0666));
	if (mount("devpts", pts, "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=620") || mount(format("%s/ptmx", pts), ptmx, NULL, MS_BIND, NULL))
		return "devpts";
	mkdir(format("%s/dev/socket", root), 0755);
	mkdir(format("%s/dev/__properties__", root), 0755);
	if (mount(properties, format("%s/dev/__properties__", root), NULL, MS_BIND, NULL))
		return "properties";
	mkdir(format("%s/data", root), 0755);
	mkdir(format("%s/data/local", root), 0755);
	mkdir(format("%s/data/local/tmp", root), 0777);
	/* tmpfs has no user attributes, and the linker of Android does not check the namespace of a library on tmpfs. */
	nftw(temporary, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
	if (mkdir(temporary, 0777) || mount(temporary, format("%s/data/local/tmp", root), NULL, MS_BIND, NULL))
		return "temporary files";
	mkdir(format("%s/data/local/tmp/lib", root), 0755);
	copy_tree(libraries, format("%s" TEST_LIBRARIES, root));
	mkdir(format("%s/system", root), 0755);
	mkdir(format("%s/system/lib", root), 0755);
	mkdir(format("%s/system/bin", root), 0755);
	if (symlink(libc, format("%s/system/lib/libc.so", root)) || symlink(format("%s/run-as", app_dir), format("%s/system/bin/run-as", root))
	    || symlink(format("%s/readelf", app_dir), format("%s/system/bin/readelf", root)))
		return "system files";
	link_entries("/usr/bin", format("%s/system/bin", root));
	if (symlink(system_libraries, format("%s/system/lib/arm", root)))
		return "system libraries";
	char *hosts = format("%s/data/hosts", root);
	int fd = open(hosts, O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
	close(fd);
	if (!write_file(hosts, "127.0.0.1 localhost\n::1 ip6-localhost\n") || mount(hosts, format("%s/etc/hosts", root), NULL, MS_BIND, NULL))
		return "hosts";
	if (chroot(root) || chdir("/"))
		return "chroot";

	struct __user_cap_header_struct header = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct capabilities[2] = { 0 };
	if (!uid && syscall(SYS_capget, &header, capabilities))
		return "capget";
	/* A shell of root on Android has no inheritable capabilities. */
	capabilities[0].inheritable = capabilities[1].inheritable = 0;
	return syscall(SYS_capset, &header, capabilities) ? "capset" : NULL;
}

static int run_suite(const char *suite, int argc, char **argv)
{
	char *path = format("libsuite_%s.so", suite);
	void *library = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
	int (*entry)(int, char **, char **) = library ? (int (*)(int, char **, char **))dlsym(library, "main") : NULL;
	if (!entry) {
		fprintf(stderr, "suites: cannot load %s: %s\n", path, dlerror());
		return 127;
	}
	return entry(argc, argv, environ);
}

/* The CTS program starts itself again to get the list of its tests, but the TV refuses to start it. */
static void list_tests(const char *file, const char *suite, int argc, char **argv)
{
	fflush(NULL);
	pid_t pid = fork();
	if (pid == 0) {
		int output = open(file, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
		if (output < 0)
			_exit(127);
		dup2(output, STDOUT_FILENO);
		argv[argc++] = "--gtest_list_tests";
		exit(run_suite(suite, argc, argv));
	}
	int status;
	if (pid > 0 && waitpid(pid, &status, 0) == pid && status == 0)
		setenv("TEST_RUNNER_LIST", file, 1);
	else
		fprintf(stderr, "suites: cannot list the tests\n");
}

static void run_child(const char *app_dir, const char *data_dir, const char *suite, char **options, int option_count)
{
	/* The owner of /proc/self is root in a process that is not dumpable. */
	prctl(PR_SET_DUMPABLE, 1);
	/* The .NET host has signal handlers, and a new program would start without them. */
	for (int number = 1; number <= SIGRTMAX; number++)
		sigaction(number, &(struct sigaction){ .sa_handler = SIG_DFL }, NULL);
	/* Android gives 32768 open files to each process, and the CTS opens more than the 4096 files of the TV. */
	struct rlimit files = { 32768, 32768 };
	if (setrlimit(RLIMIT_NOFILE, &files) && !getrlimit(RLIMIT_NOFILE, &files)) {
		files.rlim_cur = files.rlim_max;
		setrlimit(RLIMIT_NOFILE, &files);
	}

	/* The CTS looks for absent names, and a name server that does not answer gives another error. */
	__nss_configure_lookup("hosts", "files");

	char *cts = format("%s/cts", app_dir), *libraries = format("%s/bionic-loader-test-libs", cts);
	const char *step = enter_sandbox(format("%s/root", data_dir), format("%s/tmp-%d", data_dir, getuid()), libraries, format("%s/libc_bio.so.0", app_dir), format("%s/properties", app_dir), app_dir, format("%s/system-lib", cts));
	if (step)
		fprintf(stderr, "suites: no sandbox, the tests that use /data fail: %s: %s\n", step, strerror(errno));

	const char *temporary = step ? data_dir : "/data/local/tmp";
	setenv("XDG_DATA_DIRS", format("%s/share", app_dir), 1);
	/* The linker refuses a path outside of this variable, and the benchmark loads any library. */
	bool is_program = !strcmp(suite, "program") && option_count;
	char *search = format("%s:%s", cts, step ? libraries : TEST_LIBRARIES);
	if (is_program)
		search = format("%s/lib", dirname(strdup(options[0])));
	else if (!strcmp(suite, "bench_dlopen"))
		search = "*";
	setenv("BIONIC_LD_LIBRARY_PATH", search, 1);
	setenv("LINKER_DIE_AT_RUNTIME", "1", 1);
	setenv("LINKER_IGNORE_UNKNOWN_RELOCS", "", 1);
	setenv("TMPDIR", temporary, 1);
	setenv("PATH", format("/system/bin:%s", getenv("PATH") ?: "/usr/bin:/bin"), 1);

	setenv("CTS_SKIPS", format("%s/cts_skips.txt", app_dir), 1);

	/* Space for the suite name, three other arguments, the list option and the final NULL. */
	char **arguments = calloc(option_count + 6, sizeof(*arguments));
	int count = 0;
	if (is_program)
		suite = "cts";
	arguments[count++] = format("libsuite_%s.so", suite);
	if (is_program) {
		arguments[count++] = "--android-program";
		arguments[count++] = options[0];
		arguments[count++] = "0";
	} else if (!strcmp(suite, "cts"))
		arguments[count++] = format("%s/CtsBionicTestCases", cts);
	else if (!strcmp(suite, "linker"))
		arguments[count++] = format("%s/fixtures", app_dir);
	for (int i = 0; i < option_count; i++)
		arguments[count++] = options[i];
	if (!is_program && !strcmp(suite, "cts"))
		list_tests(format("%s/.cts-list", temporary), suite, count, arguments);
	exit(run_suite(suite, count, arguments));
}

pid_t suites_start(const char *app_dir, const char *data_dir, const char *suite, char **options, int option_count, int output)
{
	fflush(NULL);
	pid_t pid = fork();
	if (pid)
		return pid;
	setpgid(0, 0);
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	dup2(output, STDOUT_FILENO);
	dup2(output, STDERR_FILENO);
	signal(SIGPIPE, SIG_DFL);
	run_child(app_dir, data_dir, suite, options, option_count);
	_exit(127);
}
