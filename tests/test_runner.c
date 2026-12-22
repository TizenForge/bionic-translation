#define _GNU_SOURCE
#include <alloca.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <dlfcn.h>

#include "../linker/dlfcn.h"
#include "../linker/linker.h"
#include "../linker/linker_tls.h"
#include "cts_skips.h"

void init__r_debug(void);
void init_stack_guard(void);
void bionic_android_set_application_target_sdk_version(int version);

extern char **environ;
extern _Thread_local uintptr_t TLS[];

static char *argv0;
static char *program;
static bool is_library;
static char **initial_environment;

#define PROGRAM_OPTION "--android-program"
#define LINKER "/system/bin/linker"
// the programs that start before the APEX modules exist
#define BOOTSTRAP_LINKER "/system/bin/bootstrap/linker"

/* RTLD_NEXT finds nothing if dlopen loaded this file. */
static void *shim_function(const char *name)
{
	void *libc = dlopen("libc_bio.so.0", RTLD_LAZY);
	void *function = libc ? dlsym(libc, name) : NULL;
	if (!function) {
		fprintf(stderr, "test_runner: %s\n", dlerror());
		abort();
	}
	return function;
}

/* The tests compare the path of the executable with the path of the test program. */
static ssize_t read_program_path(char *buffer, size_t size)
{
	size_t length = strnlen(program, size);
	memcpy(buffer, program, length);
	return length;
}

static bool is_program_link(const char *path)
{
	return program && path && !strcmp(path, "/proc/self/exe");
}

ssize_t bionic_readlink(const char *path, char *buffer, size_t size)
{
	return is_program_link(path) ? read_program_path(buffer, size) : readlink(path, buffer, size);
}

ssize_t bionic___readlink_chk(const char *path, char *buffer, size_t size, size_t buffer_size)
{
	ssize_t (*next)(const char *, char *, size_t, size_t) = shim_function("bionic___readlink_chk");
	return is_program_link(path) && size <= buffer_size ? read_program_path(buffer, size) : next(path, buffer, size, buffer_size);
}

char *bionic_realpath(const char *path, char *result)
{
	char *(*next)(const char *, char *) = shim_function("bionic_realpath");
	return next(is_program_link(path) ? program : path, result);
}

/* Android demands that the files of the properties belong to root, and a program in the sandbox cannot change the owner. */
static bool is_property_file(int fd)
{
	const char directory[] = "/dev/__properties__/";
	char link[32], path[sizeof(directory)] = { 0 };
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	return readlink(link, path, sizeof(path) - 1) > 0 && !strcmp(path, directory);
}

int bionic_fstat(int fd, struct stat *buffer)
{
	int (*next)(int, struct stat *) = shim_function("bionic_fstat");
	int result = next(fd, buffer);
	if (!result && is_property_file(fd))
		buffer->st_uid = buffer->st_gid = 0;
	return result;
}

int bionic_fstat64(int fd, struct stat *buffer)
{
	return bionic_fstat(fd, buffer);
}

FILE * bionic_popen(const char* command, const char* mode)
{
	/* The caller makes the list of the tests if the system cannot start this program again. */
	if (getenv("TEST_RUNNER_LIST") && strstr(command, "--gtest_list_tests"))
		return popen("cat \"$TEST_RUNNER_LIST\"", mode);

	/* Only the test program is an Android executable. */
	if (!strstr(command, "CtsBionicTestCases") && !strstr(command, "--gtest_")) {
		FILE *(*next)(const char *, const char *) = shim_function("bionic_popen");
		return next(command, mode);
	}

	/* A program starts as a program, and the bionic tests are a library. */
	char *new_command;
	if (asprintf(&new_command, is_library ? "%s %s" : "%s " PROGRAM_OPTION " '%s' 0 %s", argv0, is_library ? command : program, command) < 0)
		return NULL;
	unsetenv("QEMU_GDB"); // don't ask
	return popen(new_command, mode);
}

static bool is_linker(const char *path)
{
	return !strcmp(path, LINKER) || !strcmp(path, LINKER "64") || !strcmp(path, BOOTSTRAP_LINKER) || !strcmp(path, BOOTSTRAP_LINKER "64");
}

