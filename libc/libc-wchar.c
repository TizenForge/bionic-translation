// The bionic mbstate_t has 4 bytes on 32-bit and the host one has 8. bionic also converts UTF-8 in every locale.
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <uchar.h>
#include <wchar.h>

#include "libc-wchar.h"

#define ILLEGAL ((size_t)-1)
#define INCOMPLETE ((size_t)-2)

static size_t finish(bionic_mbstate_t *state, size_t result)
{
	memset(state->seq, 0, 4);
	return result;
}

static size_t illegal(bionic_mbstate_t *state)
{
	errno = EILSEQ;
	return finish(state, ILLEGAL);
}

static size_t stored(const bionic_mbstate_t *state)
{
	return state->seq[2] ? 3 : state->seq[1] ? 2 : state->seq[0] ? 1 : 0;
}

static size_t decode(uint32_t *result, const char *s, size_t n, bionic_mbstate_t *state)
{
	if (!s) {
		s = "";
		n = 1;
		result = NULL;
	}
	if (!n)
		return INCOMPLETE;
	size_t have = stored(state);
	unsigned char first = have ? state->seq[0] : *s;
	if (first < 0x80) {
		if (result)
			*result = first;
		return first != 0;
	}

	size_t length = first >> 5 == 6 ? 2 : first >> 4 == 14 ? 3 : first >> 3 == 30 ? 4 : 0;
	if (!length)
		return illegal(state);
	size_t wanted = length - have;
	for (size_t i = 0; i < wanted; i++) {
		if (i == n)
			return INCOMPLETE;
		if (have + i && (s[i] & 0xc0) != 0x80)
			return illegal(state);
		state->seq[have + i] = s[i];
	}

	uint32_t c = first & 0x7f >> length;
	for (size_t i = 1; i < length; i++)
		c = c << 6 | (state->seq[i] & 0x3f);
	static const uint32_t lowest[] = { [2] = 0x80, [3] = 0x800, [4] = 0x10000 };
	if (c < lowest[length] || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)
		return illegal(state);
	if (result)
		*result = c;
	return finish(state, wanted);
}

static size_t encode(char *s, uint32_t c, bionic_mbstate_t *state)
{
	if (!s || !c) {
		if (s)
			*s = 0;
		return finish(state, 1);
	}
	if (stored(state))
		return illegal(state);
	if (c < 0x80) {
		*s = c;
		return 1;
	}
	if (c > 0x1fffff)
		return illegal(state);
	size_t length = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
	for (size_t i = length - 1; i; i--) {
		s[i] = 0x80 | (c & 0x3f);
		c >>= 6;
	}
	*s = 0xf00 >> length | c;
	return length;
}

int bionic_mbsinit(const bionic_mbstate_t *state)
{
	return !state || (!stored(state) && !state->seq[3]);
}

size_t bionic_mbrtowc(wchar_t *result, const char *s, size_t n, bionic_mbstate_t *state)
{
	static bionic_mbstate_t private;
	return decode((uint32_t *)result, s, n, state ? state : &private);
}

size_t bionic_mbrtoc32(char32_t *result, const char *s, size_t n, bionic_mbstate_t *state)
{
	static bionic_mbstate_t private;
	return decode((uint32_t *)result, s, n, state ? state : &private);
}

size_t bionic_mbrlen(const char *s, size_t n, bionic_mbstate_t *state)
{
	static bionic_mbstate_t private;
	return decode(NULL, s, n, state ? state : &private);
}

size_t bionic_wcrtomb(char *s, wchar_t c, bionic_mbstate_t *state)
{
	static bionic_mbstate_t private;
	return encode(s, c, state ? state : &private);
}

size_t bionic_c32rtomb(char *s, char32_t c, bionic_mbstate_t *state)
{
	static bionic_mbstate_t private;
	return encode(s, c, state ? state : &private);
}

// A state with byte 3 set keeps one half of a surrogate pair in bytes 0 and 1.
static void keep_surrogate(bionic_mbstate_t *state, char16_t half)
{
	state->seq[0] = half;
	state->seq[1] = half >> 8;
	state->seq[3] = 1;
}

static char16_t kept_surrogate(const bionic_mbstate_t *state)
{
	return state->seq[1] << 8 | state->seq[0];
}

