#pragma once

#include <stdbool.h>

int fdtrack_create(int fd, const char *function);
void fdtrack_close(int fd);
void fdtrack_fork(void);

/* Returns true with EMFILE if the kernel would stop the process for a call that needs count new descriptors from the number first. */
bool fd_table_is_full(int first, int count);
