// Functions that fill a type with another size or layout in bionic, or that have another contract there.
#include <asm/termbits.h>
#include <dirent.h>
#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <linux/magic.h>
#include <locale.h>
#include <pthread.h>
#include <pwd.h>
#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "libc-locale.h"

// termios.h of the host conflicts with the kernel type that bionic uses
int ioctl(int fd, unsigned long request, ...);
#define TCGETS 0x5401
#define TCSETS 0x5402

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

/* file systems */

struct bionic_statfs {
#ifdef __LP64__
	uint64_t f_type, f_bsize;
#else
	uint32_t f_type, f_bsize;
#endif
	uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
	int f_fsid[2];
#ifdef __LP64__
	uint64_t f_namelen, f_frsize, f_flags, f_spare[4];
#else
	uint32_t f_namelen, f_frsize, f_flags, f_spare[4];
#endif
};
// With _FILE_OFFSET_BITS=64 the host type is the same, but the plain host symbol fills a smaller one.
_Static_assert(sizeof(struct bionic_statfs) == sizeof(struct statfs), "incompatible statfs size");
_Static_assert(offsetof(struct bionic_statfs, f_blocks) == offsetof(struct statfs, f_blocks), "incompatible f_blocks");
_Static_assert(offsetof(struct bionic_statfs, f_flags) == offsetof(struct statfs, f_flags), "incompatible f_flags");

static int statfs_to_guest(int ret, struct bionic_statfs *buf)
{
	if (ret)
		return ret;
	// The kernel sets ST_VALID for the C library, and bionic clears it.
	buf->f_flags &= ~0x20;
	// Linux 6.7 and later give /proc an identifier. The kernels of Android 12 give zero.
	if (buf->f_type == PROC_SUPER_MAGIC)
		memset(buf->f_fsid, 0, sizeof(buf->f_fsid));
	return 0;
}

int bionic_statfs(const char *path, struct bionic_statfs *buf)
{
	return statfs_to_guest(statfs(path, (struct statfs *)buf), buf);
}

int bionic_fstatfs(int fd, struct bionic_statfs *buf)
{
	return statfs_to_guest(fstatfs(fd, (struct statfs *)buf), buf);
}

int bionic_statfs64(const char *path, struct bionic_statfs *buf)
{
	return bionic_statfs(path, buf);
}

int bionic_fstatfs64(int fd, struct bionic_statfs *buf)
{
	return bionic_fstatfs(fd, buf);
}

struct bionic_statvfs {
	unsigned long f_bsize, f_frsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree, f_favail, f_fsid, f_flag, f_namemax;
#ifdef __LP64__
	uint32_t reserved[6];
#endif
};

static unsigned long saturate(uint64_t value)
{
	return value > ULONG_MAX ? ULONG_MAX : value;
}

static int statvfs_to_guest(int ret, const struct bionic_statfs *info, struct bionic_statvfs *buf)
{
	if (!ret)
		*buf = (struct bionic_statvfs){
			.f_bsize = info->f_bsize,
			.f_frsize = info->f_frsize,
			.f_blocks = saturate(info->f_blocks),
			.f_bfree = saturate(info->f_bfree),
			.f_bavail = saturate(info->f_bavail),
			.f_files = saturate(info->f_files),
			.f_ffree = saturate(info->f_ffree),
			.f_favail = saturate(info->f_ffree),
			.f_fsid = (uint32_t)info->f_fsid[0] | (uint64_t)info->f_fsid[1] << 32,
			.f_flag = info->f_flags,
			.f_namemax = info->f_namelen,
		};
	return ret;
}

int bionic_statvfs(const char *path, struct bionic_statvfs *buf)
{
	struct bionic_statfs info;
	return statvfs_to_guest(bionic_statfs(path, &info), &info, buf);
}

int bionic_fstatvfs(int fd, struct bionic_statvfs *buf)
{
	struct bionic_statfs info;
	return statvfs_to_guest(bionic_fstatfs(fd, &info), &info, buf);
}

int bionic_statvfs64(const char *path, struct bionic_statvfs *buf)
{
	return bionic_statvfs(path, buf);
}

int bionic_fstatvfs64(int fd, struct bionic_statvfs *buf)
{
	return bionic_fstatvfs(fd, buf);
}