static bool is_android_program(const char *path)
{
	ElfW(Ehdr) header;
	ElfW(Phdr) segment;
	char interpreter[sizeof(BOOTSTRAP_LINKER "64")] = { 0 };
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	bool found = read(fd, &header, sizeof(header)) == sizeof(header) && !memcmp(header.e_ident, ELFMAG, SELFMAG);
	for (int i = 0; found && i < header.e_phnum; i++) {
		if (pread(fd, &segment, sizeof(segment), header.e_phoff + i * sizeof(segment)) != sizeof(segment))
			break;
		if (segment.p_type == PT_INTERP && segment.p_filesz <= sizeof(interpreter))
			pread(fd, interpreter, segment.p_filesz, segment.p_offset);
	}
	close(fd);
	return is_linker(interpreter);
}

static size_t count_strings(char *const *list)
{
	size_t count = 0;
	while (list && list[count])
		count++;
	return count;
}

/* A program that passes its environment must not give the library path of the host to the Android linker. */
static bool is_host_variable(const char *variable)
{
	if (strncmp(variable, "LD_LIBRARY_PATH=", strlen("LD_LIBRARY_PATH=")))
		return false;
	for (char **initial = initial_environment; *initial; initial++)
		if (!strcmp(*initial, variable))
			return true;
	return false;
}

/* The computer has no Android linker, so this program starts again and replaces it. It needs its own environment. */
int bionic_execve(const char *path, char *const *argv, char *const *envp)
{
	if (is_program_link(path))
		path = program;
	if (!path || (!is_linker(path) && !is_android_program(path)))
		return execve(path, argv, envp);
	size_t argc = count_strings(argv), envc = count_strings(envp), count = 0, variables = 0;
	char number[24];
	char **arguments = alloca((argc + envc + 5) * sizeof(*arguments));
	arguments[count++] = argv0;
	arguments[count++] = PROGRAM_OPTION;
	arguments[count++] = (char *)path;
	arguments[count++] = number;
	for (size_t i = 0; i < envc; i++)
		if (!is_host_variable(envp[i]))
			arguments[count + variables++] = envp[i];
	count += variables;
	snprintf(number, sizeof(number), "%zu", variables);
	for (size_t i = 0; i < argc; i++)
		arguments[count++] = argv[i];
	arguments[count] = NULL;
	return execve(argv0, arguments, initial_environment);
}

int bionic_execv(const char *path, char *const *argv)
{
	return bionic_execve(path, argv, environ);
}

int bionic_execl(const char *path, const char *argument, ...)
{
	va_list list;
	size_t count = 1;
	va_start(list, argument);
	while (argument && va_arg(list, char *))
		count++;
	va_end(list);
	char **argv = alloca((count + 1) * sizeof(*argv));
	argv[0] = (char *)argument;
	va_start(list, argument);
	for (size_t i = 1; argument && i <= count; i++)
		argv[i] = va_arg(list, char *);
	va_end(list);
	return bionic_execv(path, argv);
}

__attribute__((noreturn)) static void start_at(uintptr_t entry, uintptr_t *stack)
{
#if defined(__x86_64__)
	__asm__ volatile("mov %0, %%rsp\n\txor %%edx, %%edx\n\tjmp *%1" : : "r"(stack), "r"(entry) : "rdx", "memory");
#elif defined(__i386__)
	__asm__ volatile("mov %0, %%esp\n\txor %%edx, %%edx\n\tjmp *%1" : : "r"(stack), "r"(entry) : "edx", "memory");
#elif defined(__aarch64__)
	__asm__ volatile("mov sp, %0\n\tbr %1" : : "r"(stack), "r"(entry) : "memory");
#elif defined(__arm__)
	__asm__ volatile("mov sp, %0\n\tbx %1" : : "r"(stack), "r"(entry) : "memory");
#else
#error "unknown architecture"
#endif
	__builtin_unreachable();
}

