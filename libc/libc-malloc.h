#pragma once
#include <stdbool.h>

bool malloc_is_disabled(void);

/* a copy of the open memory map, in which the memory of the allocator has the name that Android gives it */
int name_heap_in_maps(int maps, int flags);

/* call this before the allocator stops */
void prepare_iteration(void);
