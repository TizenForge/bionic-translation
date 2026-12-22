#pragma once
#include <uchar.h>

// The bytes of an unfinished UTF-8 sequence. Three are enough, because the fourth one ends the sequence.
typedef struct {
	unsigned char seq[sizeof(long)];
} bionic_mbstate_t;

size_t bionic_mbrtoc32(char32_t *result, const char *s, size_t n, bionic_mbstate_t *state);
size_t bionic_c32rtomb(char *s, char32_t c, bionic_mbstate_t *state);
