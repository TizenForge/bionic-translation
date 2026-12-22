/* Usage: linker <directory with the fixture libraries> [<case>]; each case runs in its own process. */
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../linker/dlfcn.h"

#ifndef __LP64__
// 32-bit bionic has other values than the host
#undef RTLD_DEFAULT
#undef RTLD_NEXT
#define RTLD_DEFAULT ((void *)0xffffffff)
#define RTLD_NEXT ((void *)0xfffffffe)
#endif

int bionic_dladdr(const void *addr, Dl_info *info);

enum { ANDROID_DLEXT_USE_NAMESPACE = 0x200, ANDROID_NAMESPACE_TYPE_ISOLATED = 1 };

struct android_dlextinfo {
	uint64_t flags;
	void *reserved_addr;
	size_t reserved_size;
	int relro_fd;
	int library_fd;
	off64_t library_fd_offset;
	struct android_namespace_t *library_namespace;
};

void *bionic_android_dlopen_ext(const char *filename, int flags, const struct android_dlextinfo *info);
struct android_namespace_t *bionic_android_create_namespace(const char *name, const char *ld_path, const char *default_path, uint64_t type,
							    const char *permitted_path, struct android_namespace_t *parent);
struct android_namespace_t *bionic_android_get_exported_namespace(const char *name);
void bionic_android_dlwarning(void *obj, void (*callback)(void *obj, const char *message));
extern int bionic_dl_iterate_phdr(int (*cb)(struct dl_phdr_info *info, size_t size, void *data), void *data);

static const char *dir;

