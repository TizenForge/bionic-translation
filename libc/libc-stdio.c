#include <fcntl.h>
#include <stdarg.h>
#include <errno.h>
#include <limits.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdio_ext.h>
#include <string.h>
#include <wchar.h>
#include <pthread.h>
#include <spawn.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libc-locale.h"
#include "libc-chk.h"
#include "libc-fdsan.h"
#include "libc-stdio.h"

// Bionic standard stream support pre-M Android
// Post-M it's saner and they point to stdin/stdout/stderr symbols instead
const struct bionic___sFILE bionic___sF[3] = {
    {{'s', 't', 'd', 'i', 'n'}},
    {{'s', 't', 'd', 'o', 'u', 't'}},
    {{'s', 't', 'd', 'e', 'r', 'r'}}};

#ifdef __GLIBC__
#ifndef _IO_EOF_SEEN
#define _IO_EOF_SEEN 0x10
#endif

// glibc 2.28 and later return EOF again for a file that has grown, bionic reads the new data
static FILE *to_read(FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	if (f->_flags & _IO_EOF_SEEN) {
		flockfile(f);
		f->_flags &= ~_IO_EOF_SEEN;
		funlockfile(f);
	}
	return f;
}
#else
#define to_read(f) bionic_file_to_glibc_file(f)
#endif

// these only exist in bionic AFAICT

int __srget(FILE *fp)
{
	return fgetc(to_read(fp));
}

int __swbuf(int c, FILE *fp)
{
	return fputc(c, bionic_file_to_glibc_file(fp));
}

// libstdc++ uses these directly for standard streams, thus we need to wrap em
// and IO_file wraps aren't enough.

int bionic_fflush(FILE *f)
{
	return fflush(bionic_file_to_glibc_file(f));
}

size_t
bionic_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
	return fwrite(ptr, size, nmemb, bionic_file_to_glibc_file(stream));
}

int bionic_putc(int ch, FILE *f)
{
	return putc(ch, bionic_file_to_glibc_file(f));
}

#ifdef __GLIBC__

// Wrapping internal glibc VTABLE functions to handle bionic's pre-M crap
// We define __real_IO_file_xsputn in libc.c so linker will link our library,
// it's not used however for anything.

// no such luck with bionic, we need to wrap every single function that gets passed a FILE *

extern size_t __real_IO_file_xsputn(FILE *f, const void *buf, size_t n);

size_t __wrap_IO_file_xsputn(FILE *f, const void *buf, size_t n)
{
	return __real_IO_file_xsputn(bionic_file_to_glibc_file(f), buf, n);
}

// glibc reads the lock and buffer fields of the FILE, so the pre-M bionic___sF entries must be mapped first

// Bionic returns 0 for success where glibc returns a positive number
int bionic_puts(const char *s)
{
	return puts(s) < 0 ? EOF : 0;
}

int bionic_fputs(const char *s, FILE *f)
{
	return fputs(s, bionic_file_to_glibc_file(f)) < 0 ? EOF : 0;
}

int bionic_fputs_unlocked(const char *s, FILE *f)
{
	return fputs_unlocked(s, bionic_file_to_glibc_file(f)) < 0 ? EOF : 0;
}

int bionic_fputc(int c, FILE *f)
{
	return fputc(c, bionic_file_to_glibc_file(f));
}

int bionic_fputc_unlocked(int c, FILE *f)
{
	return fputc_unlocked(c, bionic_file_to_glibc_file(f));
}

int bionic_putc_unlocked(int c, FILE *f)
{
	return putc_unlocked(c, bionic_file_to_glibc_file(f));
}

size_t bionic_fwrite_unlocked(const void *p, size_t size, size_t n, FILE *f)
{
	return fwrite_unlocked(p, size, n, bionic_file_to_glibc_file(f));
}

int bionic_fgetc(FILE *f)
{
	return fgetc(to_read(f));
}

int bionic_getc(FILE *f)
{
	return getc(to_read(f));
}

int bionic_getc_unlocked(FILE *f)
{
	return getc_unlocked(to_read(f));
}

