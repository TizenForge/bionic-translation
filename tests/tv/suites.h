#pragma once
#include <stdbool.h>
#include <sys/types.h>

/* Starts a suite in a process group of its own. The output of the suite goes to the file descriptor output. */
pid_t suites_start(const char *app_dir, const char *data_dir, const char *suite, char **options, int option_count, int output);