#define CHECK(x)                                                              \
	do {                                                                  \
		if (!(x)) {                                                   \
			printf("%s:%d: %s\n", __func__, __LINE__, #x);        \
			fflush(stdout);                                       \
			_exit(1);                                             \
		}                                                             \
	} while (0)

static void *load(const char *name)
{
	char path[4096];
	snprintf(path, sizeof(path), "%s/lib%s.so", dir, name);
	return bionic_dlopen(path, 2);
}

static void *must_load(const char *name)
{
	void *handle = load(name);
	if (!handle)
		printf("%s\n", bionic_dlerror());
	CHECK(handle);
	return handle;
}

#define SYM(handle, type, name) ((type)bionic_dlsym(handle, name))

static void test_load(void)
{
	void *handle = must_load("fixture_basic");
	CHECK(SYM(handle, int (*)(void), "fixture_constructed")() == 1);
	CHECK(SYM(handle, int (*)(void), "fixture_has_absent_weak")() == 0);
	CHECK(load("fixture_basic") == handle);
	CHECK(SYM(handle, int (*)(void), "fixture_constructed")() == 1);
#if defined(__arm__)
	CHECK(SYM(handle, int (*)(void), "fixture_weak"));
	CHECK(SYM(handle, void *(*)(void), "fixture_relative_target")() == bionic_dlsym(handle, "fixture_weak"));
#elif defined(__aarch64__)
	CHECK(SYM(handle, void *(*)(void), "fixture_absolute_target")() == bionic_dlsym(handle, "fixture_weak"));
#endif
}

static void test_handles(void)
{
	char path[4096];
	Dl_info info;
	snprintf(path, sizeof(path), "%s/libfixture_basic.so", dir);
	CHECK(!bionic_dlopen(path, RTLD_NOW | RTLD_NOLOAD));
	CHECK(bionic_dlerror());
	void *handle = must_load("fixture_basic");
	CHECK(bionic_dlopen(path, RTLD_NOW | RTLD_NOLOAD) == handle);
	void *function = bionic_dlsym(handle, "fixture_constructed");
	CHECK(bionic_dladdr(function, &info));
	CHECK(!strcmp(info.dli_fname, path) && !strcmp(info.dli_sname, "fixture_constructed"));
	CHECK(bionic_dlsym(RTLD_DEFAULT, "fixture_constructed") == function);
	CHECK(bionic_dlopen(NULL, RTLD_NOW));
	CHECK(bionic_dlsym(bionic_dlopen("libm.so.6", RTLD_NOW), "cos"));
	CHECK(bionic_dlsym(RTLD_NEXT, "strtol"));
}

static void test_cycle(void)
{
	void *handle = must_load("fixture_cycle_a");
	int (*result)(void) = SYM(handle, int (*)(void), "cycle_a_result");
	CHECK(result && result() == 112);
	void *other = must_load("fixture_cycle_b");
	CHECK(other != handle);
	CHECK(!bionic_dlclose(handle) && result() == 112);
	CHECK(!bionic_dlclose(other));
	CHECK(bionic_dlclose(other) == -1 && strstr(bionic_dlerror(), "invalid handle"));
	handle = must_load("fixture_cycle_a");
	CHECK(SYM(handle, int (*)(void), "cycle_a_result")() == 112);
}

static void test_scope(void)
{
	void *second = must_load("fixture_scope_2");
	CHECK(SYM(second, int (*)(void), "scope_call_2")() == 2);
	CHECK(!bionic_dlclose(second));
	/* The first library of the group that defines a symbol wins for every library of the group. */
	void *user = must_load("fixture_scope_user");
	CHECK(SYM(user, int (*)(void), "scope_result")() == 11);
	CHECK(SYM(user, int (*)(void), "scope_value")() == 1);
	CHECK(SYM(must_load("fixture_scope_2"), int (*)(void), "scope_value")() == 2);
}

static void test_optional_dependency(void)
{
	void *handle = must_load("fixture_optional");
	CHECK(!SYM(handle, int (*)(void), "optional_is_present")());
	CHECK(SYM(handle, int (*)(void), "optional_call"));
	CHECK(bionic_dlsym(handle, "fixture_constructed"));
	CHECK(!bionic_dlclose(handle));
	must_load("fixture_optional");
}

static void test_guest_flags(void)
{
#ifdef __LP64__
	const int now = 2, global = 0x100;
#else
	const int now = 0, global = 2;
#endif
	char path[4096];
	void *guest = must_load("fixture_guest");
	void *(*guest_dlopen)(const char *, int) = SYM(guest, void *(*)(const char *, int), "guest_dlopen");
	void *(*guest_dlsym)(void *, const char *) = SYM(guest, void *(*)(void *, const char *), "guest_dlsym");
	snprintf(path, sizeof(path), "%s/libfixture_scope_1.so", dir);
	void *handle = guest_dlopen(path, now);
	CHECK(handle && guest_dlsym(handle, "scope_value"));
	CHECK(!guest_dlsym(RTLD_DEFAULT, "scope_value"));
	CHECK(!bionic_dlclose(handle));
	handle = guest_dlopen(path, now | global);
	CHECK(handle && guest_dlsym(RTLD_DEFAULT, "scope_value") == bionic_dlsym(handle, "scope_value"));
}

static void test_host_handle(void)
{
	char path[4096];
	snprintf(path, sizeof(path), "%s/libfixture_wrapper.so", dir);
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	CHECK(handle);
	CHECK(!bionic_dlsym(RTLD_DEFAULT, "fixture_wrapped"));
	int (*wrapped)(void) = SYM(handle, int (*)(void), "fixture_wrapped");
	int (*wrapper_only)(void) = SYM(handle, int (*)(void), "fixture_wrapper_only");
	int (*host_only)(void) = SYM(handle, int (*)(void), "fixture_host_only");
	CHECK(wrapped && wrapped() == 2);
	CHECK(wrapper_only && wrapper_only() == 3);
	CHECK(host_only && host_only() == 4);
}

static void test_weak_dlsym(void)
{
	void *handle = must_load("fixture_basic");
	int (*weak)(void) = SYM(handle, int (*)(void), "fixture_weak");
	CHECK(weak && weak() == 7);
}

static void test_dlsym_errors(void)
{
	CHECK(!bionic_dlsym(RTLD_DEFAULT, "fixture_absent"));
	CHECK(!strcmp(bionic_dlerror(), "undefined symbol: fixture_absent"));
	void *handle = must_load("fixture_basic");
	char name[5000];
	memset(name, 'a', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	CHECK(!bionic_dlsym(handle, name));
	CHECK(bionic_dlerror());
	CHECK(!bionic_dlerror());
	CHECK(!bionic_dlsym(handle, "fixture_absent"));
	const char *error = bionic_dlerror();
	CHECK(error && strstr(error, "fixture_absent"));
}

static void *other_thread_tls(void *arg)
{
	int *(*address)(void) = arg;
	int *value = address();
	if (*value != 42)
		return NULL;
	*value = 43;
	return value;
}

static void test_tls(void)
{
	void *handle = must_load("fixture_basic");
	int *(*address)(void) = SYM(handle, int *(*)(void), "fixture_tls_address");
	CHECK(*address() == 42);
	*address() = 5;
	CHECK((uintptr_t)SYM(handle, char *(*)(void), "fixture_local_tls")() % 64 == 0);

	pthread_t thread;
	void *other;
	pthread_create(&thread, NULL, other_thread_tls, address);
	pthread_join(thread, &other);
	CHECK(other && other != address());
	CHECK(*address() == 5);
	CHECK(bionic_dlsym(handle, "fixture_tls") == address());
}

static void test_tls_of_other_library(void)
{
	void *user = must_load("fixture_user");
	void *basic = must_load("fixture_basic");
	CHECK(SYM(user, int (*)(void), "user_call")() == 7);
	CHECK(SYM(user, int *(*)(void), "user_tls_address")() == SYM(basic, int *(*)(void), "fixture_tls_address")());
}

static void test_protection(void)
{
	void *handle = must_load("fixture_basic");
	uintptr_t rodata = (uintptr_t)bionic_dlsym(handle, "fixture_rodata") + 4096;
	uintptr_t text = (uintptr_t)bionic_dlsym(handle, "fixture_constructed");
	CHECK(!strcmp((char *)rodata - 4096, "rodata"));
	FILE *maps = fopen("/proc/self/maps", "r");
	char line[4096], prot[5];
	unsigned long start, end;
	int seen = 0;
	while (fgets(line, sizeof(line), maps)) {
		if (sscanf(line, "%lx-%lx %4s", &start, &end, prot) != 3)
			continue;
		if (rodata >= start && rodata < end) {
			CHECK(!strcmp(prot, "r--p"));
			seen++;
		}
		if (text >= start && text < end) {
			CHECK(!strcmp(prot, "r-xp"));
			seen++;
		}
	}
	fclose(maps);
	CHECK(seen == 2);
}

static void write_copy(const char *name, const char *path, size_t limit, size_t offset, unsigned char value)
{
	static unsigned char data[1 << 20];
	char source[4096];
	snprintf(source, sizeof(source), "%s/lib%s.so", dir, name);
	int in = open(source, O_RDONLY);
	ssize_t size = read(in, data, sizeof(data));
	CHECK(size > 0);
	close(in);
	if (limit && (size_t)size > limit)
		size = limit;
	if (offset)
		data[offset] = value;
	int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(write(out, data, size) == size);
	close(out);
}

static void find_mapping(const void *address, char prot[5], unsigned long *inode)
{
	FILE *maps = fopen("/proc/self/maps", "r");
	char line[4096];
	unsigned long start, end;
	while (fgets(line, sizeof(line), maps)) {
		CHECK(sscanf(line, "%lx-%lx %4s %*s %*s %lu", &start, &end, prot, inode) == 4);
		if ((uintptr_t)address >= start && (uintptr_t)address < end) {
			fclose(maps);
			return;
		}
	}
	CHECK(!"mapping");
}

static void check_one_segment(void *handle, bool shared)
{
	const int *data = bionic_dlsym(handle, "one_segment_data");
	int (*sum)(void) = SYM(handle, int (*)(void), "one_segment_sum");
	char prot[5];
	unsigned long inode;
	CHECK(sum() == 6);
	find_mapping(&data[32768], prot, &inode);
	CHECK(shared ? inode : !strcmp(prot, "r-xp"));
	find_mapping(sum, prot, &inode);
	CHECK(!strcmp(prot, "r-xp"));
}

static void test_one_segment(void)
{
	check_one_segment(must_load("fixture_one_segment"), true);

	char temporary[] = "/tmp/linker_test_XXXXXX", path[4096];
	CHECK(mkdtemp(temporary));
	dl_parse_library_path(temporary, ":");
	const size_t damaged[] = { offsetof(ElfW(Ehdr), e_shoff), offsetof(ElfW(Ehdr), e_shnum), offsetof(ElfW(Ehdr), e_shentsize) };
	for (size_t i = 0; i < sizeof(damaged) / sizeof(damaged[0]); i++) {
		snprintf(path, sizeof(path), "%s/libdamaged%zu.so", temporary, i);
		write_copy("fixture_one_segment", path, 0, damaged[i], 1);
		void *handle = bionic_dlopen(path, 2);
		unlink(path);
		CHECK(handle);
		check_one_segment(handle, false);
	}
	rmdir(temporary);
}

static int visit(struct dl_phdr_info *info, size_t size, void *data)
{
	int *found = data;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		if (info->dlpi_phdr[i].p_type != PT_LOAD)
			continue;
		/* The load bias of a prelinked library can wrap around zero, so only the sum is an address. */
		ElfW(Addr) start = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
		CHECK(start && info->dlpi_phdr[i].p_memsz <= (ElfW(Addr))-1 - start);
	}
	if (strstr(info->dlpi_name, "fixture_"))
		(*found)++;
	return 0;
}

static void test_iterate(void)
{
	int found = 0;
	must_load("fixture_user");
	CHECK(bionic_dl_iterate_phdr(visit, &found) == 0);
	CHECK(found == 2);
}

struct counters {
	unsigned long long adds, subs;
	size_t entries, module;
	void *block;
};

static int read_counters(struct dl_phdr_info *info, size_t size, void *data)
{
	struct counters *counters = data;
	if (counters->entries++)
		CHECK(info->dlpi_adds == counters->adds && info->dlpi_subs == counters->subs);
	counters->adds = info->dlpi_adds;
	counters->subs = info->dlpi_subs;
	if (strstr(info->dlpi_name, "fixture_basic")) {
		counters->module = info->dlpi_tls_modid;
		counters->block = info->dlpi_tls_data;
	}
	return 0;
}

static void test_iterate_counters(void)
{
	struct counters before = { 0 }, loaded = { 0 }, used = { 0 }, after = { 0 };
	bionic_dl_iterate_phdr(read_counters, &before);
	void *handle = must_load("fixture_user");
	bionic_dl_iterate_phdr(read_counters, &loaded);
	CHECK(loaded.adds > before.adds && loaded.subs == before.subs);
	CHECK(loaded.module > 1 && !loaded.block);

	int *variable = SYM(handle, int *(*)(void), "user_tls_address")();
	bionic_dl_iterate_phdr(read_counters, &used);
	CHECK(used.block && (char *)variable >= (char *)used.block && (char *)variable < (char *)used.block + 4096);

	CHECK(bionic_dlclose(handle) == 0);
	bionic_dl_iterate_phdr(read_counters, &after);
	CHECK(after.adds == loaded.adds && after.subs > loaded.subs && after.entries == before.entries);
}

static void test_failed_link(void)
{
	int found = 0;
	for (int i = 0; i < 300; i++) {
		CHECK(!load("fixture_missing"));
		const char *error = bionic_dlerror();
		CHECK(error && strstr(error, "fixture_missing_function"));
	}
	CHECK(bionic_dl_iterate_phdr(visit, &found) == 0);
	CHECK(found == 0);
	CHECK(!bionic_dlsym(RTLD_DEFAULT, "fixture_absent"));
	test_load();
}

static void reload(int value)
{
	for (int i = 0; i < 300; i++) {
		void *handle = must_load("fixture_user");
		CHECK(SYM(handle, int *(*)(void), "user_tls_address")()[0] == 42);
		*SYM(handle, int *(*)(void), "user_tls_address")() = value;
		CHECK(bionic_dlclose(handle) == 0);
	}
}

static void test_print_missing(void)
{
	setenv("LINKER_PRINT_MISSING_SYMBOLS_AND_DIE", "", 1);
	CHECK(!load("fixture_missing"));
	CHECK(bionic_dlerror());
}

static void test_reload(void)
{
	reload(1);
}

#ifdef __GLIBC__
/* A test app runs this suite as a library, so its main has other arguments than the process. */
static int process_argc;
static char **process_argv;

__attribute__((constructor)) static void save_process_arguments(int argc, char **argv)
{
	process_argc = argc;
	process_argv = argv;
}
#endif

static void test_constructor_arguments(void)
{
	char **arguments, **environment;
	void *handle = must_load("fixture_basic");
	int count = SYM(handle, int (*)(char ***, char ***), "fixture_arguments")(&arguments, &environment);
	CHECK(arguments && !arguments[count]);
	CHECK(environment == environ);
#ifdef __GLIBC__
	CHECK(count == process_argc && arguments == process_argv);
#endif
}

static void test_nodelete(void)
{
	char path[4096];
	void *handle = must_load("fixture_nodelete");
	int (*call)(void) = SYM(handle, int (*)(void), "nodelete_call");
	CHECK(call() == 1);
	CHECK(bionic_dlclose(handle) == 0);
	CHECK(call() == 2);
	CHECK(load("fixture_nodelete") == handle);
	CHECK(bionic_dlclose(handle) == 0);
	CHECK(call() == 3);

	snprintf(path, sizeof(path), "%s/libfixture_basic.so", dir);
	handle = bionic_dlopen(path, RTLD_NOW | RTLD_NODELETE);
	CHECK(handle);
	call = SYM(handle, int (*)(void), "fixture_constructed");
	CHECK(bionic_dlclose(handle) == 0);
	CHECK(call() == 1);
	CHECK(load("fixture_basic") == handle);
	CHECK(call() == 1);

	handle = must_load("fixture_user");
	snprintf(path, sizeof(path), "%s/libfixture_user.so", dir);
	CHECK(bionic_dlopen(path, RTLD_NOW | RTLD_NODELETE) == handle);
	CHECK(bionic_dlclose(handle) == 0 && bionic_dlclose(handle) == 0);
	CHECK(!bionic_dlopen(path, RTLD_NOW | RTLD_NOLOAD));
}

static void test_damaged_file(void)
{
	char template[] = "/tmp/linker_test_XXXXXX", path[4096];
	CHECK(mkdtemp(template));
	dl_parse_library_path(template, ":");
	snprintf(path, sizeof(path), "%s/libdamaged.so", template);
	const struct {
		size_t limit, offset;
		unsigned char value;
	} cases[] = {
		{ 1, 0, 0 },
		{ sizeof(ElfW(Ehdr)), 0, 0 },
		{ 4096, 0, 0 },
		{ 0, EI_CLASS, sizeof(void *) == 8 ? ELFCLASS32 : ELFCLASS64 },
		{ 0, offsetof(ElfW(Ehdr), e_machine), EM_SPARC },
		{ 0, offsetof(ElfW(Ehdr), e_type), ET_EXEC },
		{ 0, offsetof(ElfW(Ehdr), e_phnum), 0 },
	};
	int accepted = -1;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		write_copy("fixture_basic", path, cases[i].limit, cases[i].offset, cases[i].value);
		if (bionic_dlopen(path, 2))
			accepted = i;
	}
	write_copy("fixture_basic", path, 0, 0, 0);
	void *handle = bionic_dlopen(path, 2);
	unlink(path);
	rmdir(template);
	CHECK(accepted == -1);
	CHECK(handle);
}