/* The behavior of the Android linker when the kernel starts it for a program, or when the user starts it. */
__attribute__((noreturn)) static void run_android_program(const char *path, int argc, char **argv)
{
	if (is_linker(path)) {
		if (argc < 2) {
			printf("Usage: %s program [arguments...]\n", path);
			exit(0);
		}
		path = argv[1];
		argc--;
		argv++;
		if (is_linker(path)) {
			fprintf(stderr, "error: linker cannot load itself\n");
			exit(EXIT_FAILURE);
		}
	}
	program = realpath(path, NULL) ?: strdup(path);
	const char *name = strrchr(argc ? argv[0] : path, '/');
	program_invocation_short_name = name ? (char *)name + 1 : argv[0];
	apkenv_set_program_arguments(argc, argv);
	apkenv_is_quiet = true;

	void *handle = bionic_dlopen(path, RTLD_NOW);
	if (!handle) {
		const char *message = bionic_dlerror(), *prefix = "dlopen failed: ";
		message += strncmp(message, prefix, strlen(prefix)) ? 0 : strlen(prefix);
		fprintf(stderr, "CANNOT LINK EXECUTABLE \"%s\": %s\n", argc ? argv[0] : path, message);
		exit(EXIT_FAILURE);
	}
	const soinfo *si = (const soinfo *)((uintptr_t)handle & ~(uintptr_t)1);

	/* The kernel gives a program the number of arguments, the arguments, the environment and the auxiliary vector. */
	size_t envc = count_strings(environ), count = 0;
	uintptr_t *stack = alloca((argc + envc + 8) * sizeof(*stack));
	stack = (uintptr_t *)(((uintptr_t)stack + 15) & ~(uintptr_t)15);
	stack[count++] = argc;
	for (int i = 0; i < argc; i++)
		stack[count++] = (uintptr_t)argv[i];
	stack[count++] = 0;
	for (size_t i = 0; i < envc; i++)
		stack[count++] = (uintptr_t)environ[i];
	stack[count++] = 0;
	stack[count++] = AT_NULL;
	stack[count++] = 0;
	start_at(si->base + ((const ElfW(Ehdr) *)si->base)->e_entry, stack);
}

/* The host loader must not see the variables of the Android linker. */
static void use_android_environment(char **variables, int count)
{
	for (int i = 0; i < count; i++) {
		const char *value = strchr(variables[i], '=');
		if (!strncmp(variables[i], "LD_PRELOAD=", value ? value + 1 - variables[i] : 0))
			setenv("BIONIC_LD_PRELOAD", value + 1, 1);
		else if (!strncmp(variables[i], "LD_LIBRARY_PATH=", value ? value + 1 - variables[i] : 0))
			bionic_android_update_LD_LIBRARY_PATH(value + 1);
		else
			putenv(variables[i]);
	}
}

#if !HAS_OWN_THREAD_POINTER
/* The first object is this program. */
static int give_static_tls(struct dl_phdr_info *info, size_t size, void *data)
{
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr) *segment = &info->dlpi_phdr[i];
		if (segment->p_type != PT_TLS || segment->p_filesz != segment->p_memsz)
			continue;
		char *image = (char *)info->dlpi_addr + segment->p_vaddr;
		uintptr_t page = (uintptr_t)image & -sysconf(_SC_PAGESIZE);
		if (mprotect((void *)page, (uintptr_t)image + segment->p_filesz - page, PROT_READ | PROT_WRITE))
			continue;
		__tls_set_static_area((char *)TLS - (char *)__builtin_thread_pointer(), image, segment->p_filesz);
	}
	return 1;
}
#endif

#if HAS_OWN_THREAD_POINTER
/* A library cannot have variables at a constant distance from the thread pointer, and the host uses the first words there. */
static void use_own_thread_pointer(void)
{
	void *pthread = dlopen("libpthread_bio.so.0", RTLD_LAZY);
	bool (*set_thread_blocks)(void *(*)(void), void (*)(void *, void *), void (*)(void *)) = pthread ? dlsym(pthread, "pthread_bio_set_thread_blocks") : NULL;
#if defined(__arm__)
	const size_t words = 6 + STATIC_TLS_WORDS;
#else
	const size_t words = STATIC_TLS_WORDS;
#endif
	if (set_thread_blocks && __tls_use_own_thread_pointer(TLS, words * sizeof(*TLS)))
		set_thread_blocks(__tls_allocate_block, __tls_use_block, __tls_free_block);
}
#endif

#if defined(__arm__)
asm(".pushsection .text\n.arm\n.balign 4\n.globl bionic___aeabi_read_tp\n.type bionic___aeabi_read_tp, %function\n"
    "bionic___aeabi_read_tp:\n\tmrc p15, 0, r0, c13, c0, 2\n\tbx lr\n.popsection");
