/*
 * bionic ignores every locale argument: it classifies wide characters as Unicode and does the rest as in C.
 * The host functions read through the argument, so LC_GLOBAL_LOCALE (the result of a plain uselocale(0)) crashes them.
 * The variants without an argument follow the host program, where GTK and ART call setlocale(LC_ALL, "").
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

#include "libc-locale.h"

locale_t create_utf8_locale(locale_t base)
{
	static const char *const names[] = { "C.UTF-8", "C.utf8", "en_US.UTF-8" };
	locale_t locale = (locale_t)0;
	for (size_t i = 0; !locale && i < sizeof(names) / sizeof(names[0]); i++)
		locale = newlocale(LC_CTYPE_MASK, names[i], base);
	return locale;
}

locale_t bionic_locale(void)
{
	static locale_t shared;
	locale_t locale = __atomic_load_n(&shared, __ATOMIC_ACQUIRE);
	if (__builtin_expect(!!locale, 1))
		return locale;
	int saved = errno; // a format can contain %m
	locale = create_utf8_locale((locale_t)0);
	if (!locale)
		locale = newlocale(LC_ALL_MASK, "C", (locale_t)0);
	errno = saved;
	locale_t other = (locale_t)0;
	if (__atomic_compare_exchange_n(&shared, &other, locale, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return locale;
	freelocale(locale);
	return other;
}

#define ONLY_L(type, name, parameters, ...) \
	type bionic_##name##_l parameters { (void)ignored; return name##_l(__VA_ARGS__, bionic_locale()); }
#define PLAIN(type, name, parameters, ...) \
	type bionic_##name parameters { return name##_l(__VA_ARGS__, bionic_locale()); }

#define CTYPE(name) ONLY_L(int, name, (int c, locale_t ignored), c)
CTYPE(isalnum)
CTYPE(isalpha)
CTYPE(isblank)
CTYPE(iscntrl)
CTYPE(isdigit)
CTYPE(isgraph)
CTYPE(islower)
CTYPE(isprint)
CTYPE(ispunct)
CTYPE(isspace)
CTYPE(isupper)
CTYPE(isxdigit)
CTYPE(tolower)
CTYPE(toupper)

// Turkish changes the case of "i" in the host functions.
int bionic_tolower(int c)
{
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int bionic_toupper(int c)
{
	return c >= 'a' && c <= 'z' ? c - 32 : c;
}

#define WCTYPE(type, name) \
	ONLY_L(type, name, (wint_t c, locale_t ignored), c) \
	PLAIN(type, name, (wint_t c), c)
WCTYPE(int, iswalnum)
WCTYPE(int, iswalpha)
WCTYPE(int, iswblank)
WCTYPE(int, iswcntrl)
WCTYPE(int, iswdigit)
WCTYPE(int, iswgraph)
WCTYPE(int, iswlower)
WCTYPE(int, iswprint)
WCTYPE(int, iswpunct)
WCTYPE(int, iswspace)
WCTYPE(int, iswupper)
WCTYPE(int, iswxdigit)
WCTYPE(wint_t, towlower)
WCTYPE(wint_t, towupper)

ONLY_L(wctype_t, wctype, (const char *name, locale_t ignored), name)
PLAIN(wctype_t, wctype, (const char *name), name)
ONLY_L(int, iswctype, (wint_t c, wctype_t type, locale_t ignored), c, type)
PLAIN(int, iswctype, (wint_t c, wctype_t type), c, type)
wctrans_t bionic_wctrans(const char *name)
{
	wctrans_t map = wctrans_l(name, bionic_locale());
	if (!map)
		errno = EINVAL;
	return map;
}

wctrans_t bionic_wctrans_l(const char *name, locale_t ignored)
{
	(void)ignored;
	return bionic_wctrans(name);
}

wint_t bionic_towctrans(wint_t c, wctrans_t map)
{
	if (!map) {
		errno = EINVAL;
		return c;
	}
	return towctrans_l(c, map, bionic_locale());
}

wint_t bionic_towctrans_l(wint_t c, wctrans_t map, locale_t ignored)
{
	(void)ignored;
	return bionic_towctrans(c, map);
}

static int in_ranges(const uint32_t (*ranges)[2], size_t count, uint32_t c)
{
	for (size_t i = 0; i < count; i++) {
		if (c >= ranges[i][0] && c <= ranges[i][1])
			return 1;
	}
	return 0;
}

// Android uses ICU. The old tables of the host have no width for some characters, and other choices for these ranges.
int bionic_wcwidth(wchar_t c)
{
	// format characters, default ignorable characters, and the vowels and trailing consonants of Hangul
	static const uint32_t zero[][2] = {
		{ 0x00ad, 0x00ad }, { 0x034f, 0x034f }, { 0x0600, 0x0605 }, { 0x061c, 0x061c }, { 0x06dd, 0x06dd },
		{ 0x070f, 0x070f }, { 0x08e2, 0x08e2 }, { 0x115f, 0x11ff }, { 0x17b4, 0x17b5 }, { 0x180b, 0x180f },
		{ 0x200b, 0x200f }, { 0x202a, 0x202e }, { 0x2060, 0x206f }, { 0x3164, 0x3164 }, { 0xd7b0, 0xd7c6 },
		{ 0xd7cb, 0xd7fb }, { 0xfe00, 0xfe0f }, { 0xfeff, 0xfeff }, { 0xffa0, 0xffa0 }, { 0xfff0, 0xfffb },
		{ 0x110bd, 0x110bd }, { 0x110cd, 0x110cd }, { 0x1bca0, 0x1bca3 }, { 0x1d173, 0x1d17a }, { 0xe0000, 0xe0fff },
	};
	static const uint32_t wide[][2] = {
		{ 0x1100, 0x115e }, { 0x3248, 0x324f }, { 0x3400, 0x9fff }, { 0xa960, 0xa97c }, { 0xac00, 0xd7a3 },
		{ 0xf900, 0xfaff }, { 0x20000, 0x2fffd }, { 0x30000, 0x3fffd },
	};
	if (c >= 0x20 && c < 0x7f)
		return 1;
	if (!c)
		return 0;
	if (c <= 0xa0)
		return -1;
	if (in_ranges(zero, sizeof(zero) / sizeof(zero[0]), c))
		return 0;
	if (in_ranges(wide, sizeof(wide) / sizeof(wide[0]), c))
		return 2;
	int width = IN_BIONIC_LOCALE(int, wcwidth(c));
	return width < 0 ? 1 : width;
}

int bionic_wcswidth(const wchar_t *s, size_t n)
{
	int total = 0;
	for (; n-- && *s; s++) {
		int width = bionic_wcwidth(*s);
		if (width < 0)
			return -1;
		total += width;
	}
	return total;
}

#define BOTH(type, name, parameters, parameters_l, ...) \
	ONLY_L(type, name, parameters_l, __VA_ARGS__) \
	PLAIN(type, name, parameters, __VA_ARGS__)
#define COLLATE(prefix, character) \
	BOTH(int, prefix##coll, (const character *a, const character *b), (const character *a, const character *b, locale_t ignored), a, b) \
	BOTH(size_t, prefix##xfrm, (character *dst, const character *src, size_t n), (character *dst, const character *src, size_t n, locale_t ignored), dst, src, n)
COLLATE(str, char)
COLLATE(wcs, wchar_t)

BOTH(int, strcasecmp, (const char *a, const char *b), (const char *a, const char *b, locale_t ignored), a, b)
BOTH(int, strncasecmp, (const char *a, const char *b, size_t n), (const char *a, const char *b, size_t n, locale_t ignored), a, b, n)
BOTH(int, wcscasecmp, (const wchar_t *a, const wchar_t *b), (const wchar_t *a, const wchar_t *b, locale_t ignored), a, b)
BOTH(int, wcsncasecmp, (const wchar_t *a, const wchar_t *b, size_t n), (const wchar_t *a, const wchar_t *b, size_t n, locale_t ignored), a, b, n)

char *bionic_strcasestr(const char *s, const char *part)
{
	return IN_BIONIC_LOCALE(char *, strcasestr(s, part));
}

// Only ASCII characters have one byte in UTF-8.
wint_t bionic_btowc(int c)
{
	return c >= 0 && c < 0x80 ? (wint_t)c : WEOF;
}

int bionic_wctob(wint_t c)
{
	return c < 0x80 ? (int)c : EOF;
}

struct lconv *bionic_localeconv(void)
{
	static struct lconv conventions = {
		".", "", "", "", "", "", "", "", "", "",
		CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
		CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
	};
	return &conventions;
}

#define FLOATS(type, name, character) \
	BOTH(type, name, (const character *s, character **end), (const character *s, character **end, locale_t ignored), s, end)
#ifdef QUAD_LONG_DOUBLE
#define LONG_DOUBLE(name, host, character) \
	__float128 bionic_##name(const character *s, character **end) { return host##_l(s, end, bionic_locale()); } \
	__float128 bionic_##name##_l(const character *s, character **end, locale_t ignored) { (void)ignored; return bionic_##name(s, end); }
#else
#define LONG_DOUBLE(name, host, character) FLOATS(long double, name, character)
#endif
FLOATS(float, strtof, char)
FLOATS(double, strtod, char)
LONG_DOUBLE(strtold, strtof128, char)

// Applications can leave tm_zone empty. bionic then takes the name from tm_isdst.
static const struct tm *name_zone(const struct tm *tm, struct tm *copy)
{
	if (tm->tm_zone && *tm->tm_zone)
		return tm;
	*copy = *tm;
	copy->tm_zone = !tm->tm_isdst ? tzname[0] : tm->tm_isdst > 0 && daylight ? tzname[1] : "";
	// glibc replaces an empty name unless tm_isdst is negative.
	if (!*copy->tm_zone)
		copy->tm_isdst = -1;
	return copy;
}

#ifndef __LP64__
int64_t bionic_mktime64(struct tm *tm);

// The host uses its 32-bit time_t for "%s".
static char *insert_seconds(const char *format, const struct tm *tm)
{
	const char *s = format;
	while ((s = strchr(s, '%')) && s[1] && s[1] != 's')
		s += 2;
	if (!s || !s[1])
		return NULL;
	struct tm copy = *tm;
	char *result;
	return asprintf(&result, "%.*s%lld%s", (int)(s - format), format, (long long)bionic_mktime64(&copy), s + 2) < 0 ? NULL : result;
}
#endif

size_t bionic_strftime(char *s, size_t n, const char *format, const struct tm *tm)
{
#ifndef __LP64__
	char *expanded = insert_seconds(format, tm);
	if (expanded) {
		size_t length = bionic_strftime(s, n, expanded, tm);
		free(expanded);
		return length;
	}
#endif
	struct tm copy;
	return strftime_l(s, n, format, strchr(format, 'Z') ? name_zone(tm, &copy) : tm, bionic_locale());
}

size_t bionic_strftime_l(char *s, size_t n, const char *format, const struct tm *tm, locale_t ignored)
{
	(void)ignored;
	return bionic_strftime(s, n, format, tm);
}


double bionic_atof(const char *s)
{
	return strtod_l(s, NULL, bionic_locale());
}

#ifdef __GLIBC__
FLOATS(float, wcstof, wchar_t)
FLOATS(double, wcstod, wchar_t)
LONG_DOUBLE(wcstold, wcstof128, wchar_t)
#endif

// The integer conversions do not depend on the locale, and musl has no variants with an argument.
#define INTEGERS(type, name, character) \
	type bionic_##name##_l(const character *s, character **end, int base, locale_t ignored) { (void)ignored; return name(s, end, base); }
INTEGERS(long, strtol, char)
INTEGERS(unsigned long, strtoul, char)
INTEGERS(long long, strtoll, char)
INTEGERS(unsigned long long, strtoull, char)
INTEGERS(long, wcstol, wchar_t)
INTEGERS(unsigned long, wcstoul, wchar_t)
INTEGERS(long long, wcstoll, wchar_t)
INTEGERS(unsigned long long, wcstoull, wchar_t)

size_t bionic_wcsftime(wchar_t *s, size_t n, const wchar_t *format, const struct tm *tm)
{
	struct tm copy;
	return IN_BIONIC_LOCALE(size_t, wcsftime(s, n, format, wcschr(format, 'Z') ? name_zone(tm, &copy) : tm));
}

size_t bionic_wcsftime_l(wchar_t *s, size_t n, const wchar_t *format, const struct tm *tm, locale_t ignored)
{
	(void)ignored;
	return bionic_wcsftime(s, n, format, tm);
}