static void test_outside_library_path(void)
{
	char path[] = "/tmp/linker_test_XXXXXX", expected[4096];
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	close(fd);
	write_copy("fixture_basic", path, 0, offsetof(ElfW(Ehdr), e_type), ET_EXEC);
	void *handle = bionic_dlopen(path, 2);
	const char *error = bionic_dlerror();
	unlink(path);
	snprintf(expected, sizeof(expected), "dlopen failed: \"%s\" has unexpected e_type: 2", path);
	CHECK(!handle && error && !strcmp(error, expected));

	snprintf(expected, sizeof(expected), "dlopen failed: library \"%s\" not found", path);
	CHECK(!bionic_dlopen(path, 2) && !strcmp(bionic_dlerror(), expected));
}

static void put(unsigned char *data, unsigned value, int size)
{
	for (int i = 0; i < size; i++)
		data[i] = value >> 8 * i;
}

static void test_zip(void)
{
	enum { DATA = 4096, LOCAL = 30, ENTRY = 46, END = 22, NAME = 8 };
	static unsigned char zip[1 << 20];
	char path[] = "/tmp/linker_test_XXXXXX", library[4096];
	snprintf(library, sizeof(library), "%s/libfixture_basic.so", dir);
	int in = open(library, O_RDONLY), out = mkstemp(path);
	CHECK(in >= 0 && out >= 0);
	const ssize_t size = read(in, zip + DATA, sizeof(zip) - DATA - 4096);
	CHECK(size > 0);
	close(in);

	memcpy(zip, "PK\3\4", 4);
	put(zip + 26, NAME, 2);
	put(zip + 28, DATA - LOCAL - NAME, 2);
	memcpy(zip + LOCAL, "lib/a.so", NAME);
	unsigned char *entry = zip + DATA + size, *end = entry + ENTRY + NAME;
	memcpy(entry, "PK\1\2", 4);
	put(entry + 20, size, 4);
	put(entry + 24, size, 4);
	put(entry + 28, NAME, 2);
	memcpy(entry + ENTRY, "lib/a.so", NAME);
	memcpy(end, "PK\5\6", 4);
	put(end + 8, 1, 2);
	put(end + 10, 1, 2);
	put(end + 12, ENTRY + NAME, 4);
	put(end + 16, DATA + size, 4);
	const size_t total = end + END - zip;
	CHECK(write(out, zip, total) == (ssize_t)total);

	snprintf(library, sizeof(library), "%s!/lib/b.so", path);
	CHECK(!bionic_dlopen(library, 2));
	snprintf(library, sizeof(library), "%s!/lib/a.so", path);
	void *handle = bionic_dlopen(library, 2);
	Dl_info info = { 0 };
	const bool found = handle && bionic_dladdr(bionic_dlsym(handle, "fixture_tls_address"), &info) && strstr(info.dli_fname, "!/lib/a.so");
	if (handle)
		CHECK(bionic_dlclose(handle) == 0);

	snprintf(library, sizeof(library), "%s!/lib", path);
	struct android_dlextinfo ext = { .flags = ANDROID_DLEXT_USE_NAMESPACE };
	ext.library_namespace = bionic_android_create_namespace("zip", library, NULL, ANDROID_NAMESPACE_TYPE_ISOLATED, NULL, NULL);
	handle = bionic_android_dlopen_ext("a.so", 2, &ext);
	const bool found_in_namespace = handle && bionic_dlsym(handle, "fixture_tls_address");
	if (handle)
		CHECK(bionic_dlclose(handle) == 0);
	snprintf(library, sizeof(library), "%s!/lib/a.so", path);

	/* A damaged header must give an error or the same library. */
	for (size_t i = 0; i < LOCAL + ENTRY + NAME + END; i++) {
		const size_t offset = i < LOCAL ? i : DATA + size + i - LOCAL;
		const unsigned char damaged = ~zip[offset];
		CHECK(pwrite(out, &damaged, 1, offset) == 1);
		if ((handle = bionic_dlopen(library, 2)))
			CHECK(bionic_dlclose(handle) == 0);
		CHECK(pwrite(out, &zip[offset], 1, offset) == 1);
	}
	for (size_t length = total; length-- > total - ENTRY - NAME - END;) {
		CHECK(ftruncate(out, length) == 0);
		CHECK(!bionic_dlopen(library, 2));
	}
	close(out);
	unlink(path);
	CHECK(found);
	CHECK(found_in_namespace);
}