#endif

/* Android starts each process with the signal of its timers blocked, and it ignores the signal of its profiler. */
static void use_android_signals(void)
{
	const uint64_t timer = UINT64_C(1) << 31;
	syscall(SYS_rt_sigprocmask, SIG_BLOCK, &timer, NULL, sizeof(timer));
	signal(38, SIG_IGN);
}

#if defined(__i386__)
/* musl doesn't have on_exit, so we have to do this shit...
 * do it on glibc as well for consistency */
static int on_exit_status = -1;
/* if we exit by means other than the CTS calling exit(),
 * count that as a failure */

void bionic_exit(int status) {
	on_exit_status = status;
	exit(status);
}

void exit_with_captured_status(void)
{
	fflush(stdout);
	fflush(stderr);
	_Exit(on_exit_status);
}
#endif

#define PROP_MSG_SETPROP2 0x00020001
#define PROP_ERROR_READ_DATA 0x08
#define PROP_ERROR_INVALID_VALUE 0x14
#define PROP_ERROR_SET_FAILED 0x24

static bool read_string(int client, char *buffer, size_t size, uint32_t *length)
{
	if (recv(client, length, sizeof(*length), MSG_WAITALL) != sizeof(*length) || *length >= size)
		return false;
	buffer[*length] = 0;
	return !*length || recv(client, buffer, *length, MSG_WAITALL) == *length;
}

static int32_t store_property(const char *name, uint32_t name_length, const char *value, uint32_t value_length)
{
	const void *(*find)(const char *) = shim_function("bionic___system_property_find");
	int (*add)(const char *, unsigned int, const char *, unsigned int) = shim_function("bionic___system_property_add");
	int (*update)(const void *, const char *, unsigned int) = shim_function("bionic___system_property_update");
	const void *info = find(name);
	if (info && !strncmp(name, "ro.", strlen("ro.")))
		return PROP_ERROR_SET_FAILED;
	return (info ? update(info, value, value_length) : add(name, name_length, value, value_length)) ? PROP_ERROR_SET_FAILED : 0;
}

static int32_t set_property(int client)
{
	size_t (*to_wide)(wchar_t *, const char *, size_t) = shim_function("bionic_mbstowcs");
	static char name[65536], value[65536];
	uint32_t command, name_length, value_length;
	if (recv(client, &command, sizeof(command), MSG_WAITALL) != sizeof(command) || command != PROP_MSG_SETPROP2)
		return PROP_ERROR_SET_FAILED;
	if (!read_string(client, name, sizeof(name), &name_length) || !read_string(client, value, sizeof(value), &value_length))
		return PROP_ERROR_READ_DATA;
	// no process here can start the system again
	if (to_wide(NULL, value, 0) == (size_t)-1 || !strcmp(name, "sys.powerctl"))
		return PROP_ERROR_INVALID_VALUE;
	return store_property(name, name_length, value, value_length);
}

/* The first process of Android stores the properties. The tests must not see this process as their child. */
static void start_property_service(char *initial)
{
	const struct sockaddr_un address = { AF_UNIX, "/dev/socket/property_service" };
	int (*area_init)(void) = shim_function("bionic___system_property_area_init");
	int (*properties_init)(void) = shim_function("bionic___system_properties_init");
	const pid_t owner = getpid();
	int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	bool is_service = server >= 0 && !bind(server, (const struct sockaddr *)&address, sizeof(address)) && !listen(server, SOMAXCONN);
	// a program that a test starts gets its own copy of the initial properties
	if ((!is_service && !*initial) || area_init()) {
		close(server);
		return;
	}
	for (char *next, *name = strtok_r(initial, ";", &next); name; name = strtok_r(NULL, ";", &next)) {
		char *value = strchr(name, '=');
		if (value)
			store_property(name, value - name, value + 1, strlen(value + 1));
	}
	if (!is_service) {
		close(server);
		properties_init();
		return;
	}
	pid_t child = fork();
	if (child == 0) {
		if (fork())
			_exit(0);
		int null = open("/dev/null", O_RDWR);
		for (int fd = 0; fd <= STDERR_FILENO; fd++)
			dup2(null, fd);
		struct pollfd request = { .fd = server, .events = POLLIN };
		while (!kill(owner, 0)) {
			if (poll(&request, 1, 1000) <= 0)
				continue;
			int client = accept4(server, NULL, NULL, SOCK_CLOEXEC);
			int32_t result = set_property(client);
			send(client, &result, sizeof(result), MSG_NOSIGNAL);
			close(client);
		}
		unlink(address.sun_path);
		_exit(0);
	}
	close(server);
	waitpid(child, NULL, 0);
	properties_init();
}

