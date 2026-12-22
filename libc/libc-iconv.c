// The conversions of Android 12. The modules of glibc know other names, and a system can omit them.
#include <ctype.h>
#include <errno.h>
#include <iconv.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "libc-wchar.h"

#define INVALID_ICONV ((iconv_t)-1)

enum encoding { US_ASCII, UTF_8, UTF_16_LE, UTF_16_BE, UTF_32_LE, UTF_32_BE };
enum mode { ERROR, IGNORE, TRANSLIT };

struct converter {
	enum encoding from, to;
	enum mode mode;
};

// See http://www.unicode.org/reports/tr22/#Charset_Alias_Matching.
static bool match_encoding(const char *name, const char *wanted)
{
	while (*name && *wanted) {
		while (*name && (!isalnum((unsigned char)*name) || (*name == '0' && isdigit((unsigned char)name[1]))))
			name++;
		if (tolower((unsigned char)*name) != *wanted)
			break;
		name++;
		wanted++;
	}
	return !*wanted && (!*name || !strncmp(name, "//", 2));
}

static bool parse_encoding(const char *s, enum encoding *encoding, enum mode *mode)
{
	static const struct {
		const char *name;
		enum encoding encoding;
	} names[] = {
		{ "utf8", UTF_8 }, { "ascii", US_ASCII }, { "usascii", US_ASCII }, { "utf16le", UTF_16_LE }, { "utf16be", UTF_16_BE },
		{ "utf32le", UTF_32_LE }, { "utf32be", UTF_32_BE }, { "wchart", UTF_32_LE },
	};
	const char *suffix = strstr(s, "//");
	if (suffix) {
		if (!mode)
			return false;
		if (!strcmp(suffix, "//IGNORE"))
			*mode = IGNORE;
		else if (!strcmp(suffix, "//TRANSLIT"))
			*mode = TRANSLIT;
		else
			return false;
	}
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (match_encoding(s, names[i].name)) {
			*encoding = names[i].encoding;
			return true;
		}
	}
	return false;
}

iconv_t bionic_iconv_open(const char *to, const char *from)
{
	struct converter parsed = { .mode = ERROR };
	if (!parse_encoding(from, &parsed.from, NULL) || !parse_encoding(to, &parsed.to, &parsed.mode)) {
		errno = EINVAL;
		return INVALID_ICONV;
	}
	struct converter *converter = malloc(sizeof(*converter));
	if (!converter)
		return INVALID_ICONV;
	*converter = parsed;
	return converter;
}

static uint32_t load(const char *s, size_t size, bool big)
{
	uint32_t value = 0;
	for (size_t i = 0; i < size; i++)
		value |= (uint32_t)(unsigned char)s[i] << 8 * (big ? size - 1 - i : i);
	return value;
}

static void store(char *s, uint32_t value, size_t size, bool big)
{
	for (size_t i = 0; i < size; i++)
		s[i] = value >> 8 * (big ? size - 1 - i : i);
}

/* Returns 0 or an error number. A character with the error EILSEQ has its size in *used, or 0 if no mode can skip it. */
static int decode(enum encoding from, const char *s, size_t left, uint32_t *c, size_t *used)
{
	bool big = from == UTF_16_BE || from == UTF_32_BE;
	*used = 0;
	switch (from) {
	case US_ASCII:
		*c = (unsigned char)*s;
		*used = 1;
		return *c > 0x7f ? EILSEQ : 0;
	case UTF_8: {
		bionic_mbstate_t state = { 0 };
		char32_t wide = 0;
		size_t size = bionic_mbrtoc32(&wide, s, left, &state);
		if (size == (size_t)-2)
			return EINVAL;
		*used = size == (size_t)-1 || !size ? 1 : size;
		*c = wide;
		return size == (size_t)-1 ? EILSEQ : 0;
	}
	case UTF_16_LE:
	case UTF_16_BE:
		if (left < 2)
			return EINVAL;
		*c = load(s, 2, big);
		if (*c >= 0xd800 && *c <= 0xdfff) {
			if (*c >= 0xdc00)
				return EILSEQ;
			if (left < 4)
				return EINVAL;
			uint32_t low = load(s + 2, 2, big);
			if (low < 0xdc00 || low > 0xdfff)
				return EILSEQ;
			*c = 0x10000 + ((*c - 0xd800) << 10) + (low - 0xdc00);
			*used = 4;
			return 0;
		}
		*used = 2;
		return 0;
	default:
		if (left < 4)
			return EINVAL;
		*c = load(s, 4, big);
		*used = 4;
		return 0;
	}
}

// Returns the size, or 0 if the encoding does not have the character.
static size_t encode(enum encoding to, uint32_t c, char out[4])
{
	bool big = to == UTF_16_BE || to == UTF_32_BE;
	switch (to) {
	case US_ASCII:
		*out = c;
		return c <= 0x7f;
	case UTF_8: {
		bionic_mbstate_t state = { 0 };
		size_t size = bionic_c32rtomb(out, c, &state);
		return size == (size_t)-1 ? 0 : size;
	}
	case UTF_16_LE:
	case UTF_16_BE:
		if (c < 0x10000) {
			store(out, c, 2, big);
			return 2;
		}
		c -= 0x10000;
		store(out, 0xd800 | c >> 10, 2, big);
		store(out + 2, 0xdc00 | (c & 0x3ff), 2, big);
		return 4;
	default:
		store(out, c, 4, big);
		return 4;
	}
}

size_t bionic_iconv(iconv_t handle, char **from, size_t *from_left, char **to, size_t *to_left)
{
	if (handle == INVALID_ICONV) {
		errno = EBADF;
		return -1;
	}
	if (!from || !*from)
		return 0;

	const struct converter *converter = handle;
	size_t replaced = 0;
	bool ignored = false;
	while (*from_left) {
		uint32_t c;
		size_t used, size = 0;
		char out[4];
		int error = decode(converter->from, *from, *from_left, &c, &used);
		if (!error && !(size = encode(converter->to, c, out)))
			error = EILSEQ;
		if (error == EILSEQ && used && converter->mode == TRANSLIT) {
			size = encode(converter->to, '?', out);
			replaced++;
			error = 0;
		} else if (error == EILSEQ && used && converter->mode == IGNORE) {
			ignored = true;
			error = 0;
		}
		if (!error && size > *to_left)
			error = E2BIG;
		if (error) {
			errno = error;
			return -1;
		}
		memcpy(*to, out, size);
		*to += size;
		*to_left -= size;
		*from += used;
		*from_left -= used;
	}
	if (ignored) {
		errno = EILSEQ;
		return -1;
	}
	return replaced;
}

int bionic_iconv_close(iconv_t handle)
{
	if (handle == INVALID_ICONV) {
		errno = EBADF;
		return -1;
	}
	free(handle);
	return 0;
}