static void set_warning(void *obj, const char *message)
{
	*(const char **)obj = message;
}

static void test_platform_functions(void)
{
	char path[4096];
	snprintf(path, sizeof(path), "%s/libfixture_basic.so", dir);
	struct android_dlextinfo ext = { .flags = ANDROID_DLEXT_USE_NAMESPACE, .library_namespace = bionic_android_get_exported_namespace("default") };
	const char *warning = path;

	CHECK(ext.library_namespace);
	CHECK(!bionic_android_get_exported_namespace("sphal"));
	CHECK(!bionic_android_get_exported_namespace(NULL));
	void *handle = bionic_android_dlopen_ext(path, 2, &ext);
	CHECK(handle && bionic_dlclose(handle) == 0);
	bionic_android_dlwarning(&warning, set_warning);
	CHECK(!warning);
}

static void test_empty_segment(void)
{
	char temporary[] = "/tmp/linker_test_XXXXXX", path[4096];
	CHECK(mkdtemp(temporary));
	dl_parse_library_path(temporary, ":");
	snprintf(path, sizeof(path), "%s/libempty.so", temporary);
	write_copy("fixture_basic", path, 0, 0, 0);

	int fd = open(path, O_RDWR), changed = 0;
	ElfW(Ehdr) ehdr;
	CHECK(pread(fd, &ehdr, sizeof(ehdr), 0) == sizeof(ehdr));
	for (int i = 0; i < ehdr.e_phnum; i++) {
		ElfW(Phdr) phdr;
		off_t offset = ehdr.e_phoff + i * sizeof(phdr);
		CHECK(pread(fd, &phdr, sizeof(phdr), offset) == sizeof(phdr));
		if (phdr.p_type != PT_GNU_STACK)
			continue;
		phdr.p_type = PT_LOAD;
		CHECK(!phdr.p_filesz && !phdr.p_memsz);
		CHECK(pwrite(fd, &phdr, sizeof(phdr), offset) == sizeof(phdr));
		changed++;
	}
	close(fd);

	void *handle = bionic_dlopen(path, 2);
	unlink(path);
	rmdir(temporary);
	CHECK(changed == 1);
	CHECK(handle);
	int *(*address)(void) = SYM(handle, int *(*)(void), "fixture_tls_address");
	Dl_info info;
	CHECK(*address() == 42 && !dladdr(address, &info));
}