int bionic_ungetc(int c, FILE *f)
{
	return ungetc(c, bionic_file_to_glibc_file(f));
}

char *bionic_fgets(char *s, int n, FILE *f)
{
	return fgets(s, n, to_read(f));
}

char *bionic_fgets_unlocked(char *s, int n, FILE *f)
{
	return fgets_unlocked(s, n, to_read(f));
}

ssize_t bionic_getdelim(char **line, size_t *size, int delimiter, FILE *f)
{
	if (!line || !size) {
		errno = EINVAL;
		return -1;
	}
	return getdelim(line, size, delimiter, to_read(f));
}

ssize_t bionic_getline(char **line, size_t *size, FILE *f)
{
	return bionic_getdelim(line, size, '\n', f);
}

size_t bionic_fread(void *p, size_t size, size_t n, FILE *f)
{
	return size && n ? fread(p, size, n, to_read(f)) : 0;
}

size_t bionic_fread_unlocked(void *p, size_t size, size_t n, FILE *f)
{
	return size && n ? fread_unlocked(p, size, n, to_read(f)) : 0;
}

int bionic_fileno(FILE *f)
{
	return fileno(bionic_file_to_glibc_file(f));
}

int bionic_feof(FILE *f)
{
	return feof(bionic_file_to_glibc_file(f));
}

int bionic_ferror(FILE *f)
{
	return ferror(bionic_file_to_glibc_file(f));
}

void bionic_clearerr(FILE *f)
{
	clearerr(bionic_file_to_glibc_file(f));
}

int bionic_setvbuf(FILE *f, char *buf, int mode, size_t size)
{
	return setvbuf(bionic_file_to_glibc_file(f), buf, mode, size);
}

void bionic_setbuf(FILE *f, char *buf)
{
	setbuf(bionic_file_to_glibc_file(f), buf);
}

void bionic_flockfile(FILE *f)
{
	flockfile(bionic_file_to_glibc_file(f));
}

int bionic_ftrylockfile(FILE *f)
{
	return ftrylockfile(bionic_file_to_glibc_file(f));
}

void bionic_funlockfile(FILE *f)
{
	funlockfile(bionic_file_to_glibc_file(f));
}

int bionic_fclose(FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	fdsan_release_file(f);
	return fclose(f);
}

#define STREAM(type, name) \
	type bionic_##name(FILE *f) { return name(bionic_file_to_glibc_file(f)); }
STREAM(int, fflush_unlocked)
STREAM(int, feof_unlocked)
STREAM(int, ferror_unlocked)
STREAM(int, fileno_unlocked)
STREAM(void, clearerr_unlocked)
STREAM(long, ftell)
STREAM(off_t, ftello)
STREAM(off64_t, ftello64)
STREAM(void, rewind)
STREAM(void, setlinebuf)
STREAM(size_t, __fbufsize)
STREAM(int, __flbf)
STREAM(size_t, __fpending)
STREAM(void, __fpurge)
STREAM(int, __freadable)
STREAM(int, __freading)
STREAM(int, __fwritable)
STREAM(int, __fwriting)

int bionic___fsetlocking(FILE *f, int type)
{
	return __fsetlocking(bionic_file_to_glibc_file(f), type);
}

void bionic_fpurge(FILE *f)
{
	__fpurge(bionic_file_to_glibc_file(f));
}

int bionic_fgetc_unlocked(FILE *f)
{
	return fgetc_unlocked(to_read(f));
}

int bionic_getw(FILE *f)
{
	return getw(to_read(f));
}

int bionic_putw(int w, FILE *f)
{
	return putw(w, bionic_file_to_glibc_file(f));
}

void bionic_setbuffer(FILE *f, char *buf, size_t size)
{
	setbuffer(bionic_file_to_glibc_file(f), buf, size);
}

// glibc 2.24 keeps the close-on-exec flag of the old descriptor
static FILE *clear_old_cloexec(FILE *f, const char *mode)
{
	if (f && !strchr(mode, 'e') && fileno(f) >= 0)
		fcntl(fileno(f), F_SETFD, 0);
	return f;
}

