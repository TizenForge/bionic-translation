#pragma once

#include <limits.h>
#include <poll.h>
#include <stddef.h>

__attribute__((visibility("hidden"), noreturn, cold, format(printf, 1, 2)))
void fortify_fatal(const char *format, ...);

__attribute__((visibility("hidden")))
void check_pollfds(const char *name, size_t size, nfds_t count);

#define CHECK_COUNT(name, identifier, value) do { \
	if (__builtin_expect((size_t)(value) > SSIZE_MAX, 0)) \
		fortify_fatal(name ": " identifier " %zu > SSIZE_MAX", (size_t)(value)); \
} while (0)
