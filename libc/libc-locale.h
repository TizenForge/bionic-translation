#ifndef LIBC_LOCALE_H
#define LIBC_LOCALE_H

#include <locale.h>

// The long double of Android has 128 bits on x86-64, and the host has 80 bits.
#if defined(__x86_64__) && defined(__GLIBC__) && __GLIBC_PREREQ(2, 26)
#define QUAD_LONG_DOUBLE
#endif

// UTF-8 characters and the conventions of C, whatever locale the host program selects
__attribute__((visibility("hidden"))) locale_t bionic_locale(void);
// changes the characters of base to UTF-8, or returns 0 and leaves base unchanged
__attribute__((visibility("hidden"))) locale_t create_utf8_locale(locale_t base);

#define IN_BIONIC_LOCALE(type, call) ({ \
	locale_t previous = uselocale(bionic_locale()); \
	type result = call; \
	uselocale(previous); \
	result; \
})

#endif