FILE *bionic_freopen(const char *path, const char *mode, FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	fdsan_release_file(f);
	return fdsan_own_new_file(clear_old_cloexec(freopen(path, mode, f), mode));
}

FILE *bionic_freopen64(const char *path, const char *mode, FILE *f)
{
	f = bionic_file_to_glibc_file(f);
	fdsan_release_file(f);
	return fdsan_own_new_file(clear_old_cloexec(freopen64(path, mode, f), mode));
}

// The GNU variants read "%as" as an allocation request, and the C23 variants read "0b" with "%i".
int __isoc99_vfscanf(FILE *, const char *, va_list);
int __isoc99_vfwscanf(FILE *, const wchar_t *, va_list);
int __isoc99_vsscanf(const char *, const char *, va_list);
int __isoc99_vswscanf(const wchar_t *, const wchar_t *, va_list);
#define vfscanf __isoc99_vfscanf
#define vfwscanf __isoc99_vfwscanf
#define vsscanf __isoc99_vsscanf
#define vswscanf __isoc99_vswscanf

enum { NO_VALUE = -1, FROM_ARGUMENT = -2 };
enum { HAS_POINTER = 1, HAS_LIMITED_STRING = 2, HAS_LONG_DOUBLE = 4, HAS_POSITION = 8, HAS_LOCALE = 16 };

static bool is_one_of(wint_t c, const char *set)
{
	return c > 0 && c < 128 && strchr(set, c);
}

#define CHAR char
#define NAME(name) name
#define TEXT(text) text
#define OPEN open_memstream
#define PRINT fprintf
#define VPRINT vfprintf
#include "libc-format.h"

#define CHAR wchar_t
#define NAME(name) wide_##name
#define TEXT(text) L##text
#define OPEN open_wmemstream
#define PRINT fwprintf
#define VPRINT vfwprintf
#include "libc-format.h"

#ifdef QUAD_LONG_DOUBLE
#define HAS_SPECIAL_ARGUMENT (HAS_LIMITED_STRING | HAS_LONG_DOUBLE)
#else
#define HAS_SPECIAL_ARGUMENT HAS_LIMITED_STRING
#endif

