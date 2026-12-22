#pragma once

#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>

bool fdsan_is_vforked(void);
FILE *fdsan_own_file(FILE *f);
FILE *fdsan_own_new_file(FILE *f);
void fdsan_release_file(FILE *f);