static bool has_argument(char **argv, const char *argument)
{
	while (*argv && strcmp(*argv, argument))
		argv++;
	return *argv;
}

static void *return_argument(void *arg)
{
	return arg;
}

/* A test compares the memory before and after its threads, and the heap of glibc grows if its free part is too small. */
static void reserve_heap(void)
{
	void *volatile block = malloc(64 * 1024);
	free(block);
}

static void start_first_thread(void)
{
	void *pthread = dlopen("libpthread_bio.so.0", RTLD_LAZY);
	int (*create)(pthread_t *, const void *, void *(*)(void *), void *) = pthread ? dlsym(pthread, "bionic_pthread_create") : NULL;
	int (*join)(pthread_t, void **) = pthread ? dlsym(pthread, "bionic_pthread_join") : NULL;
	pthread_t thread;
	if (create && join && !create(&thread, NULL, return_argument, NULL))
		join(thread, NULL);
}

int main(int argc, char **argv)
{
	int ret;

	if (argc < 2) {
		return 1;
	}

	argv0 = argv[0];
	const size_t count = count_strings(environ);
	initial_environment = calloc(count + 1, sizeof(*initial_environment));
	memcpy(initial_environment, environ, count * sizeof(*initial_environment));

	/* glibc before 2.34 does not run the constructors of a program that has the start files of glibc 2.34. */
	init__r_debug();
	init_stack_guard();
#if HAS_OWN_THREAD_POINTER
	use_own_thread_pointer();
#else
	dl_iterate_phdr(give_static_tls, NULL);
#endif
	use_android_signals();

	/* The libc wrapper keeps standard output and standard error, but the CTS reads the output of its test processes. */
	void *libc = dlopen("libc_bio.so.0", RTLD_LAZY);
	void (*set_keep_output)(bool) = libc ? dlsym(libc, "libc_bio_set_keep_output") : NULL;
	if (set_keep_output)
		set_keep_output(false);

	if (argc >= 4 && !strcmp(argv[1], PROGRAM_OPTION)) {
		int variables = atoi(argv[3]);
		// "name=value;name=value"
		if (getenv("CTS_PROPERTIES"))
			start_property_service(strdup(getenv("CTS_PROPERTIES")));
		use_android_environment(argv + 4, variables);
		run_android_program(argv[2], argc - 4 - variables, argv + 4 + variables);
	}
	program = realpath(argv[1], NULL);
	is_library = true;
	/* The host library keeps the first stack of an ended thread, and a test compares the memory before and after its threads. */
	start_first_thread();
	/* The host library maps its locale archive at the first use, and the same test measures that. */
	((double (*)(const char *))shim_function("bionic_atof"))("0");
	pthread_atfork(NULL, NULL, reserve_heap);
	// the service of a runner that only lists the tests holds the socket after the end of the runner
	if (!has_argument(argv, "--gtest_list_tests"))
		start_property_service((char[]){ "" });

	/* the version of a program that belongs to the system */
	bionic_android_set_application_target_sdk_version(10000);
	void *handle = bionic_dlopen(argv[1], 0);
	if(!handle) {
		fprintf(stderr, "ERROR: test_runner couldn't load the test executable: %s\n", bionic_dlerror());
		exit(1);
	}
	/* One condition examines the loaded libraries. */
	argv = skip_cts_tests(&argc, argv);

#if defined(__i386__)
	/* some desctructor registered by the static libcxx causes segfault, this is *probably* fine
	 * (this has to be called after the dlopen so our function gets called first)
	 * note: not sure what the issue is */
	atexit(exit_with_captured_status);
#endif

	typeof(int (int, char **, char **)) *main_func = bionic_dlsym(handle, "main");
	ret = main_func(argc - 1, argv + 1, environ);
#if defined(__i386__)
	_Exit(ret);
#endif
	return ret;
}