static const int pathconf_names[] = {
	_PC_FILESIZEBITS, _PC_LINK_MAX, _PC_MAX_CANON, _PC_MAX_INPUT, _PC_NAME_MAX, _PC_PATH_MAX, _PC_PIPE_BUF,
	_PC_2_SYMLINKS, _PC_ALLOC_SIZE_MIN, _PC_REC_INCR_XFER_SIZE, _PC_REC_MAX_XFER_SIZE, _PC_REC_MIN_XFER_SIZE,
	_PC_REC_XFER_ALIGN, _PC_SYMLINK_MAX, _PC_CHOWN_RESTRICTED, _PC_NO_TRUNC, _PC_VDISABLE, _PC_ASYNC_IO,
	_PC_PRIO_IO, _PC_SYNC_IO,
};

long bionic_pathconf(const char *path, int name)
{
	return pathconf(path, name >= 0 && name < (int)ARRAY_SIZE(pathconf_names) ? pathconf_names[name] : -1);
}

long bionic_fpathconf(int fd, int name)
{
	return fpathconf(fd, name >= 0 && name < (int)ARRAY_SIZE(pathconf_names) ? pathconf_names[name] : -1);
}

/* directories: the plain 32-bit host functions use a dirent with a 32-bit inode and offset */

#ifdef __GLIBC__
typedef struct dirent64 guest_dirent;
#define HOST64(name) name##64
#else
typedef struct dirent guest_dirent;
#define HOST64(name) name
#endif

int bionic_scandir(const char *path, guest_dirent ***list, int (*filter)(const guest_dirent *), int (*compare)(const guest_dirent **, const guest_dirent **))
{
	return HOST64(scandir)(path, list, filter, compare);
}

#ifdef __GLIBC__
int bionic_scandirat(int fd, const char *path, guest_dirent ***list, int (*filter)(const guest_dirent *), int (*compare)(const guest_dirent **, const guest_dirent **))
{
	return scandirat64(fd, path, list, filter, compare);
}
#endif

int bionic_alphasort(const guest_dirent **a, const guest_dirent **b)
{
	return HOST64(alphasort)(a, b);
}

/* files: the bionic fpos_t is an off_t */

int bionic_fseek(FILE *f, long offset, int whence);
int bionic_fseeko64(FILE *f, off64_t offset, int whence);

int bionic_fgetpos(FILE *f, long *position)
{
	long offset = ftell(f);
	if (offset < 0)
		return -1;
	*position = offset;
	return 0;
}

int bionic_fsetpos(FILE *f, const long *position)
{
	return bionic_fseek(f, *position, SEEK_SET);
}

int bionic_fgetpos64(FILE *f, int64_t *position)
{
	int64_t offset = ftello(f);
	if (offset < 0)
		return -1;
	*position = offset;
	return 0;
}

int bionic_fsetpos64(FILE *f, const int64_t *position)
{
	return bionic_fseeko64(f, *position, SEEK_SET);
}

/* terminals: bionic uses the kernel type, which has no separate speeds */

int bionic_tcgetattr(int fd, struct termios *t)
{
	return ioctl(fd, TCGETS, t);
}

int bionic_tcsetattr(int fd, int action, const struct termios *t)
{
	if (action < 0 || action > 2) {
		errno = EINVAL;
		return -1;
	}
	return ioctl(fd, TCSETS + action, t);
}

speed_t bionic_cfgetispeed(const struct termios *t)
{
	return t->c_cflag & CBAUD;
}

speed_t bionic_cfgetospeed(const struct termios *t)
{
	return t->c_cflag & CBAUD;
}

int bionic_cfsetspeed(struct termios *t, speed_t speed)
{
	if (speed & ~CBAUD) {
		errno = EINVAL;
		return -1;
	}
	t->c_cflag = (t->c_cflag & ~CBAUD) | speed;
	return 0;
}

int bionic_cfsetispeed(struct termios *t, speed_t speed)
{
	return bionic_cfsetspeed(t, speed);
}

int bionic_cfsetospeed(struct termios *t, speed_t speed)
{
	return bionic_cfsetspeed(t, speed);
}

struct winsize;
int openpty(int *, int *, char *, const void *, const struct winsize *);
int login_tty(int);
pid_t bionic_fork(void);

// The host would read its own larger type, so it gets no attributes here.
int bionic_openpty(int *controller, int *terminal, char *name, const struct termios *t, const struct winsize *size)
{
	int ret = openpty(controller, terminal, name, NULL, size);
	if (!ret && t)
		bionic_tcsetattr(*terminal, 0, t);
	return ret;
}

pid_t bionic_forkpty(int *controller, char *name, const struct termios *t, const struct winsize *size)
{
	int terminal;
	if (bionic_openpty(controller, &terminal, name, t, size))
		return -1;
	pid_t pid = bionic_fork();
	if (!pid) {
		close(*controller);
		if (login_tty(terminal))
			_exit(1);
		return 0;
	}
	int saved = errno;
	close(terminal);
	if (pid < 0)
		close(*controller);
	errno = saved;
	return pid;
}

