/* cts_skips.txt explains the format of the file. */
#define _GNU_SOURCE
#include "cts_skips.h"

#include <errno.h>
#include <fnmatch.h>
#include <link.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FILTER "--gtest_filter="

/* QEMU gives its guest the path of the guest for the first link only. */
static bool is_qemu(void)
{
	char guest[4096] = "", real[4096] = "";
	return readlink("/proc/self/exe", guest, sizeof(guest) - 1) > 0 && readlink("/proc/thread-self/exe", real, sizeof(real) - 1) > 0 && strcmp(guest, real);
}

static bool has_tizen(void)
{
	return !access("/etc/tizen-release", F_OK);
}

static bool is_root(void)
{
	return !getuid();
}

static bool is_arm(void)
{
#ifdef __arm__
	return true;
#else
	return false;
#endif
}

static bool is_x86_64(void)
{
#ifdef __x86_64__
	return true;
#else
	return false;
#endif
}

int bionic_dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data), void *data);

struct library {
	const char *name;
	const ElfW(Phdr) *phdr;
	ElfW(Addr) bias;
	bool is_prelinked;
};

struct libraries {
	struct library *list;
	size_t count;
};

static int add_library(struct dl_phdr_info *info, size_t size, void *data)
{
	struct libraries *libraries = data;
	struct library library = { .name = info->dlpi_name, .phdr = info->dlpi_phdr, .bias = info->dlpi_addr };
	for (int i = 0; i < info->dlpi_phnum; i++) {
		if (info->dlpi_phdr[i].p_type == PT_LOAD) {
			library.is_prelinked = info->dlpi_phdr[i].p_vaddr != 0;
			break;
		}
	}
	libraries->list = realloc(libraries->list, (libraries->count + 1) * sizeof(library));
	if (!libraries->list)
		abort();
	libraries->list[libraries->count++] = library;
	return 0;
}

/* Only a prelinked library can have the bias zero or the bias of another library. A library that the shim reports twice does not count. */
static bool has_ambiguous_bias(void)
{
	struct libraries libraries = { 0 };
	bool found = false;
	bionic_dl_iterate_phdr(add_library, &libraries);
	for (size_t i = 0; !found && i < libraries.count; i++) {
		const struct library *a = &libraries.list[i];
		if (!a->is_prelinked)
			continue;
		if ((found = !a->bias))
			printf("The load bias of %s is zero.\n", a->name);
		for (size_t j = 0; !found && j < libraries.count; j++) {
			const struct library *b = &libraries.list[j];
			if ((found = a->phdr != b->phdr && a->bias == b->bias))
				printf("%s and %s have the load bias %#zx.\n", a->name, b->name, (size_t)a->bias);
		}
	}
	free(libraries.list);
	return found;
}

static bool is_true(const char *condition)
{
	static const struct {
		const char *name;
		bool (*test)(void);
	} conditions[] = {
		{ "arm", is_arm },
		{ "x86_64", is_x86_64 },
		{ "qemu", is_qemu },
		{ "tizen", has_tizen },
		{ "root", is_root },
		{ "ambiguous_bias", has_ambiguous_bias },
	};
	if (condition[0] == '!')
		return !is_true(condition + 1);
	for (size_t i = 0; i < sizeof(conditions) / sizeof(*conditions); i++) {
		if (!strcmp(condition, conditions[i].name))
			return conditions[i].test();
	}
	fprintf(stderr, "cts_skips: unknown condition %s\n", condition);
	exit(EXIT_FAILURE);
}

static bool matches_list(const char *patterns, size_t length, const char *name)
{
	char *list = strndup(patterns, length), *rest = list;
	bool found = false;
	for (char *pattern; !found && (pattern = strsep(&rest, ":"));)
		found = *pattern && !fnmatch(pattern, name, 0);
	free(list);
	return found;
}

static bool is_selected(const char *filter, const char *name)
{
	const char *negative = strchrnul(filter, '-');
	bool selected = negative == filter || matches_list(filter, negative - filter, name);
	return selected && !(*negative && matches_list(negative + 1, strlen(negative + 1), name));
}

char **skip_cts_tests(int *argc, char **argv)
{
	const char *path = getenv("CTS_SKIPS"), *filter = getenv("GTEST_FILTER") ?: "*";
	char *names = strdup(""), *reason = strdup(""), *line = NULL;
	bool list = false, in_reason = false;
	size_t size = 0, count = 0;
	if (!path || !*path)
		return argv;
	FILE *file = fopen(path, "re");
	if (!file) {
		fprintf(stderr, "cts_skips: cannot open %s: %s\n", path, strerror(errno));
		exit(EXIT_FAILURE);
	}

	char **arguments = calloc(*argc + 2, sizeof(*arguments));
	int kept = 0;
	for (int i = 0; i < *argc; i++) {
		list |= !strcmp(argv[i], "--gtest_list_tests");
		if (!strncmp(argv[i], FILTER, strlen(FILTER)))
			filter = argv[i] + strlen(FILTER);
		else
			arguments[kept++] = argv[i];
	}

	while (getline(&line, &size, file) > 0) {
		char *joined, *rest = line;
		line[strcspn(line, "\n")] = 0;
		if (line[0] == '#') {
			if (asprintf(&joined, "%s%s", in_reason ? reason : "", line + 1) < 0)
				abort();
			free(reason);
			reason = joined;
			in_reason = true;
			continue;
		}
		in_reason = false;
		const char *name = strsep(&rest, " ");
		if (!*name) {
			*reason = 0;
			continue;
		}
		if (!*reason) {
			fprintf(stderr, "cts_skips: %s has no reason\n", name);
			exit(EXIT_FAILURE);
		}
		bool skip = true;
		for (const char *condition; skip && (condition = strsep(&rest, " "));)
			skip = is_true(condition);
		/* the same test can have several lines */
		if (!skip || !is_selected(filter, name) || matches_list(names, strlen(names), name))
			continue;
		if (!list)
			printf("[ RUN      ] %s\n%s\n[  SKIPPED ] %s (0 ms)\n", name, reason + 1, name);
		if (asprintf(&joined, "%s:%s", names, name) < 0)
			abort();
		free(names);
		names = joined;
		count++;
	}
	free(line);
	free(reason);
	fclose(file);
	if (count && !list)
		printf("%zu tests do not run here. %s gives the reasons.\n\n", count, path);
	fflush(stdout);

	if (asprintf(&arguments[kept++], FILTER "%s%s%s", filter, strchr(filter, '-') ? "" : "-", names) < 0)
		abort();
	free(names);
	*argc = kept;
	/* The test program starts this program again with the new filter. */
	unsetenv("CTS_SKIPS");
	return arguments;
}