// The expanded format has no conversions, so the call ignores the arguments.
#define PRINTF(character, prefix, call) ({ \
	character local[128], *replaced = NULL, *expanded = NULL; \
	bool overflow = false; \
	int error = errno, count = -1; \
	unsigned found = prefix##examine(format); \
	if (found & HAS_POINTER && (replaced = prefix##replace_pointers(format, local, sizeof(local) / sizeof(local[0])))) \
		format = replaced; \
	if (found & HAS_SPECIAL_ARGUMENT && !(found & HAS_POSITION) \
			&& (expanded = IN_BIONIC_LOCALE(character *, prefix##expand(format, ap, &overflow)))) \
		format = expanded; \
	if (overflow) { \
		errno = ENOMEM; \
	} else { \
		errno = error; \
		count = found & HAS_LOCALE ? IN_BIONIC_LOCALE(int, call) : (call); \
	} \
	if (replaced != local) \
		free(replaced); \
	free(expanded); \
	count; \
})
#define FORMATTED(call) PRINTF(char, , call)
#define WIDE_FORMATTED(call) PRINTF(wchar_t, wide_, call)
// The wide functions of glibc do not set errno for a stream that is not writable
#define WIDE_WRITTEN(call) ({ \
	int written = WIDE_FORMATTED(call); \
	if (written < 0 && !__fwritable(bionic_file_to_glibc_file(f))) \
		errno = EBADF; \
	written; \
})
#define WIDE_SCANNED(call) IN_BIONIC_LOCALE(int, call)

// "%[+--/]" is "+" to "-" and "/" for Android. glibc adds "-" to "/", but not for wide characters. "%[+-,/-]" is equal for both.
static char *split_ranges(const char *format)
{
	if (!strstr(format, "--"))
		return NULL;
	char *copy = malloc(strlen(format) * 2 + 1), *d = copy;
	if (!copy)
		return NULL;
	for (const char *s = format; *s; s++) {
		*d++ = *s;
		if (*s != '%')
			continue;
		for (s++; is_one_of(*s, "*0123456789mhlLjztq"); s++)
			*d++ = *s;
		if (!(*d++ = *s))
			return copy;
		if (*s != '[')
			continue;
		s++;
		if (*s == '^')
			*d++ = *s++;
		if (*s == ']' || *s == '-')
			*d++ = *s++;
		bool split = false;
		for (; *s && *s != ']'; s++) {
			*d++ = *s;
			if (*s < '-' && s[1] == '-' && s[2] == '-' && s[3] && s[3] != ']') {
				*d++ = '-';
				*d++ = ',';
				s += 2;
				split = true;
			}
		}
		if (split)
			*d++ = '-';
		if (!(*d++ = *s))
			return copy;
	}
	*d = 0;
	return copy;
}

// glibc 2.41 and later drop the characters of "%30mc" at the end of a string. A set that contains all characters is equal,
// because a string has no zero in it.
static char *replace_allocated_characters(const char *format)
{
	const char *m = strchr(format, 'm');
	if (!m)
		return NULL;
	size_t count = 0;
	for (; m; m = strchr(m + 1, 'm'))
		count++;
	char *copy = malloc(strlen(format) + count * sizeof("1l[\001-\377]") + 1), *d = copy;
	if (!copy)
		return NULL;
	for (const char *s = format; *s;) {
		const char *start = s;
		if (*s++ != '%') {
			*d++ = *start;
			continue;
		}
		const char *width = s += *s == '*';
		s += strspn(s, "0123456789");
		const bool has_width = s != width, is_allocated = *s == 'm';
		s += is_allocated;
		const bool is_wide = *s == 'l';
		s += strspn(s, "hlLjztq");
		const char type = *s;
		if (type)
			s++;
		if (is_allocated && (type == 'c' || type == 'C')) {
			d += sprintf(d, "%%%.*s%sm%s[\001-\377]", has_width ? (int)strspn(width, "0123456789") : 0, width, has_width ? "" : "1",
				     is_wide || type == 'C' ? "l" : "");
			continue;
		}
		// The characters of a set are not conversions.
		if (type == '[') {
			s += *s == '^';
			s += *s == ']';
			s += strcspn(s, "]");
			s += *s == ']';
		}
		memcpy(d, start, s - start);
		d += s - start;
	}
	*d = 0;
	return copy;
}

#define SCANNED(call) ({ \
	char *changed = split_ranges(format); \
	if (changed) \
		format = changed; \
	int count = IN_BIONIC_LOCALE(int, call); \
	free(changed); \
	count; \
})

// The host formats follow its LC_NUMERIC for the decimal point and its LC_CTYPE for wide characters.

#define VARIADIC(name, parameters, ...) VARIADIC_AS(bionic_##name, bionic_v##name, parameters, __VA_ARGS__)
#define VARIADIC_AS(name, target, parameters, ...) \
	int name parameters \
	{ \
		va_list ap; \
		va_start(ap, format); \
		int ret = target(__VA_ARGS__, format, ap); \
		va_end(ap); \
		return ret; \
	}