/* regular expressions: the 32-bit bionic regex_t has 16 bytes and the host one has 32 */

typedef struct {
	int re_magic;
	size_t re_nsub;
	const char *re_endp;
	regex_t *host;
} bionic_regex_t;

typedef struct {
	ssize_t rm_so, rm_eo;
} bionic_regmatch_t;

#define BIONIC_REG_NOSUB 4
#define BIONIC_REG_NEWLINE 8

int bionic_regcomp(bionic_regex_t *re, const char *pattern, int flags)
{
	regex_t *host = malloc(sizeof(*host));
	*re = (bionic_regex_t){0};
	if (!host)
		return REG_ESPACE;
	int host_flags = flags & (REG_EXTENDED | REG_ICASE);
	if (flags & BIONIC_REG_NOSUB)
		host_flags |= REG_NOSUB;
	if (flags & BIONIC_REG_NEWLINE)
		host_flags |= REG_NEWLINE;
	int ret = regcomp(host, pattern, host_flags);
	if (ret) {
		free(host);
		return ret;
	}
	re->re_nsub = host->re_nsub;
	re->host = host;
	return 0;
}

int bionic_regexec(const bionic_regex_t *re, const char *s, size_t count, bionic_regmatch_t *matches, int flags)
{
	if (!re->host)
		return REG_BADPAT;
#ifdef __LP64__
	// the host uses int offsets and the 64-bit guest uses long offsets
	regmatch_t *host = calloc(count ? count : 1, sizeof(*host));
	if (!host)
		return REG_ESPACE;
#ifdef REG_STARTEND
	if (flags & REG_STARTEND)
		host[0] = (regmatch_t){ matches[0].rm_so, matches[0].rm_eo };
#endif
	int ret = regexec(re->host, s, count, host, flags);
	if (!ret && matches)
		for (size_t i = 0; i < count; i++)
			matches[i] = (bionic_regmatch_t){ host[i].rm_so, host[i].rm_eo };
	free(host);
	return ret;
#else
	_Static_assert(sizeof(bionic_regex_t) == 16, "incompatible regex size");
	_Static_assert(sizeof(bionic_regmatch_t) == sizeof(regmatch_t), "incompatible regmatch size");
	return regexec(re->host, s, count, (regmatch_t *)matches, flags);
#endif
}

size_t bionic_regerror(int error, const bionic_regex_t *re, char *buf, size_t size)
{
	static const char *const messages[] = {
		[REG_NOMATCH] = "regexec() failed to match",
		[REG_BADPAT] = "invalid regular expression",
		[REG_ECOLLATE] = "invalid collating element",
		[REG_ECTYPE] = "invalid character class",
		[REG_EESCAPE] = "trailing backslash (\\)",
		[REG_ESUBREG] = "invalid backreference number",
		[REG_EBRACK] = "brackets ([ ]) not balanced",
		[REG_EPAREN] = "parentheses not balanced",
		[REG_EBRACE] = "braces not balanced",
		[REG_BADBR] = "invalid repetition count(s)",
		[REG_ERANGE] = "invalid character range",
		[REG_ESPACE] = "out of memory",
		[REG_BADRPT] = "repetition-operator operand invalid",
	};
	(void)re;
	const char *message = error > 0 && error < (int)ARRAY_SIZE(messages) ? messages[error] : NULL;
	return snprintf(buf, size, "%s", message ? message : "*** unknown regexp error code ***") + 1;
}

void bionic_regfree(bionic_regex_t *re)
{
	if (!re->host)
		return;
	regfree(re->host);
	free(re->host);
	re->host = NULL;
}

/* strings */

static int copy_component(char *buf, size_t size, const char *start, int length)
{
	if (!buf)
		return length;
	if (size <= (size_t)length) {
		errno = ERANGE;
		if (size) {
			memcpy(buf, start, size - 1);
			buf[size - 1] = 0;
		}
		return -1;
	}
	memcpy(buf, start, length);
	buf[length] = 0;
	return length;
}

#ifdef __LP64__
#define LP32_EXPORT static
#else
#define LP32_EXPORT
#endif

LP32_EXPORT int bionic_basename_r(const char *path, char *buf, size_t size)
{
	if (!path || !*path)
		return copy_component(buf, size, ".", 1);
	const char *end = path + strlen(path);
	while (end > path + 1 && end[-1] == '/')
		end--;
	const char *start = end - 1;
	while (start > path && start[-1] != '/')
		start--;
	return copy_component(buf, size, start, end - start);
}