static void test_many_libraries(void)
{
	char temporary[] = "/tmp/linker_test_XXXXXX";
	CHECK(mkdtemp(temporary));
	dl_parse_library_path(temporary, ":");
	int loaded = 0;
	for (int i = 0; i < 300; i++) {
		char path[4096];
		snprintf(path, sizeof(path), "%s/libcopy%d.so", temporary, i);
		write_copy("fixture_basic", path, 0, 0, 0);
		int *(*address)(void) = NULL;
		void *handle = bionic_dlopen(path, 2);
		if (handle)
			address = SYM(handle, int *(*)(void), "fixture_tls_address");
		// bionic_dlopen falls back to the host loader, which can also load the file
		Dl_info info;
		if (address && *address() == 42 && !dladdr(address, &info))
			loaded++;
		else if (loaded == i)
			printf("library %d: %s\n", i, handle ? "wrong loader or address" : bionic_dlerror());
		unlink(path);
	}
	rmdir(temporary);
	printf("%d libraries\n", loaded);
	CHECK(loaded == 300);
}

static void test_same_file(void)
{
	char temporary[] = "/tmp/linker_test_XXXXXX", path[4096], other[4096];
	void *handle = must_load("fixture_basic");
	CHECK(mkdtemp(temporary));
	dl_parse_library_path(temporary, ":");
	snprintf(path, sizeof(path), "%s/libfixture_basic.so", temporary);
	CHECK(bionic_dlopen(path, 2) == handle);

	write_copy("fixture_basic", path, 0, 0, 0);
	CHECK(!bionic_dlopen(path, RTLD_NOW | RTLD_NOLOAD));
	void *copy = bionic_dlopen(path, 2);
	CHECK(copy && copy != handle);
	CHECK(bionic_dlsym(copy, "fixture_constructed") != bionic_dlsym(handle, "fixture_constructed"));
	CHECK(bionic_dlopen("libfixture_basic.so", 2) == handle);

	snprintf(other, sizeof(other), "%s/libother.so", temporary);
	CHECK(!symlink(path, other));
	CHECK(bionic_dlopen(other, 2) == copy && bionic_dlopen("libother.so", 2) == copy);
	unlink(other);
	unlink(path);
	rmdir(temporary);
}