size_t bionic_mbrtoc16(char16_t *result, const char *s, size_t n, bionic_mbstate_t *ps)
{
	static bionic_mbstate_t private;
	bionic_mbstate_t *state = ps ? ps : &private;
	if (state->seq[3]) {
		if (result)
			*result = kept_surrogate(state);
		return finish(state, (size_t)-3);
	}
	uint32_t c = 0;
	size_t r = decode(&c, s, n, state);
	if (r == ILLEGAL || r == INCOMPLETE || !s)
		return r;
	if (c >= 0x10000) {
		c -= 0x10000;
		keep_surrogate(state, 0xdc00 | (c & 0x3ff));
		c = 0xd800 | c >> 10;
	}
	if (result)
		*result = c;
	return r;
}

size_t bionic_c16rtomb(char *s, char16_t c, bionic_mbstate_t *ps)
{
	static bionic_mbstate_t private;
	bionic_mbstate_t *state = ps ? ps : &private;
	if (!s)
		return finish(state, 1);
	int low = c >= 0xdc00 && c < 0xe000;
	if (state->seq[3]) {
		uint32_t high = kept_surrogate(state);
		finish(state, 0);
		return low ? encode(s, 0x10000 + ((high & 0x3ff) << 10 | (c & 0x3ff)), state) : illegal(state);
	}
	if (low)
		return illegal(state);
	if (c >= 0xd800 && c < 0xdc00) {
		keep_surrogate(state, c);
		return 0;
	}
	return encode(s, c, state);
}

size_t bionic_mbsnrtowcs(wchar_t *dst, const char **src, size_t bytes, size_t len, bionic_mbstate_t *ps)
{
	static bionic_mbstate_t private;
	bionic_mbstate_t *state = ps ? ps : &private;
	const char *s = *src;
	size_t i = 0, o = 0;
	while (i < bytes && (!dst || o < len)) {
		uint32_t c;
		size_t r = decode(&c, s + i, bytes - i, state);
		if (r == ILLEGAL || r == INCOMPLETE) {
			if (dst)
				*src = s + (r == INCOMPLETE ? bytes : i);
			return illegal(state);
		}
		if (dst)
			dst[o] = c;
		if (!c) {
			if (dst)
				*src = NULL;
			return finish(state, o);
		}
		i += r;
		o++;
	}
	if (dst)
		*src = s + i;
	return finish(state, o);
}

size_t bionic_mbsrtowcs(wchar_t *dst, const char **src, size_t len, bionic_mbstate_t *state)
{
	return bionic_mbsnrtowcs(dst, src, SIZE_MAX, len, state);
}

size_t bionic_wcsnrtombs(char *dst, const wchar_t **src, size_t chars, size_t len, bionic_mbstate_t *ps)
{
	static bionic_mbstate_t private;
	bionic_mbstate_t *state = ps ? ps : &private;
	if (stored(state))
		return illegal(state);
	const wchar_t *s = *src;
	size_t i, o = 0;
	for (i = 0; i < chars && (!dst || o < len); i++) {
		char buffer[MB_LEN_MAX];
		size_t r = encode(buffer, s[i], state);
		if (r == ILLEGAL) {
			if (dst)
				*src = s + i;
			return r;
		}
		if (dst && r > len - o)
			break;
		if (dst)
			memcpy(dst + o, buffer, r);
		if (!s[i]) {
			if (dst)
				*src = NULL;
			return o;
		}
		o += r;
	}
	if (dst)
		*src = s + i;
	return o;
}

size_t bionic_wcsrtombs(char *dst, const wchar_t **src, size_t len, bionic_mbstate_t *state)
{
	return bionic_wcsnrtombs(dst, src, SIZE_MAX, len, state);
}

int bionic_mbtowc(wchar_t *result, const char *s, size_t n)
{
	bionic_mbstate_t state = {0};
	if (!s)
		return 0;
	size_t r = decode((uint32_t *)result, s, n, &state);
	return r == INCOMPLETE ? -1 : (int)r;
}

int bionic_mblen(const char *s, size_t n)
{
	return bionic_mbtowc(NULL, s, n);
}

int bionic_wctomb(char *s, wchar_t c)
{
	bionic_mbstate_t state = {0};
	return s ? (int)encode(s, c, &state) : 0;
}

size_t bionic_mbstowcs(wchar_t *dst, const char *src, size_t len)
{
	bionic_mbstate_t state = {0};
	return bionic_mbsnrtowcs(dst, &src, SIZE_MAX, len, &state);
}

size_t bionic_wcstombs(char *dst, const wchar_t *src, size_t len)
{
	bionic_mbstate_t state = {0};
	return bionic_wcsnrtombs(dst, &src, SIZE_MAX, len, &state);
}