LP32_EXPORT int bionic_dirname_r(const char *path, char *buf, size_t size)
{
	if (!path || !*path)
		return copy_component(buf, size, ".", 1);
	const char *end = path + strlen(path) - 1;
	while (end > path && *end == '/')
		end--;
	while (end > path && *end != '/')
		end--;
	if (end == path)
		return copy_component(buf, size, *end == '/' ? "/" : ".", 1);
	while (end > path && *end == '/')
		end--;
	return copy_component(buf, size, path, end - path + 1);
}

static pthread_key_t path_buffers;

__attribute__((constructor)) static void create_path_buffers(void)
{
	pthread_key_create(&path_buffers, free);
}

// A thread-local array costs two pages in each thread, and few threads need it.
static char *path_buffer(size_t index)
{
	char *buffers = pthread_getspecific(path_buffers);
	if (!buffers && (buffers = malloc(2 * PATH_MAX)))
		pthread_setspecific(path_buffers, buffers);
	return buffers ? buffers + index * PATH_MAX : NULL;
}

// The host basename is the GNU variant, and the host dirname writes to its argument. bionic does neither.
char *bionic_basename(const char *path)
{
	char *buf = path_buffer(0);
	return !buf || bionic_basename_r(path, buf, PATH_MAX) < 0 ? NULL : buf;
}

char *bionic_dirname(const char *path)
{
	char *buf = path_buffer(1);
	return !buf || bionic_dirname_r(path, buf, PATH_MAX) < 0 ? NULL : buf;
}

/* locales */

#define BIONIC_CODESET 1

static const char *const langinfo_items[] = {
	"", "", "%F %T %z", "%F", "%T", "%I:%M:%S %p", "AM", "PM",
	"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
	"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat",
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December",
	"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
	"", "", "", "", "", ".", "", "^[yY]", "^[nN]", "",
};

static const char *host_locale_name(const char *name)
{
	if (!strcmp(name, "") || !strcmp(name, "C.UTF-8") || !strcmp(name, "en_US.UTF-8"))
		return "C.UTF-8";
	if (!strcmp(name, "C") || !strcmp(name, "POSIX"))
		return "C";
	errno = ENOENT;
	return NULL;
}

// bionic starts in C.UTF-8
static int ascii_locale;

#define BIONIC_LC_IDENTIFICATION 12

// No wrapper follows the locale of the host program, so the guest does not change it.
char *bionic_setlocale(int category, const char *locale)
{
	if (category < 0 || category > BIONIC_LC_IDENTIFICATION) {
		errno = EINVAL;
		return NULL;
	}
	if (!locale)
		return __atomic_load_n(&ascii_locale, __ATOMIC_RELAXED) ? "C" : "C.UTF-8";
	const char *name = host_locale_name(locale);
	if (!name)
		return NULL;
	__atomic_store_n(&ascii_locale, name[1] == 0, __ATOMIC_RELAXED);
	return name[1] ? "C.UTF-8" : "C";
}

// As in bionic, the mask has no effect.
locale_t bionic_newlocale(int mask, const char *locale, locale_t base)
{
	if (!locale || (mask & ~((1 << (BIONIC_LC_IDENTIFICATION + 1)) - 1))) {
		errno = EINVAL;
		return (locale_t)0;
	}
	const char *name = host_locale_name(locale);
	if (!name)
		return (locale_t)0;
	locale_t result = newlocale(LC_ALL_MASK, "C", base);
	locale_t utf8 = result && name[1] ? create_utf8_locale(result) : (locale_t)0;
	return utf8 ? utf8 : result;
}

static int is_utf8(locale_t locale)
{
	if (locale == LC_GLOBAL_LOCALE)
		return !__atomic_load_n(&ascii_locale, __ATOMIC_RELAXED);
	return !strcmp(nl_langinfo_l(CODESET, locale), "UTF-8");
}

size_t bionic___ctype_get_mb_cur_max(void)
{
	return is_utf8(uselocale((locale_t)0)) ? 4 : 1;
}

char *bionic_nl_langinfo_l(int item, locale_t locale)
{
	if (item <= 0 || item >= (int)ARRAY_SIZE(langinfo_items))
		return "";
	if (item == BIONIC_CODESET)
		return is_utf8(locale) ? "UTF-8" : "ASCII";
	return (char *)langinfo_items[item];
}

char *bionic_nl_langinfo(int item)
{
	return bionic_nl_langinfo_l(item, uselocale((locale_t)0));
}