#define STREAM_FORMATS(name, plain, stream, character, RUN) \
	int bionic_v##name(FILE *f, const character *format, va_list ap) \
	{ \
		return RUN(v##name(bionic_file_to_glibc_file(f), format, ap)); \
	} \
	VARIADIC(name, (FILE *f, const character *format, ...), f) \
	int bionic_v##plain(const character *format, va_list ap) \
	{ \
		return bionic_v##name(stream, format, ap); \
	} \
	int bionic_##plain(const character *format, ...) \
	{ \
		va_list ap; \
		va_start(ap, format); \
		int ret = bionic_v##name(stream, format, ap); \
		va_end(ap); \
		return ret; \
	}
STREAM_FORMATS(fprintf, printf, stdout, char, FORMATTED)
STREAM_FORMATS(fwprintf, wprintf, stdout, wchar_t, WIDE_WRITTEN)
STREAM_FORMATS(fscanf, scanf, stdin, char, SCANNED)
STREAM_FORMATS(fwscanf, wscanf, stdin, wchar_t, WIDE_SCANNED)

int bionic_vsnprintf(char *s, size_t n, const char *format, va_list ap)
{
	CHECK_COUNT("vsnprintf", "size", n);
	return FORMATTED(vsnprintf(s, n, format, ap));
}
VARIADIC(snprintf, (char *s, size_t n, const char *format, ...), s, n)

int bionic_vsprintf(char *s, const char *format, va_list ap)
{
	return FORMATTED(vsprintf(s, format, ap));
}
VARIADIC(sprintf, (char *s, const char *format, ...), s)

int bionic_vasprintf(char **s, const char *format, va_list ap)
{
	return FORMATTED(vasprintf(s, format, ap));
}
VARIADIC(asprintf, (char **s, const char *format, ...), s)

int bionic_vdprintf(int fd, const char *format, va_list ap)
{
	return FORMATTED(vdprintf(fd, format, ap));
}
VARIADIC(dprintf, (int fd, const char *format, ...), fd)

// Libraries for old API levels use these names.
int bionic_vfdprintf(int fd, const char *format, va_list ap) __attribute__((alias("bionic_vdprintf")));
int bionic_fdprintf(int fd, const char *format, ...) __attribute__((alias("bionic_dprintf")));

int bionic_vswprintf(wchar_t *s, size_t n, const wchar_t *format, va_list ap)
{
	return WIDE_FORMATTED(vswprintf(s, n, format, ap));
}
VARIADIC(swprintf, (wchar_t *s, size_t n, const wchar_t *format, ...), s, n)

int bionic_vsscanf(const char *s, const char *format, va_list ap)
{
	char *changed = replace_allocated_characters(format);
	if (changed)
		format = changed;
	int count = SCANNED(vsscanf(s, format, ap));
	free(changed);
	return count;
}
VARIADIC(sscanf, (const char *s, const char *format, ...), s)

int bionic_vswscanf(const wchar_t *s, const wchar_t *format, va_list ap)
{
	return IN_BIONIC_LOCALE(int, vswscanf(s, format, ap));
}
VARIADIC(swscanf, (const wchar_t *s, const wchar_t *format, ...), s)

// A stream keeps the character set of its first wide operation.

#define WIDE_STREAM(type, name, parameters, ...) \
	type bionic_##name parameters { return IN_BIONIC_LOCALE(type, name(__VA_ARGS__)); }
WIDE_STREAM(wint_t, fgetwc, (FILE *f), to_read(f))
WIDE_STREAM(wint_t, getwc, (FILE *f), to_read(f))
WIDE_STREAM(wint_t, getwchar, (void), )
WIDE_STREAM(wint_t, ungetwc, (wint_t c, FILE *f), c, bionic_file_to_glibc_file(f))
WIDE_STREAM(wchar_t *, fgetws, (wchar_t *s, int n, FILE *f), s, n, to_read(f))
WIDE_STREAM(wint_t, putwchar, (wchar_t c), c)
WIDE_STREAM(int, fwide, (FILE *f, int mode), bionic_file_to_glibc_file(f), mode)

#define WIDE_WRITE(type, name, character) \
	type bionic_##name(character c, FILE *f) \
	{ \
		f = bionic_file_to_glibc_file(f); \
		type ret = IN_BIONIC_LOCALE(type, name(c, f)); \
		if (ret == (type)-1 && !__fwritable(f)) \
			errno = EBADF; \
		return ret; \
	}
WIDE_WRITE(wint_t, fputwc, wchar_t)
WIDE_WRITE(wint_t, putwc, wchar_t)
WIDE_WRITE(int, fputws, const wchar_t *)

// glibc never returns from a seek to a position inside a character of a wide stream.
static bool seek_bytes(FILE *f, off64_t offset, int whence, int *result)
{
#ifdef __GLIBC__
	int error = errno, fd = fwide(f, 0) > 0 && !__fwriting(f) ? fileno(f) : -1;
	errno = error;
	if (fd < 0)
		return false;
	flockfile(f);
	if (whence == SEEK_CUR) {
		offset += ftello64(f);
		whence = SEEK_SET;
	}
	off64_t position = lseek64(fd, offset, whence);
	if (position >= 0) {
		__fpurge(f); // the wide characters
		f->_IO_read_ptr = f->_IO_read_end = f->_IO_read_base;
		f->_offset = position;
		f->_flags &= ~_IO_EOF_SEEN;
	}
	funlockfile(f);
	*result = position < 0 ? -1 : 0;
	return true;
#else
	return false;
#endif
}

int bionic_fseeko64(FILE *f, off64_t offset, int whence)
{
	int result;
	f = bionic_file_to_glibc_file(f);
	return seek_bytes(f, offset, whence, &result) ? result : fseeko64(f, offset, whence);
}

int bionic_fseek(FILE *f, long offset, int whence)
{
	f = bionic_file_to_glibc_file(f);
#ifndef __LP64__
	// The host does not report a new position that does not fit in a long.
	if (whence == SEEK_CUR && offset > 0) {
		off64_t position = ftello64(f);
		if (position > LONG_MAX - offset) {
			errno = EOVERFLOW;
			return -1;
		}
	}
#endif
	int result;
	return seek_bytes(f, offset, whence, &result) ? result : fseek(f, offset, whence);
}

int bionic_fseeko(FILE *f, long offset, int whence)
{
	return bionic_fseek(f, offset, whence);
}

// The host ignores "e" here, and it moves the offset to the end for "a".
FILE *bionic_fdopen(int fd, const char *mode)
{
	off64_t offset = *mode == 'a' ? lseek64(fd, 0, SEEK_CUR) : -1;
	FILE *f = fdopen(fd, mode);
	if (f && strchr(mode, 'e'))
		fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (f && offset >= 0)
		fseeko64(f, offset, SEEK_SET);
	return fdsan_own_file(f);
}

// The stream of glibc has other rules for the final null byte, the size and a full buffer.
struct memory_file {
	char *data, *allocation;
	size_t capacity, size, offset;
	bool append;
};

static ssize_t memory_read(void *cookie, char *buf, size_t n)
{
	struct memory_file *m = cookie;
	size_t left = m->size > m->offset ? m->size - m->offset : 0;
	if (n > left)
		n = left;
	memcpy(buf, m->data + m->offset, n);
	m->offset += n;
	return n;
}

static ssize_t memory_write(void *cookie, const char *buf, size_t n)
{
	struct memory_file *m = cookie;
	size_t null = n && buf[n - 1] ? 1 : 0;
	if (m->append)
		m->offset = m->size;
	size_t left = m->capacity - m->offset;
	if (n + null > left) {
		if (left <= null) {
			errno = ENOSPC;
			return 0;
		}
		n = left - null;
	}
	memcpy(m->data + m->offset, buf, n);
	m->offset += n;
	if (n && m->offset >= m->size) {
		if (buf[n - 1])
			m->data[m->offset] = 0;
		m->size = m->offset;
	}
	return n;
}

static int memory_seek(void *cookie, off64_t *offset, int whence)
{
	struct memory_file *m = cookie;
	off64_t target = *offset + (off64_t)(whence == SEEK_CUR ? m->offset : whence == SEEK_END ? m->size : 0);
	if (target < 0 || target > (off64_t)m->capacity || (whence == SEEK_END && *offset > 0)) {
		errno = EINVAL;
		return -1;
	}
	*offset = m->offset = target;
	return 0;
}

static int memory_close(void *cookie)
{
	struct memory_file *m = cookie;
	free(m->allocation);
	free(m);
	return 0;
}

FILE *bionic_fmemopen(void *buf, size_t capacity, const char *mode)
{
	if (!strchr("rwa", *mode) || !*mode) {
		errno = EINVAL;
		return NULL;
	}
	struct memory_file *m = calloc(1, sizeof(*m));
	if (!m)
		return NULL;
	m->data = buf ? buf : (m->allocation = calloc(capacity ? capacity : 1, 1));
	m->capacity = capacity;
	FILE *f = m->data ? fopencookie(m, mode, (cookie_io_functions_t){ memory_read, memory_write, memory_seek, memory_close }) : NULL;
	if (!f) {
		memory_close(m);
		return NULL;
	}
	if (*mode == 'a') {
		m->offset = m->size = strnlen(m->data, capacity);
		m->append = true;
	} else if (*mode == 'r') {
		m->size = capacity;
	} else if (capacity) {
		m->data[0] = 0;
	}
	return f;
}

// The host has no "r+", which connects both directions to the command.
static struct process_stream {
	struct process_stream *next;
	FILE *file;
	pid_t pid;
} *process_streams;
static pthread_mutex_t process_streams_lock = PTHREAD_MUTEX_INITIALIZER;

static struct process_stream *take_process_stream(FILE *f)
{
	pthread_mutex_lock(&process_streams_lock);
	struct process_stream **link = &process_streams, *stream;
	while ((stream = *link) && stream->file != f)
		link = &stream->next;
	if (stream)
		*link = stream->next;
	pthread_mutex_unlock(&process_streams_lock);
	return stream;
}

FILE *bionic_popen(const char *command, const char *mode)
{
	if (!strchr(mode, '+')) {
		FILE *f = popen(command, mode);
		// The address can belong to an older stream that the caller closed with fclose.
		free(take_process_stream(f));
		return fdsan_own_new_file(f);
	}

	int fds[2];
	struct process_stream *stream = malloc(sizeof(*stream));
	if (!stream)
		return NULL;
	if (socketpair(AF_LOCAL, SOCK_CLOEXEC | SOCK_STREAM, 0, fds)) {
		free(stream);
		return NULL;
	}
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
	posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDIN_FILENO);
	int error = posix_spawn(&stream->pid, "/bin/sh", &actions, NULL, (char *[]){ "sh", "-c", (char *)command, NULL }, environ);
	posix_spawn_file_actions_destroy(&actions);
	close(fds[1]);
	stream->file = error ? NULL : fdopen(fds[0], "r+");
	if (!stream->file) {
		error = error ? error : errno;
		close(fds[0]);
		free(stream);
		errno = error;
		return NULL;
	}
	free(take_process_stream(stream->file));
	pthread_mutex_lock(&process_streams_lock);
	stream->next = process_streams;
	process_streams = stream;
	pthread_mutex_unlock(&process_streams_lock);
	return fdsan_own_new_file(stream->file);
}