static atomic_bool stop;

static int count(struct dl_phdr_info *info, size_t size, void *data)
{
	*(int *)data += info->dlpi_phnum;
	return 0;
}

static void *iterate_thread(void *arg)
{
	int total = 0;
	while (!stop) {
		dl_iterate_phdr(count, &total);
		bionic_dl_iterate_phdr(count, &total);
	}
	return NULL;
}

static void test_concurrent_iterate(void)
{
	pthread_t threads[3];
	for (int i = 0; i < 3; i++)
		pthread_create(&threads[i], NULL, iterate_thread, NULL);
	test_reload();
	stop = true;
	for (int i = 0; i < 3; i++)
		pthread_join(threads[i], NULL);
}

static void *tls_thread(void *arg)
{
	int *(*address)(void) = arg;
	while (!stop)
		CHECK(*address() == 42);
	return NULL;
}

static atomic_bool host_loads_done;

static void *load_host_libraries(void *unused)
{
	for (int i = 0; i < 3000; i++) {
		void *handle = dlopen("libBrokenLocale.so.1", RTLD_NOW);
		CHECK(handle && !dlclose(handle));
	}
	host_loads_done = true;
	return NULL;
}

static void test_concurrent_host_load(void)
{
	pthread_t thread;
	must_load("fixture_user");
	CHECK(!pthread_create(&thread, NULL, load_host_libraries, NULL));
	while (!host_loads_done) {
		struct counters counters = { 0 };
		bionic_dl_iterate_phdr(read_counters, &counters);
	}
	pthread_join(thread, NULL);
}

