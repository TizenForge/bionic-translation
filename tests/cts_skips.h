#pragma once

/* Reads the file in the variable CTS_SKIPS, reports its tests as skipped and returns the arguments without these tests. */
char **skip_cts_tests(int *argc, char **argv);