int bionic_pclose(FILE *f)
{
	struct process_stream *stream = take_process_stream(f);
	fdsan_release_file(f);
	if (!stream)
		return pclose(f);

	int status = -1;
	pid_t pid = stream->pid;
	free(stream);
	fclose(f);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	return status;
}

#endif

/* The host decodes the octal escapes of /proc/mounts, and bionic keeps them. */
struct mntent *bionic_getmntent_r(FILE *stream, struct mntent *result, char *buffer, int bufsize)
{
	FILE *file = bionic_file_to_glibc_file(stream);
	memset(result, 0, sizeof(*result));
	while (fgets(buffer, bufsize, file)) {
		int start[4], end[4];
		if (sscanf(buffer, " %n%*s%n %n%*s%n %n%*s%n %n%*s%n %d %d", &start[0], &end[0], &start[1], &end[1], &start[2], &end[2],
			   &start[3], &end[3], &result->mnt_freq, &result->mnt_passno) != 2)
			continue;
		for (int i = 0; i < 4; i++)
			buffer[end[i]] = '\0';
		result->mnt_fsname = buffer + start[0];
		result->mnt_dir = buffer + start[1];
		result->mnt_type = buffer + start[2];
		result->mnt_opts = buffer + start[3];
		return result;
	}
	return NULL;
}

struct mntent *bionic_getmntent(FILE *stream)
{
	static __thread struct mntent result;
	static __thread char buffer[1024];
	return bionic_getmntent_r(stream, &result, buffer, sizeof(buffer));
}