static void test_concurrent_tls(void)
{
	void *handle = must_load("fixture_basic");
	pthread_t threads[3];
	for (int i = 0; i < 3; i++)
		pthread_create(&threads[i], NULL, tls_thread, bionic_dlsym(handle, "fixture_tls_address"));
	reload(42);
	stop = true;
	for (int i = 0; i < 3; i++)
		pthread_join(threads[i], NULL);
}

#ifdef __GLIBC__
static void *close_before_exit(void *arg)
{
	int *count = arg;
	void *handle = must_load("fixture_thread_exit");
	int (*add)(int *) = SYM(handle, int (*)(int *), "register_thread_exit");
	CHECK(add(count) == 0 && add(count) == 0);
	CHECK(bionic_dlclose(handle) == 0);
	CHECK(*count == 0);
	return NULL;
}

static void test_thread_exit(void)
{
	char path[4096];
	pthread_t thread;
	int count = 0;
	CHECK(!pthread_create(&thread, NULL, close_before_exit, &count));
	CHECK(!pthread_join(thread, NULL));
	CHECK(count == 2);
	snprintf(path, sizeof(path), "%s/libfixture_thread_exit.so", dir);
	CHECK(!bionic_dlopen(path, RTLD_NOW | RTLD_NOLOAD));
}
#endif

static void test_packed_relocations(void)
{
	static const char *const names[] = { "fixture_packed_android", "fixture_packed_relr", "fixture_packed_android_relr" };
	void *basic = must_load("fixture_basic");
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		char path[4096];
		snprintf(path, sizeof(path), "%s/lib%s.so", dir, names[i]);
		if (access(path, F_OK)) {
			printf("skip %s, no LLD at build time\n", names[i]);
			continue;
		}
		void *handle = must_load(names[i]);
		int (*errors)(void *, void *) = SYM(handle, int (*)(void *, void *), "packed_errors");
		CHECK(errors(bionic_dlsym(basic, "fixture_weak"), bionic_dlsym(basic, "fixture_tls_address")) == 0);
	}
}

static const struct {
	const char *name;
	void (*run)(void);
} tests[] = {
#define TEST(name) { #name, test_##name }
	TEST(load),
	TEST(handles),
	TEST(host_handle),
	TEST(cycle),
	TEST(scope),
	TEST(optional_dependency),
	TEST(guest_flags),
	TEST(weak_dlsym),
	TEST(dlsym_errors),
	TEST(tls),
	TEST(tls_of_other_library),
	TEST(protection),
	TEST(one_segment),
	TEST(packed_relocations),
	TEST(iterate),
	TEST(iterate_counters),
	TEST(failed_link),
	TEST(print_missing),
	TEST(reload),
	TEST(constructor_arguments),
	TEST(nodelete),
#ifdef __GLIBC__
	TEST(thread_exit),
#endif
	TEST(damaged_file),
	TEST(outside_library_path),
	TEST(zip),
	TEST(platform_functions),
	TEST(empty_segment),
	TEST(many_libraries),
	TEST(same_file),
	TEST(concurrent_iterate),
	TEST(concurrent_host_load),
	TEST(concurrent_tls),
};

int main(int argc, char **argv)
{
	int failed = 0;
	if (argc < 2)
		return 2;
	dir = argv[1];
	dl_parse_library_path(dir, ":");
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		if (argc > 2 && strcmp(argv[2], tests[i].name))
			continue;
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0) {
			alarm(60);
			tests[i].run();
			fflush(stdout);
			_exit(0);
		}
		int status;
		waitpid(pid, &status, 0);
		if (status)
			printf("FAIL %s (%s %d)\n", tests[i].name, WIFSIGNALED(status) ? "signal" : "exit",
			       WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
		else
			printf("ok   %s\n", tests[i].name);
		failed += status != 0;
	}
	return failed != 0;
}
