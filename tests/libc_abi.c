// Calls the libc wrappers with the bionic types. Guard bytes after each object show a write past its end.
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <ftw.h>
#include <ifaddrs.h>
#include <limits.h>
#include <linux/futex.h>
#include <locale.h>
#include <mntent.h>
#include <poll.h>
#include <malloc.h>
#include <pthread.h>
#include <search.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>

#ifndef __GLIBC__
#define dirent64 dirent
#define ftruncate64 ftruncate
// The linker gives applications the musl functions directly.
#define bionic_snprintf snprintf
#define bionic_asprintf asprintf
#define bionic_swprintf swprintf
#define bionic_sscanf sscanf
#define bionic_fscanf fscanf
#define bionic_swscanf swscanf
#define bionic_fdopen fdopen
#endif

static int failures;
#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "%s:%d: %s (errno %d)\n", __func__, __LINE__, #condition, errno); \
		failures++; \
	} \
} while (0)

#define GUARDED(type, name) \
	struct { type value; unsigned char guard[160]; } name; \
	memset(&name, 0xa5, sizeof(name))

static int intact_bytes(const unsigned char *guard)
{
	for (int i = 0; i < 160; i++)
		if (guard[i] != 0xa5)
			return 0;
	return 1;
}
#define INTACT(name) CHECK(intact_bytes((name).guard))

/* netdb */

struct guest_addrinfo {
	int ai_flags, ai_family, ai_socktype, ai_protocol;
	socklen_t ai_addrlen;
	char *ai_canonname;
	struct sockaddr *ai_addr;
	struct guest_addrinfo *ai_next;
};
void bionic_malloc_disable(void);
void bionic_malloc_enable(void);
int bionic_malloc_iterate(uintptr_t base, size_t size, void (*callback)(uintptr_t, size_t, void *), void *arg);
int bionic_getaddrinfo(const char *, const char *, const struct guest_addrinfo *, struct guest_addrinfo **);
void bionic_freeaddrinfo(struct guest_addrinfo *);
int bionic_getnameinfo(const struct sockaddr *, socklen_t, char *, size_t, char *, size_t, int);
const char *bionic_gai_strerror(int);

static void netdb(void)
{
	// AI_CANONNAME | AI_NUMERICHOST | AI_NUMERICSERV
	struct guest_addrinfo hints = { .ai_flags = 0xe, .ai_socktype = SOCK_STREAM }, *list = NULL;
	CHECK(bionic_getaddrinfo("127.0.0.1", "80", &hints, &list) == 0);
	if (list) {
		struct sockaddr_in *address = (struct sockaddr_in *)list->ai_addr;
		CHECK(list->ai_flags == 0xe && list->ai_addrlen == sizeof(*address));
		CHECK(address->sin_family == AF_INET && address->sin_port == htons(80));
		CHECK(list->ai_canonname && !strcmp(list->ai_canonname, "127.0.0.1"));

		char host[64], service[32];
		// NI_NUMERICHOST | NI_NUMERICSERV
		CHECK(bionic_getnameinfo(list->ai_addr, list->ai_addrlen, host, sizeof(host), service, sizeof(service), 0xa) == 0);
		CHECK(!strcmp(host, "127.0.0.1") && !strcmp(service, "80"));
		CHECK(bionic_getnameinfo(list->ai_addr, list->ai_addrlen, host, 2, NULL, 0, 2) == 14); // EAI_OVERFLOW
		bionic_freeaddrinfo(list);
	}
	CHECK(bionic_getaddrinfo("not-a-number", NULL, &hints, &list) == 8); // EAI_NONAME
	hints.ai_flags = 0x8;
	CHECK(bionic_getaddrinfo(NULL, "http", &hints, &list) == 8 || bionic_getaddrinfo(NULL, "http", &hints, &list) == 9);
	hints.ai_flags = 0x404; // AI_ADDRCONFIG | AI_NUMERICHOST
	int ret = bionic_getaddrinfo("127.0.0.1", "80", &hints, &list);
	CHECK(ret != 3); // EAI_BADFLAGS
	if (!ret)
		bionic_freeaddrinfo(list);
	hints.ai_flags = 0x4000;
	CHECK(bionic_getaddrinfo("127.0.0.1", "80", &hints, &list) == 3);
	hints = (struct guest_addrinfo){ .ai_family = 12345 };
	CHECK(bionic_getaddrinfo("127.0.0.1", "80", &hints, &list) == 5); // EAI_FAMILY
	CHECK(!strcmp(bionic_gai_strerror(8), "hostname nor servname provided, or not known"));
	CHECK(!strcmp(bionic_gai_strerror(-2), "Unknown error"));
}

/* signals */

typedef unsigned long guest_sigset;
typedef struct { unsigned long bits[64 / LONG_BIT]; } guest_sigset64;
struct guest_sigaction {
#ifdef __LP64__
	int flags;
	void (*handler)(int);
	guest_sigset mask;
#else
	void (*handler)(int);
	guest_sigset mask;
	int flags;
#endif
	void (*restorer)(void);
};
struct guest_sigaction64 {
#ifdef __LP64__
	int flags;
	void (*handler)(int);
	guest_sigset64 mask;
	void (*restorer)(void);
#else
	void (*handler)(int);
	int flags;
	void (*restorer)(void);
	guest_sigset64 mask;
#endif
};
int bionic_sigaction(int, const struct guest_sigaction *, struct guest_sigaction *);
int bionic_sigaction64(int, const struct guest_sigaction64 *, struct guest_sigaction64 *);
int bionic_sigemptyset(guest_sigset *);
int bionic_sigfillset(guest_sigset *);
int bionic_sigaddset(guest_sigset *, int);
int bionic_sigdelset(guest_sigset *, int);
int bionic_sigismember(const guest_sigset *, int);
int bionic_sigemptyset64(guest_sigset64 *);
int bionic_sigfillset64(guest_sigset64 *);
int bionic_sigaddset64(guest_sigset64 *, int);
int bionic_sigismember64(const guest_sigset64 *, int);
int bionic_sigprocmask(int, const guest_sigset *, guest_sigset *);
int bionic_sigprocmask64(int, const guest_sigset64 *, guest_sigset64 *);
int bionic_sigpending(guest_sigset *);
int bionic_sigtimedwait(const guest_sigset *, siginfo_t *, const struct timespec *);
int bionic_signalfd(int, const guest_sigset *, int);
int bionic_ppoll(struct pollfd *, nfds_t, const struct timespec *, const guest_sigset *);
int bionic_pselect(int, fd_set *, fd_set *, fd_set *, const struct timespec *, const guest_sigset *);
int bionic_epoll_pwait(int, struct epoll_event *, int, int, const guest_sigset *);

void (*bionic_signal(int, void (*)(int)))(int);
void (*bionic_bsd_signal(int, void (*)(int)))(int);

static volatile int calls, masked;
static guest_sigset64 seen;

static void handler(int sig)
{
	calls++;
	bionic_sigprocmask64(SIG_BLOCK, NULL, &seen);
	masked = bionic_sigismember64(&seen, SIGUSR2);
}

/* These functions replace the ones of ART. A claimed signal stays with ART. */
static int claimed_signal = -1, chain_calls;
static struct sigaction claimed_action;

__attribute__((visibility("default"))) int sigchain_sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
	chain_calls++;
	if (sig != claimed_signal)
		return sigaction(sig, act, old);
	if (old)
		*old = claimed_action;
	if (act)
		claimed_action = *act;
	return 0;
}

__attribute__((visibility("default"))) int sigchain_sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
	sigset_t allowed;
	if (set && how != SIG_UNBLOCK && claimed_signal > 0) {
		allowed = *set;
		sigdelset(&allowed, claimed_signal);
		set = &allowed;
	}
	return sigprocmask(how, set, old);
}

static void signal_chain(void)
{
	struct sigaction before, after;
	claimed_signal = SIGSEGV;
	chain_calls = 0;
	CHECK(!sigaction(SIGSEGV, NULL, &before));
	struct guest_sigaction action = { .handler = handler, .flags = SA_SIGINFO | SA_ONSTACK }, old;
	CHECK(!bionic_sigaction(SIGSEGV, &action, NULL) && chain_calls == 1);
	CHECK(!bionic_sigaction(SIGSEGV, NULL, &old) && old.handler == handler && old.flags == action.flags);
	CHECK(bionic_signal(SIGSEGV, SIG_IGN) == handler && claimed_action.sa_flags == SA_RESTART);
	CHECK(bionic_bsd_signal(SIGSEGV, SIG_DFL) == SIG_IGN && claimed_action.sa_handler == SIG_DFL);
	CHECK(!sigaction(SIGSEGV, NULL, &after) && after.sa_handler == before.sa_handler);

	guest_sigset all = ULONG_MAX, mask, saved;
	CHECK(!bionic_sigprocmask(SIG_SETMASK, &all, &saved) && !bionic_sigprocmask(SIG_SETMASK, &saved, &mask));
	CHECK(bionic_sigismember(&mask, SIGUSR1) == 1 && bionic_sigismember(&mask, SIGSEGV) == 0);
	claimed_signal = -1;

	int count = calls;
	CHECK(bionic_signal(SIGUSR2, handler) == SIG_DFL && !raise(SIGUSR2) && !raise(SIGUSR2) && calls == count + 2);
	CHECK(bionic_signal(SIGUSR2, SIG_DFL) == handler);
	errno = 0;
	CHECK(bionic_signal(0, handler) == SIG_ERR && errno == EINVAL);
}

static void signals(void)
{
	GUARDED(guest_sigset, set);
	GUARDED(guest_sigset, old);
	CHECK(bionic_sigfillset(&set.value) == 0 && set.value == ULONG_MAX);
	CHECK(bionic_sigdelset(&set.value, SIGKILL) == 0 && bionic_sigismember(&set.value, SIGKILL) == 0);
	CHECK(bionic_sigemptyset(&set.value) == 0 && set.value == 0);
	CHECK(bionic_sigaddset(&set.value, SIGUSR1) == 0 && bionic_sigismember(&set.value, SIGUSR1) == 1);
	CHECK(bionic_sigaddset(&set.value, 65) == -1 && errno == EINVAL);
	CHECK(bionic_sigaddset(&set.value, 0) == -1 && errno == EINVAL);

	struct guest_sigaction action = { .handler = handler, .mask = 1UL << (SIGUSR2 - 1), .flags = SA_RESTART };
	GUARDED(struct guest_sigaction, previous);
	CHECK(bionic_sigaction(SIGUSR1, &action, NULL) == 0);
	CHECK(bionic_sigaction(SIGUSR1, NULL, &previous.value) == 0);
	CHECK(previous.value.handler == handler && previous.value.mask == action.mask && previous.value.flags & SA_RESTART);
	raise(SIGUSR1);
	CHECK(calls == 1 && masked == 1);

	CHECK(bionic_sigprocmask(SIG_BLOCK, &set.value, &old.value) == 0 && !bionic_sigismember(&old.value, SIGUSR1));
	raise(SIGUSR1);
	CHECK(calls == 1);
	GUARDED(guest_sigset, pending);
	CHECK(bionic_sigpending(&pending.value) == 0 && bionic_sigismember(&pending.value, SIGUSR1) == 1);

	int fd = bionic_signalfd(-1, &set.value, SFD_NONBLOCK);
	struct signalfd_siginfo info;
	CHECK(fd >= 0 && read(fd, &info, sizeof(info)) == sizeof(info) && info.ssi_signo == SIGUSR1);
	close(fd);

	raise(SIGUSR1);
	siginfo_t waited;
	struct timespec none = {0}, second = { 1, 0 };
	CHECK(bionic_sigtimedwait(&set.value, &waited, &none) == SIGUSR1 && waited.si_signo == SIGUSR1);

	// each call must unblock the signal for its own duration
	guest_sigset empty = 0;
	raise(SIGUSR1);
	CHECK(bionic_ppoll(NULL, 0, &second, &empty) == -1 && errno == EINTR && calls == 2);
	raise(SIGUSR1);
	CHECK(bionic_pselect(0, NULL, NULL, NULL, &second, &empty) == -1 && errno == EINTR && calls == 3);
	raise(SIGUSR1);
	struct epoll_event event;
	int epoll = epoll_create1(0);
	CHECK(bionic_epoll_pwait(epoll, &event, 1, 1000, &empty) == -1 && errno == EINTR && calls == 4);
	CHECK(bionic_epoll_pwait(epoll, &event, 1, 0, NULL) == 0);
	close(epoll);
	CHECK(bionic_ppoll(NULL, 0, &none, NULL) == 0);
	CHECK(bionic_sigprocmask(SIG_SETMASK, &old.value, NULL) == 0);

	// a real-time signal is outside of the 32-bit set
	GUARDED(guest_sigset64, wide);
	CHECK(bionic_sigemptyset64(&wide.value) == 0 && bionic_sigaddset64(&wide.value, 40) == 0);
	struct guest_sigaction64 action64 = { .handler = handler, .mask = wide.value };
	bionic_sigaddset64(&action64.mask, SIGUSR2);
	GUARDED(struct guest_sigaction64, previous64);
	CHECK(bionic_sigaction64(40, &action64, NULL) == 0 && bionic_sigaction64(40, NULL, &previous64.value) == 0);
	CHECK(previous64.value.handler == handler && !memcmp(&previous64.value.mask, &action64.mask, sizeof(action64.mask)));
	raise(40);
	CHECK(calls == 5 && masked == 1 && bionic_sigismember64(&seen, 40) == 1);
	GUARDED(guest_sigset64, old64);
	CHECK(bionic_sigprocmask64(SIG_BLOCK, &wide.value, NULL) == 0 && bionic_sigprocmask64(SIG_UNBLOCK, &wide.value, &old64.value) == 0);
	CHECK(bionic_sigismember64(&old64.value, 40) == 1);

	// the host needs its own signals unblocked
	CHECK(bionic_sigfillset64(&wide.value) == 0 && bionic_sigprocmask64(SIG_BLOCK, &wide.value, &old64.value) == 0);
	CHECK(bionic_sigprocmask64(SIG_SETMASK, &old64.value, &wide.value) == 0);
	CHECK(bionic_sigismember64(&wide.value, 32) == 0 && bionic_sigismember64(&wide.value, 33) == 0 && bionic_sigismember64(&wide.value, 34) == 1);
	INTACT(set);
	INTACT(old);
	INTACT(previous);
	INTACT(pending);
	INTACT(wide);
	INTACT(previous64);
	INTACT(old64);
}

/* layouts */

struct guest_statfs {
	unsigned long f_type, f_bsize;
	uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
	int f_fsid[2];
	unsigned long f_namelen, f_frsize, f_flags, f_spare[4];
};
struct guest_statvfs {
	unsigned long f_bsize, f_frsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree, f_favail, f_fsid, f_flag, f_namemax;
#ifdef __LP64__
	uint32_t reserved[6];
#endif
};
struct guest_passwd {
	char *pw_name, *pw_passwd;
	uid_t pw_uid;
	gid_t pw_gid;
#ifdef __LP64__
	char *pw_gecos;
#endif
	char *pw_dir, *pw_shell;
};
typedef struct { int magic; size_t re_nsub; const char *endp; void *g; } guest_regex;
typedef struct { ssize_t so, eo; } guest_regmatch;
struct guest_termios { uint32_t iflag, oflag, cflag, lflag; unsigned char line, cc[19]; };

int bionic_statfs(const char *, struct guest_statfs *);
int bionic_fstatfs(int, struct guest_statfs *);
int bionic_statvfs(const char *, struct guest_statvfs *);
int bionic_fstatvfs64(int, struct guest_statvfs *);
int bionic_getpwuid_r(uid_t, struct guest_passwd *, char *, size_t, struct guest_passwd **);
struct guest_passwd *bionic_getpwuid(uid_t);
struct guest_passwd *bionic_getpwnam(const char *);
int bionic_regcomp(guest_regex *, const char *, int);
int bionic_regexec(const guest_regex *, const char *, size_t, guest_regmatch *, int);
size_t bionic_regerror(int, const guest_regex *, char *, size_t);
void bionic_regfree(guest_regex *);
int bionic_tcgetattr(int, struct guest_termios *);
int bionic_tcsetattr(int, int, const struct guest_termios *);
int bionic_cfsetspeed(struct guest_termios *, unsigned);
unsigned bionic_cfgetospeed(const struct guest_termios *);
int bionic_fgetpos(FILE *, long *);
int bionic_fsetpos(FILE *, const long *);
int bionic_fgetpos64(FILE *, int64_t *);
int bionic_fsetpos64(FILE *, const int64_t *);
long bionic_pathconf(const char *, int);
int bionic_scandir(const char *, struct dirent64 ***, int (*)(const struct dirent64 *), int (*)(const struct dirent64 **, const struct dirent64 **));
int bionic_alphasort(const struct dirent64 **, const struct dirent64 **);

static void layouts(void)
{
	GUARDED(struct guest_statfs, fs);
	struct statfs host_fs;
	CHECK(statfs("/", &host_fs) == 0 && bionic_statfs("/", &fs.value) == 0);
	CHECK(fs.value.f_type == (unsigned long)host_fs.f_type && fs.value.f_blocks == host_fs.f_blocks && fs.value.f_namelen == (unsigned long)host_fs.f_namelen);
	CHECK(bionic_fstatfs(-1, &fs.value) == -1 && errno == EBADF);
	INTACT(fs);

	GUARDED(struct guest_statvfs, vfs);
	struct statvfs host_vfs;
	CHECK(statvfs("/", &host_vfs) == 0 && bionic_statvfs("/", &vfs.value) == 0);
	CHECK(vfs.value.f_bsize == host_vfs.f_bsize && vfs.value.f_namemax == host_vfs.f_namemax);
	CHECK(vfs.value.f_blocks == (host_vfs.f_blocks > ULONG_MAX ? ULONG_MAX : host_vfs.f_blocks));
	int root = open("/", O_RDONLY);
	CHECK(bionic_fstatvfs64(root, &vfs.value) == 0 && vfs.value.f_namemax == host_vfs.f_namemax);
	close(root);
	INTACT(vfs);

	GUARDED(struct guest_passwd, user);
	struct guest_passwd *found = NULL;
	char buffer[1024];
	CHECK(bionic_getpwuid_r(0, &user.value, buffer, sizeof(buffer), &found) == 0);
	if (found) {
		CHECK(found == &user.value && !strcmp(found->pw_name, "root") && found->pw_dir[0] == '/' && found->pw_shell[0] == '/');
		found = bionic_getpwnam("root");
		CHECK(found && found->pw_uid == 0 && found->pw_dir[0] == '/');
		CHECK(bionic_getpwuid_r(0, &user.value, buffer, 1, &found) == ERANGE && !found);
	}
	CHECK(bionic_getpwuid(987654321) == NULL);
	INTACT(user);

	GUARDED(guest_regex, regex);
	guest_regmatch matches[3];
	CHECK(bionic_regcomp(&regex.value, "^(a+)(b*)$", 1 | 8) == 0 && regex.value.re_nsub == 2); // REG_EXTENDED | REG_NEWLINE
	CHECK(bionic_regexec(&regex.value, "x\naab\ny", 3, matches, 0) == 0);
	CHECK(matches[0].so == 2 && matches[0].eo == 5 && matches[1].eo == 4 && matches[2].so == 4);
	CHECK(bionic_regexec(&regex.value, "aac", 0, NULL, 0) == 1);
	INTACT(regex);
	bionic_regfree(&regex.value);
	bionic_regfree(&regex.value);
	CHECK(bionic_regcomp(&regex.value, "a.c", 4) == 0); // REG_NOSUB
	CHECK(bionic_regexec(&regex.value, "a\nc", 0, NULL, 0) == 0);
	bionic_regfree(&regex.value);
	CHECK(bionic_regcomp(&regex.value, "(", 1) != 0 && bionic_regerror(2, &regex.value, buffer, sizeof(buffer)) > 1);

	GUARDED(struct guest_termios, terminal);
	_Static_assert(sizeof(struct guest_termios) == 36, "wrong guest termios");
	int pty = posix_openpt(O_RDWR | O_NOCTTY);
	if (pty >= 0) {
		CHECK(bionic_tcgetattr(pty, &terminal.value) == 0);
		CHECK(bionic_cfsetspeed(&terminal.value, 0xf) == 0 && bionic_cfgetospeed(&terminal.value) == 0xf); // B38400
		terminal.value.lflag &= ~8; // ECHO
		CHECK(bionic_tcsetattr(pty, 0, &terminal.value) == 0);
		CHECK(bionic_tcgetattr(pty, &terminal.value) == 0 && !(terminal.value.lflag & 8));
		CHECK(bionic_tcsetattr(pty, 3, &terminal.value) == -1 && errno == EINVAL);
		close(pty);
	}
	CHECK(bionic_tcgetattr(-1, &terminal.value) == -1 && errno == EBADF);
	INTACT(terminal);

	GUARDED(long, position);
	GUARDED(int64_t, position64);
	FILE *file = tmpfile();
	CHECK(file && fputs("0123456789", file) >= 0 && fseek(file, 4, SEEK_SET) == 0);
	CHECK(bionic_fgetpos(file, &position.value) == 0 && position.value == 4);
	CHECK(bionic_fgetpos64(file, &position64.value) == 0 && position64.value == 4);
	rewind(file);
	CHECK(bionic_fsetpos(file, &position.value) == 0 && fgetc(file) == '4');
	rewind(file);
	CHECK(bionic_fsetpos64(file, &position64.value) == 0 && fgetc(file) == '4');
	fclose(file);
	INTACT(position);
	INTACT(position64);

	CHECK(bionic_pathconf("/", 4) == 255); // _PC_NAME_MAX
	CHECK(bionic_pathconf("/", 5) == 4096); // _PC_PATH_MAX
	CHECK(bionic_pathconf("/", 99) == -1 && errno == EINVAL);

	struct dirent64 **list;
	int count = bionic_scandir("/", &list, NULL, bionic_alphasort);
	int parents = 0;
	for (int i = 0; i < count; i++)
		parents += !strcmp(list[i]->d_name, ".") || !strcmp(list[i]->d_name, "..");
	CHECK(count > 2 && parents == 2);
	for (int i = 0; i < count; i++)
		free(list[i]);
	if (count > 0)
		free(list);
}

/* strings and locales */

int bionic_strerror_r(int, char *, size_t);
char *bionic_basename(const char *);
char *bionic_dirname(const char *);
#ifndef __LP64__
int bionic_basename_r(const char *, char *, size_t);
int bionic_dirname_r(const char *, char *, size_t);
#ifdef __GLIBC__
int bionic_fseek(FILE *, long, int);
#endif
#endif
#ifdef __arm__
void *bionic___aeabi_read_tp(void);
#endif
char *bionic_setlocale(int, const char *);
locale_t bionic_newlocale(int, const char *, locale_t);
size_t bionic___ctype_get_mb_cur_max(void);
char *bionic_nl_langinfo(int);
int bionic_strcoll(const char *, const char *);
int bionic_strcoll_l(const char *, const char *, locale_t);
size_t bionic_strxfrm_l(char *, const char *, size_t, locale_t);
int bionic_wcscoll_l(const wchar_t *, const wchar_t *, locale_t);
int bionic_toupper_l(int, locale_t);
int bionic_isalpha_l(int, locale_t);
int bionic_iswspace_l(wint_t, locale_t);
int bionic_iswalpha(wint_t);
wint_t bionic_towupper_l(wint_t, locale_t);
wint_t bionic_towupper(wint_t);
wint_t bionic_towlower(wint_t);
double bionic_strtod(const char *, char **);
double bionic_strtod_l(const char *, char **, locale_t);
long long bionic_strtoll_l(const char *, char **, int, locale_t);
unsigned long long bionic_wcstoull_l(const wchar_t *, wchar_t **, int, locale_t);
char *bionic_strptime_l(const char *, const char *, struct tm *, locale_t);
size_t bionic_strftime_l(char *, size_t, const char *, const struct tm *, locale_t);
char *bionic_strerror_l(int, locale_t);
int bionic_wcwidth(wchar_t);
int bionic_wcswidth(const wchar_t *, size_t);

static void strings(void)
{
	char buf[64] = "unchanged";
	CHECK(bionic_strerror_r(ENOENT, buf, sizeof(buf)) == 0 && !strcmp(buf, "No such file or directory"));
	CHECK(bionic_strerror_r(99999, buf, sizeof(buf)) == 0 && strstr(buf, "99999"));
	errno = 0;
	CHECK(bionic_strerror_r(ENOENT, buf, 4) == -1 && errno == ERANGE && !strcmp(buf, "No "));

	static const char *const paths[][3] = {
		{ "", ".", "." }, { "/", "/", "/" }, { "//", "/", "/" }, { "a", "a", "." }, { "a/", "a", "." },
		{ "/a", "a", "/" }, { "/a/", "a", "/" }, { "/a/b", "b", "/a" }, { "/a//b//", "b", "/a" }, { "a/b", "b", "a" },
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		CHECK(!strcmp(bionic_basename(paths[i][0]), paths[i][1]));
		CHECK(!strcmp(bionic_dirname(paths[i][0]), paths[i][2]));
	}
	CHECK(!strcmp(bionic_basename(NULL), ".") && !strcmp(bionic_dirname(NULL), "."));
#ifndef __LP64__
	char part[4];
	CHECK(bionic_basename_r("/usr/lib/", part, sizeof(part)) == 3 && !strcmp(part, "lib"));
	CHECK(bionic_basename_r("/usr/long", part, sizeof(part)) == -1 && errno == ERANGE && !strcmp(part, "lon"));
	CHECK(bionic_dirname_r("/usr/lib", NULL, 0) == 4 && bionic_dirname_r("/usr/lib", part, 0) == -1);
#ifdef __GLIBC__
	FILE *f = tmpfile();
	CHECK(f && !bionic_fseek(f, LONG_MAX, SEEK_SET) && bionic_fseek(f, 1, SEEK_CUR) == -1 && errno == EOVERFLOW);
	CHECK(f && !bionic_fseek(f, -1, SEEK_CUR) && !bionic_fseek(f, 1, SEEK_CUR) && ftell(f) == LONG_MAX);
	fclose(f);
#endif
#endif
#ifdef __arm__
	CHECK(bionic___aeabi_read_tp() == __builtin_thread_pointer());
#endif

	CHECK(bionic___ctype_get_mb_cur_max() == 4 && !strcmp(bionic_nl_langinfo(1), "UTF-8"));
	CHECK(!strcmp(bionic_nl_langinfo(8), "Sunday"));
	CHECK(!strcmp(bionic_setlocale(LC_ALL, "C"), "C") && bionic___ctype_get_mb_cur_max() == 1);
	CHECK(!strcmp(bionic_setlocale(LC_ALL, ""), "C.UTF-8") && bionic___ctype_get_mb_cur_max() == 4);
	CHECK(!bionic_setlocale(LC_ALL, "de_DE.UTF-8") && errno == ENOENT);
	CHECK(!strcmp(bionic_setlocale(LC_ALL, NULL), "C.UTF-8"));
	locale_t locale = bionic_newlocale(LC_ALL_MASK, "en_US.UTF-8", (locale_t)0);
	CHECK(locale != (locale_t)0);
	locale_t previous = uselocale(locale);
	CHECK(bionic___ctype_get_mb_cur_max() == 4 && !strcmp(localeconv()->decimal_point, "."));
	uselocale(bionic_newlocale(LC_NUMERIC_MASK, "C", (locale_t)0));
	CHECK(bionic___ctype_get_mb_cur_max() == 1);
	uselocale(previous);
	freelocale(locale);
	CHECK(!bionic_newlocale(1 << 13, "C", (locale_t)0) && errno == EINVAL);
	CHECK(!bionic_newlocale(LC_ALL_MASK, "xx", (locale_t)0) && errno == ENOENT);

	// A plain uselocale(0) returns this value, and an app passes it on.
	locale_t global = LC_GLOBAL_LOCALE;
	char key[8];
	char *end;
	wchar_t *wide_end;
	CHECK(bionic_strcoll_l("a", "b", global) < 0 && bionic_strcoll("B", "a") < 0);
	CHECK(bionic_strxfrm_l(key, "abc", sizeof(key), global) == 3 && !strcmp(key, "abc"));
	CHECK(bionic_wcscoll_l(L"a", L"b", global) < 0);
	CHECK(bionic_toupper_l('a', global) == 'A' && bionic_isalpha_l('a', global) && !bionic_isalpha_l('1', global));
	CHECK(bionic_iswspace_l(L' ', global) && bionic_towupper_l(L'a', global) == L'A' && bionic_towlower(L'A') == L'a');
	CHECK(bionic_strtod_l("1.5x", &end, global) == 1.5 && *end == 'x' && bionic_strtod("2.5", NULL) == 2.5);
	CHECK(bionic_strtoll_l("-9000000000", &end, 10, global) == -9000000000LL && !*end);
	CHECK(bionic_wcstoull_l(L"ff", &wide_end, 16, global) == 255 && !*wide_end);
	struct tm tm = {0};
	CHECK(bionic_strptime_l("12:34", "%H:%M", &tm, global) && tm.tm_hour == 12 && tm.tm_min == 34);
	CHECK(bionic_strftime_l(key, sizeof(key), "%H:%M", &tm, global) == 5 && !strcmp(key, "12:34"));
	CHECK(!strcmp(bionic_strerror_l(ENOENT, global), "No such file or directory"));
	CHECK(bionic_wcwidth(L'a') == 1 && bionic_wcswidth(L"ab", 2) == 2);
	locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
	if (utf8) {
		CHECK(bionic_iswalpha(0xe9) && bionic_towupper(0xe9) == 0xc9 && bionic_wcwidth(0x4e00) == 2);
		CHECK(bionic_wcwidth(0x9fff) == 2 && bionic_wcwidth(0x4dc0) == 2 && !bionic_wcwidth(0xad) && !bionic_wcwidth(0xd7b0) && bionic_wcwidth(0x7f) == -1);
		freelocale(utf8);
	}
}

/* multibyte */

typedef long guest_mbstate;
size_t bionic_mbrtowc(wchar_t *, const char *, size_t, guest_mbstate *);
size_t bionic_mbrlen(const char *, size_t, guest_mbstate *);
size_t bionic_wcrtomb(char *, wchar_t, guest_mbstate *);
size_t bionic_mbsrtowcs(wchar_t *, const char **, size_t, guest_mbstate *);
size_t bionic_mbsnrtowcs(wchar_t *, const char **, size_t, size_t, guest_mbstate *);
size_t bionic_wcsnrtombs(char *, const wchar_t **, size_t, size_t, guest_mbstate *);
size_t bionic_mbrtoc16(char16_t *, const char *, size_t, guest_mbstate *);
size_t bionic_c16rtomb(char *, char16_t, guest_mbstate *);
size_t bionic_mbstowcs(wchar_t *, const char *, size_t);
size_t bionic_wcstombs(char *, const wchar_t *, size_t);
int bionic_mbsinit(const guest_mbstate *);
int bionic_mbtowc(wchar_t *, const char *, size_t);

static void multibyte(void)
{
	GUARDED(guest_mbstate, state);
	state.value = 0;
	for (uint32_t c = 1; c < 0x110000; c++) {
		char bytes[8];
		wchar_t back = 0;
		size_t length = bionic_wcrtomb(bytes, c, &state.value);
		if (c >= 0xd800 && c < 0xe000)
			continue;
		size_t expected = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
		if (length != expected || bionic_mbrtowc(&back, bytes, length, &state.value) != length || (uint32_t)back != c) {
			CHECK(!"round trip");
			break;
		}
		for (size_t i = 0; i + 1 < length; i++)
			if (bionic_mbrtowc(&back, bytes + i, 1, &state.value) != (size_t)-2 || bionic_mbsinit(&state.value)) {
				CHECK(!"incomplete sequence");
				return;
			}
		if (bionic_mbrtowc(&back, bytes + length - 1, 1, &state.value) != 1 || (uint32_t)back != c) {
			CHECK(!"sequence in parts");
			break;
		}
	}
	CHECK(bionic_mbsinit(&state.value));

	static const char *const bad[] = { "\x80", "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf8\x88\x80\x80\x80", "\xc3(" };
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		errno = 0;
		CHECK(bionic_mbrlen(bad[i], strlen(bad[i]), &state.value) == (size_t)-1 && errno == EILSEQ);
	}

	CHECK(bionic_mbrtowc(NULL, "x", 0, &state.value) == (size_t)-2 && bionic_mbtowc(NULL, "x", 0) == -1);

	const char *text = "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80", *source = text;
	wchar_t wide[8];
	CHECK(bionic_mbsrtowcs(NULL, &source, 0, &state.value) == 4 && source == text);
	CHECK(bionic_mbsrtowcs(wide, &source, 8, &state.value) == 4 && !source && wide[3] == 0x1f600 && wide[4] == 0);
	source = text;
	CHECK(bionic_mbsnrtowcs(wide, &source, 3, 8, &state.value) == 2 && source == text + 3);
	CHECK(bionic_mbstowcs(wide, text, 8) == 4 && bionic_mbtowc(wide + 5, "\xc3", 1) == -1);

	char narrow[16];
	const wchar_t *wide_source = wide;
	CHECK(bionic_wcsnrtombs(narrow, &wide_source, 8, 4, &state.value) == 3 && wide_source == wide + 2);
	CHECK(bionic_wcstombs(narrow, wide, sizeof(narrow)) == strlen(text) && !strcmp(narrow, text));

	char16_t high = 0, low = 0;
	CHECK(bionic_mbrtoc16(&high, "\xf0\x9f\x98\x80", 4, &state.value) == 4 && high == 0xd83d);
	CHECK(bionic_mbrtoc16(&low, "x", 1, &state.value) == (size_t)-3 && low == 0xde00);
	CHECK(bionic_c16rtomb(narrow, high, &state.value) == 0 && bionic_c16rtomb(narrow, low, &state.value) == 4);
	CHECK(!memcmp(narrow, "\xf0\x9f\x98\x80", 4) && bionic_c16rtomb(narrow, low, &state.value) == (size_t)-1);
	INTACT(state);
}

/* fortify */

int bionic___isfinite(double);
char *bionic___stpncpy_chk2(char *, const char *, size_t, size_t, size_t);
size_t bionic___strlcat_chk(char *, const char *, size_t, size_t);

static void fortify(void)
{
	char buf[64];
	CHECK(bionic___isfinite(1e300) && !bionic___isfinite(__builtin_inf()));
	CHECK(bionic___stpncpy_chk2(buf, "abc", 8, sizeof(buf), 4) == buf + 3 && buf[7] == 0);
	CHECK(bionic___strlcat_chk(buf, "defgh", 6, sizeof(buf)) == 8 && !strcmp(buf, "abcde"));
}

/* files */

int bionic_open(const char *, int, ...);
int bionic_openat(int, const char *, int, ...);
FILE *bionic_fopen64(const char *, const char *);
DIR *bionic_opendir(const char *);
int bionic_closedir(DIR *);
void libc_bio_set_apply_path_overrides_func(_Bool (*)(char **));

static _Bool replace_path(char **path)
{
	if (strcmp(*path, "/replaced") && strcmp(*path, "/replaced-folder"))
		return 0;
	*path = strdup(strcmp(*path, "/replaced") ? "/dev" : "/dev/null");
	return 1;
}

int bionic_fchmodat(int, const char *, mode_t, int);

int bionic___register_atfork(void (*)(void), void (*)(void), void (*)(void), void *);
pid_t bionic_fork(void);
void bionic___cxa_finalize(void *);

static char fork_log[16];
static int fork_dso[3];

static void log_fork(char c)
{
	size_t n = strlen(fork_log);
	if (n < sizeof(fork_log) - 1)
		fork_log[n] = c;
}

static void prepare_a(void) { log_fork('a'); }
static void parent_a(void) { log_fork('b'); }
static void child_a(void) { log_fork('c'); }
static void parent_b(void) { log_fork('e'); }
static void late(void) { log_fork('x'); }

static void prepare_b(void)
{
	log_fork('d');
	bionic___register_atfork(late, late, late, &fork_dso[2]);
}

static void child_b(void)
{
	log_fork('f');
	bionic___cxa_finalize(&fork_dso[2]);
	bionic___register_atfork(NULL, NULL, NULL, &fork_dso[2]);
}

static void remove_late(void) { bionic___cxa_finalize(&fork_dso[2]); }

static void check_fork(pid_t (*function)(void), const char *parent, const char *child)
{
	memset(fork_log, 0, sizeof(fork_log));
	alarm(20);
	pid_t pid = function();
	CHECK(pid >= 0);
	if (!pid) {
		alarm(20);
		_exit(strcmp(fork_log, child) != 0);
	}
	int status = 0;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	alarm(0);
	CHECK(!strcmp(fork_log, parent));
}

static void *wait_for_close(void *fd)
{
	char c;
	return (void *)(intptr_t)read(*(int *)fd, &c, 1);
}

static void fork_handlers(void)
{
	// glibc locks its handler list only in a process with threads
	int fds[2];
	pthread_t thread;
	CHECK(pipe2(fds, O_CLOEXEC) == 0 && pthread_create(&thread, NULL, wait_for_close, &fds[0]) == 0);
	CHECK(bionic___register_atfork(prepare_a, parent_a, child_a, &fork_dso[0]) == 0);
	check_fork(fork, "ab", "ac");
	CHECK(bionic___register_atfork(prepare_b, parent_b, child_b, &fork_dso[1]) == 0);
	check_fork(bionic_fork, "dabe", "dacf");
	bionic___cxa_finalize(&fork_dso[1]);
	CHECK(bionic___register_atfork(remove_late, NULL, NULL, &fork_dso[1]) == 0);
	check_fork(bionic_fork, "ab", "ac");
	bionic___cxa_finalize(&fork_dso[0]);
	check_fork(bionic_fork, "", "");
	bionic___cxa_finalize(&fork_dso[1]);
	close(fds[1]);
	CHECK(pthread_join(thread, NULL) == 0);
	close(fds[0]);
}

static void files(void)
{
	char buf[4096] = {0};
	int fd = bionic_open("/proc/self/status", O_RDONLY);
	CHECK(fd >= 0 && read(fd, buf, sizeof(buf) - 1) > 0 && strstr(buf, "\nTracerPid:\t0\n"));
	close(fd);

	// the child is traced by this process
	pid_t child = fork();
	if (!child) {
		if (ptrace(PTRACE_TRACEME, 0, NULL, NULL))
			_exit(77);
		memset(buf, 0, sizeof(buf));
		int status = bionic_open("/proc/self/status", O_RDONLY | O_CLOEXEC);
		ssize_t size = status < 0 ? -1 : read(status, buf, sizeof(buf) - 1);
		_exit(size > 0 && strstr(buf, "\nTracerPid:\t0\n") && strstr(buf, "\nUid:") ? 0 : 1);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 77));

	errno = 0;
	CHECK(bionic_open(NULL, O_RDONLY) == -1 && errno == EFAULT);
	char path[] = "/tmp/libc_abi.XXXXXX";
	CHECK(mkdtemp(path) != NULL);
	int dir = bionic_open(path, O_RDONLY | O_DIRECTORY);
	fd = bionic_openat(dir, "file", O_CREAT | O_RDWR, 0640);
	struct stat st;
	CHECK(fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 0700) == 0600);
	CHECK(fcntl(fd, F_GETFL) != -1 && ftruncate64(fd, 3LL << 30) == 0);
	close(fd);
	fd = bionic_openat(dir, "file", O_RDONLY);
	CHECK(fd >= 0);
	close(fd);
	CHECK(bionic_fchmodat(dir, "file", 0600, AT_SYMLINK_NOFOLLOW) == 0 && fstatat(dir, "file", &st, 0) == 0 && (st.st_mode & 0777) == 0600);
	CHECK(symlinkat("file", dir, "link") == 0);
	CHECK(bionic_fchmodat(dir, "link", 0640, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOTSUP);
	CHECK(bionic_fchmodat(dir, "link", 0640, 0) == 0 && fstatat(dir, "file", &st, 0) == 0 && (st.st_mode & 0777) == 0640);
	CHECK(bionic_fchmodat(dir, "absent", 0640, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOENT);
	unlinkat(dir, "link", 0);
	unlinkat(dir, "file", 0);
	close(dir);
	rmdir(path);

	libc_bio_set_apply_path_overrides_func(replace_path);
	fd = bionic_openat(AT_FDCWD, "/replaced", O_RDONLY);
	FILE *file = bionic_fopen64("/replaced", "r");
	CHECK(fd >= 0 && file);
	close(fd);
	if (file)
		fclose(file);
	DIR *folder = bionic_opendir("/replaced-folder");
	CHECK(folder);
	if (folder)
		bionic_closedir(folder);
}

/* system calls */

ssize_t bionic_getrandom(void *, size_t, unsigned);
int bionic_getentropy(void *, size_t);
int bionic_memfd_create(const char *, unsigned);
ssize_t bionic_copy_file_range(int, int64_t *, int, int64_t *, size_t, unsigned);
void bionic_android_fdsan_exchange_owner_tag(int, uint64_t, uint64_t);

pid_t bionic_pthread_gettid_np(pthread_t);
void *bionic_aligned_alloc(size_t, size_t);

static void *store_thread_id(void *id)
{
	*(pid_t *)id = syscall(SYS_gettid);
	return NULL;
}

static void system_calls(void)
{
	static const char *const separate[] = { "timer_create", "aio_read", "mq_open", "shm_open", "openpty", "forkpty" };
	for (size_t i = 0; i < sizeof(separate) / sizeof(separate[0]); i++)
		CHECK(dlsym(RTLD_DEFAULT, separate[i]));

	CHECK(bionic_pthread_gettid_np(pthread_self()) == syscall(SYS_gettid));
	pthread_t thread;
	pid_t id = 0;
	CHECK(pthread_create(&thread, NULL, store_thread_id, &id) == 0);
	pid_t other = bionic_pthread_gettid_np(thread);
	pthread_join(thread, NULL);
	CHECK(other == id || other == -1);

	void *aligned = bionic_aligned_alloc(64, 128);
	CHECK(aligned && !((uintptr_t)aligned & 63));
	free(aligned);
	CHECK(!bionic_aligned_alloc(3, 3) && errno == EINVAL && !bionic_aligned_alloc(64, 65));

	unsigned char random[300] = {0}, zero[32] = {0};
	CHECK(bionic_getrandom(random, 32, 0) == 32 && memcmp(random, zero, 32));
	CHECK(bionic_getentropy(random + 32, 256) == 0 && memcmp(random + 32, zero, 32));
	CHECK(bionic_getentropy(random, 257) == -1 && errno == EIO);
	int from = bionic_memfd_create("from", 1), to = bionic_memfd_create("to", 1);
	CHECK(from >= 0 && write(from, "abcdef", 6) == 6);
	int64_t offset = 2;
	CHECK(bionic_copy_file_range(from, &offset, to, NULL, 4, 0) == 4 ? offset == 6 : errno == ENOSYS || errno == EXDEV || errno == EINVAL);
	close(from);
	close(to);
}

/* the owners of file descriptors */

uint64_t bionic_android_fdsan_create_owner_tag(int, uint64_t), bionic_android_fdsan_get_owner_tag(int), bionic_android_fdsan_get_tag_value(uint64_t);
int bionic_android_fdsan_close_with_tag(int, uint64_t), bionic_android_fdsan_get_error_level(void), bionic_android_fdsan_set_error_level(int);
int bionic_close(int), bionic_fclose(FILE *), bionic_closedir(DIR *);
DIR *bionic_opendir(const char *);

static int status_after_wrong_close(int fd)
{
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		struct rlimit limit = {0};
		setrlimit(RLIMIT_CORE, &limit);
		close(STDERR_FILENO);
		bool off = bionic_android_fdsan_get_error_level() == 0;
		bionic_android_fdsan_set_error_level(3);
		bionic_close(fd);
		_exit(off);
	}
	int status = -1;
	waitpid(child, &status, 0);
	return status;
}

static void descriptor_owners(void)
{
	uint64_t tag = bionic_android_fdsan_create_owner_tag(3, ~0ULL);
	CHECK(bionic_android_fdsan_get_tag_value(tag) == ~0ULL);

	int fd = open("/dev/null", O_RDONLY);
	CHECK(WEXITSTATUS(status_after_wrong_close(fd)) == 1);
	bionic_android_fdsan_exchange_owner_tag(fd, 0, tag);
	CHECK(bionic_android_fdsan_get_owner_tag(fd) == tag);
	CHECK(WTERMSIG(status_after_wrong_close(fd)) == SIGABRT);
	pid_t child = vfork();
	if (child == 0) {
		bionic_android_fdsan_close_with_tag(fd, tag);
		_exit(0);
	}
	waitpid(child, NULL, 0);
	CHECK(bionic_android_fdsan_get_owner_tag(fd) == tag);
	CHECK(bionic_android_fdsan_close_with_tag(fd, tag) == 0 && bionic_android_fdsan_get_owner_tag(fd) == 0);

	FILE *file = bionic_fopen64("/dev/null", "r");
	DIR *directory = bionic_opendir("/");
	int file_fd = fileno(file), directory_fd = dirfd(directory);
	CHECK(bionic_android_fdsan_get_owner_tag(file_fd) >> 56 == 1 && bionic_android_fdsan_get_owner_tag(directory_fd) >> 56 == 2);
	int level = bionic_android_fdsan_set_error_level(3);
	CHECK(bionic_fclose(file) == 0 && bionic_closedir(directory) == 0);
	CHECK(bionic_fclose(fopen("/dev/null", "r")) == 0 && bionic_closedir(opendir("/")) == 0);
	bionic_android_fdsan_set_error_level(level);
	CHECK(!bionic_android_fdsan_get_owner_tag(file_fd) && !bionic_android_fdsan_get_owner_tag(directory_fd));
}

#if defined(__arm__) || defined(__x86_64__)
int bionic_sigsetjmp(long *, int) __attribute__((returns_twice));
void bionic_siglongjmp(long *, int) __attribute__((noreturn));

static void jumps(void)
{
	static long buffer[64];
	sigset_t set, old;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	for (volatile int save = 0; save < 2; save++) {
		volatile int count = 0;
		pthread_sigmask(SIG_UNBLOCK, &set, NULL);
		fesetround(FE_UPWARD);
		int value = bionic_sigsetjmp(buffer, save);
		if (!value) {
			fesetround(FE_TONEAREST);
			pthread_sigmask(SIG_BLOCK, &set, NULL);
			count++;
			bionic_siglongjmp(buffer, 5);
		}
		CHECK(value == 5 && count == 1);
#ifdef __arm__
		CHECK(fegetround() == FE_UPWARD);
#endif
		fesetround(FE_TONEAREST);
		pthread_sigmask(SIG_UNBLOCK, &set, &old);
		CHECK(sigismember(&old, SIGUSR2) == !save);
	}
	int value = bionic_sigsetjmp(buffer, 0);
	if (!value)
		bionic_siglongjmp(buffer, 0);
	CHECK(value == 1);
}
#endif

/* math: the rounding modes are 0 to 3 in bionic on ARM */

#if defined(__arm__) || defined(__aarch64__)
int bionic_fesetround(int);
int bionic_fegetround(void);
int bionic_feraiseexcept(int);
#endif
#ifdef __arm__
long bionic_lrint(double);
long bionic_lrintf(float);
#endif
double bionic_gamma_r(double, int *);

static void math(void)
{
	// glibc before 2.28 adds the load address to an absolute symbol.
	const fenv_t *environment = dlsym(RTLD_DEFAULT, "__fe_dfl_env");
	CHECK(environment && fesetenv(environment) == 0 && fegetround() == FE_TONEAREST);
	int sign;
	CHECK(bionic_gamma_r(1, &sign) == 0 && sign == 1);
#if defined(__arm__) || defined(__aarch64__)
	for (int mode = 0; mode < 4; mode++)
		CHECK(bionic_fesetround(mode) == 0 && bionic_fegetround() == mode);
	CHECK(bionic_fesetround(4) == -1 && bionic_fesetround(0) == 0);
	feclearexcept(FE_ALL_EXCEPT);
	CHECK(bionic_feraiseexcept(FE_OVERFLOW) == 0 && fetestexcept(FE_ALL_EXCEPT) == FE_OVERFLOW);
	feclearexcept(FE_ALL_EXCEPT);
#endif
#ifdef __arm__
	static const long rounded[4][4] = { { 2, 2, -2, 4 }, { 2, 3, -1, 4 }, { 1, 2, -2, 3 }, { 1, 2, -1, 3 } };
	static const double values[4] = { 1.5, 2.5, -1.5, 3.5 };
	for (int mode = 0; mode < 4; mode++) {
		bionic_fesetround(mode);
		for (int i = 0; i < 4; i++)
			CHECK(bionic_lrint(values[i]) == rounded[mode][i] && bionic_lrintf(values[i]) == rounded[mode][i]);
	}
	bionic_fesetround(0);
	CHECK(bionic_lrint(-123456789.4) == -123456789);
#endif
}

/* path matching and directory walks */

struct guest_glob {
	size_t gl_pathc, gl_matchc, gl_offs;
	int gl_flags;
	char **gl_pathv;
	void *functions[6];
};
int bionic_fnmatch(const char *, const char *, int);
int bionic_glob(const char *, int, int (*)(const char *, int), struct guest_glob *);
void bionic_globfree(struct guest_glob *);
int bionic_nftw(const char *, int (*)(const char *, const struct stat *, int, struct FTW *), int, int);
int bionic_ftw(const char *, int (*)(const char *, const struct stat *, int), int);
int bionic_hcreate_r(size_t, void **);
int bionic_hsearch_r(ENTRY, ACTION, ENTRY **, void **);
void bionic_hdestroy_r(void **);
long bionic_sysconf(int);

static char visited[64];
static int visit_nftw(const char *path, const struct stat *buf, int type, struct FTW *position)
{
	size_t used = strlen(visited);
	(void)path;
	snprintf(visited + used, sizeof(visited) - used, "%d%d%c ", position->level, type, S_ISDIR(buf->st_mode) ? 'd' : 'f');
	return 0;
}

static int visit_ftw(const char *path, const struct stat *buf, int type)
{
	(void)path;
	(void)buf;
	return type == 0 ? 7 : 0;
}

static void walks(void)
{
	enum { NOESCAPE = 1, PATHNAME = 2 };
	CHECK(bionic_fnmatch("*", "a/b", 0) == 0 && bionic_fnmatch("*", "a/b", PATHNAME) != 0);
	CHECK(bionic_fnmatch("\\*", "\\a", NOESCAPE) == 0 && bionic_fnmatch("\\*", "\\a", 0) != 0);

	char dir[] = "/tmp/bionic_walk_XXXXXX", path[64], pattern[64];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/x1", dir);
	close(open(path, O_CREAT | O_WRONLY, 0600));

	enum { APPEND = 1, DOOFFS = 2, NOCHECK = 0x10, NOSPACE = -1, NOMATCH = -3 };
	GUARDED(struct guest_glob, found);
	snprintf(pattern, sizeof(pattern), "%s/x*", dir);
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
	size_t offs = 0; // the interceptor reads the reserved slots as strings
#else
	size_t offs = 2;
#endif
	found.value.gl_offs = offs;
	CHECK(bionic_glob(pattern, DOOFFS, NULL, &found.value) == 0 && found.value.gl_pathc == 1 && found.value.gl_matchc == 1);
	for (size_t i = 0; i < offs; i++)
		CHECK(!found.value.gl_pathv[i]);
	CHECK(!strcmp(found.value.gl_pathv[offs], path));
	CHECK(bionic_glob(pattern, DOOFFS | APPEND, NULL, &found.value) == 0 && found.value.gl_pathc == 2 && found.value.gl_matchc == 1);
	bionic_globfree(&found.value);
	CHECK(bionic_glob("/no such/*", 0, NULL, &found.value) == NOMATCH && found.value.gl_pathc == 0);
	CHECK(bionic_glob("/no such/*", APPEND | NOCHECK, NULL, &found.value) == 0 && found.value.gl_pathc == 1 && found.value.gl_matchc == 0);
	bionic_globfree(&found.value);
	INTACT(found);

	enum { PHYS = 1, DEPTH = 4 };
	CHECK(bionic_nftw(dir, visit_nftw, 4, PHYS) == 0 && !strcmp(visited, "01d 10f "));
	visited[0] = 0;
	CHECK(bionic_nftw(dir, visit_nftw, 4, PHYS | DEPTH) == 0 && !strcmp(visited, "10f 03d "));
	CHECK(bionic_ftw(dir, visit_ftw, 4) == 7);
	unlink(path);
	rmdir(dir);

	GUARDED(void *, table);
	ENTRY *entry;
	CHECK(bionic_hcreate_r(10, &table.value) != 0);
	CHECK(bionic_hsearch_r((ENTRY){ "a", "b" }, ENTER, &entry, &table.value) != 0);
	CHECK(bionic_hsearch_r((ENTRY){ "a", NULL }, FIND, &entry, &table.value) != 0 && !strcmp(entry->data, "b"));
	static char keys[3000][8];
	for (int i = 0; i < 3000; i++) {
		sprintf(keys[i], "k%d", i);
		CHECK(bionic_hsearch_r((ENTRY){ keys[i], keys[i] }, ENTER, &entry, &table.value) != 0);
	}
	for (int i = 0; i < 3000; i++)
		CHECK(bionic_hsearch_r((ENTRY){ keys[i], NULL }, FIND, &entry, &table.value) != 0 && entry->data == keys[i]);
	errno = 0;
	CHECK(bionic_hsearch_r((ENTRY){ "missing", NULL }, FIND, &entry, &table.value) == 0 && errno == ESRCH);
	bionic_hdestroy_r(&table.value);
	INTACT(table);

	errno = 0;
	CHECK(bionic_sysconf(-1) == -1 && errno == EINVAL && bionic_sysconf(0x27) == 4096);
	CHECK(bionic_sysconf(0x4b) == 128 && bionic_sysconf(0x4c) == (sizeof(long) == 4 ? 8192 : 16384));
	CHECK(bionic_sysconf(0x9e) == -1 && bionic_sysconf(0) >= 131072);
}

/* results for invalid arguments */

ssize_t bionic_fgetxattr(int, const char *, void *, size_t);
int bionic_faccessat(int, const char *, int, int);
int bionic_fexecve(int, char *const *, char *const *);
char *bionic_realpath(const char *, char *);
char *bionic_tempnam(const char *, const char *);
FILE *bionic_open_memstream(char **, size_t *);
int bionic_unlockpt(int);
int bionic_getdomainname(char *, size_t);
int bionic_getloadavg(double *, int);
int bionic_mallopt(int, int);
char *bionic_getlogin(void);
int bionic_getlogin_r(char *, size_t);
void bionic_if_freenameindex(void *);
void *bionic_ether_aton_r(const char *, void *);
unsigned int bionic_inet_nsap_addr(const char *, unsigned char *, int);
char *bionic_inet_nsap_ntoa(int, const unsigned char *, char *);
const char *bionic___p_class(int);
const char *bionic___p_type(int);
int bionic___b64_pton(const char *, unsigned char *, size_t);

int bionic_res_mkquery(int, const char *, int, int, const unsigned char *, int, const unsigned char *, unsigned char *, int);
#ifdef __LP64__
#define NS(name) bionic_ns_##name
#else
#define NS(name) bionic___ns_##name
#endif
int NS(initparse)(const unsigned char *, int, void *);
int NS(parserr)(void *, int, int, void *);
int NS(sprintrr)(const void *, const void *, const char *, const char *, char *, size_t);
int bionic_dn_expand(const unsigned char *, const unsigned char *, const unsigned char *, char *, int);
int bionic___dn_comp(const char *, unsigned char *, int, unsigned char **, unsigned char **);
unsigned int bionic__getlong(const unsigned char *);

static void resolver(void)
{
	unsigned char packet[512];
	int size = bionic_res_mkquery(0, "www.example.com", 1, 1, NULL, 0, NULL, packet, sizeof(packet));
	CHECK(size == 12 + 17 + 4);

	// The answer names the question with a pointer to offset 12.
	static const unsigned char answer[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0x0e, 0x10, 0, 4, 192, 0, 2, 1};
	memcpy(packet + size, answer, sizeof(answer));
	packet[2] |= 0x80;
	packet[7] = 1;
	size += sizeof(answer);

	union { char bytes[2048]; void *align; } handle, record;
	char text[256];
	CHECK(NS(initparse)(packet, size, &handle) == 0);
	CHECK(NS(parserr)(&handle, 1, 0, &record) == 0);
	CHECK(NS(sprintrr)(&handle, &record, NULL, NULL, text, sizeof(text)) > 0);
	CHECK(!strncmp(text, "www.example.com.", 16) && strstr(text, "1H IN A") && strstr(text, "192.0.2.1"));
	errno = 0;
	CHECK(NS(parserr)(&handle, 1, 1, &record) == -1 && errno == ENODEV);
	CHECK(NS(initparse)(packet, size - 1, &handle) == -1 && errno == EMSGSIZE);

	CHECK(bionic_dn_expand(packet, packet + size, packet + 33, text, sizeof(text)) == 2 && !strcmp(text, "www.example.com"));
	CHECK(bionic___dn_comp("a.b", packet, sizeof(packet), NULL, NULL) == 5 && !memcmp(packet, "\1a\1b", 5));
	CHECK(bionic__getlong((const unsigned char *)"\1\2\3\4") == 0x01020304);
}

long bionic_syscall(long, ...);

static void system_call(void)
{
	/* PRIVATE_EXPEDITED and its registration */
	const long barrier = 8, registration = 16;
	const long supported = syscall(SYS_membarrier, 0, 0);
	CHECK(bionic_syscall(SYS_getpid) == getpid());
	char byte = 0;
	int fd = open("/proc/self/exe", O_RDONLY);
#ifdef __LP64__
	CHECK(bionic_syscall(SYS_pread64, fd, &byte, 1, 1L) == 1 && byte == 'E');
#else
	CHECK(bionic_syscall(SYS_pread64, fd, &byte, 1, 0, 1, 0) == 1 && byte == 'E');
#endif
	close(fd);
	if (supported < 0 || !(supported & registration))
		return;
	/* The host program registers itself, and the Android code has no registration. */
	CHECK(syscall(SYS_membarrier, registration, 0) == 0 && syscall(SYS_membarrier, barrier, 0) == 0);
	errno = 0;
	CHECK(bionic_syscall(SYS_membarrier, barrier, 0) == -1 && errno == EPERM);
	CHECK(bionic_syscall(SYS_membarrier, registration, 0) == 0 && bionic_syscall(SYS_membarrier, barrier, 0) == 0);
}

#ifndef __LP64__
long bionic___set_errno(int);
int bionic___openat(int, const char *, int, int);
int bionic_getdents(unsigned, void *, unsigned);
int bionic___getcwd(char *, size_t);
int bionic___rt_sigprocmask(int, const void *, void *, size_t);
int bionic___futex_wait(volatile void *, int, const void *);
int bionic___futex_wake(volatile void *, int);
void **bionic___get_tls(void);
uintmax_t bionic_strntoumax(const char *, char **, int, size_t);
char *bionic_strtotimeval(const char *, struct timeval *);
extern const unsigned char bionic___popcount_tab[256];

static void private_names(void)
{
	char text[4096], *end;
	errno = 0;
	CHECK(bionic___set_errno(EIO) == -1 && errno == EIO);
	int fd = bionic___openat(AT_FDCWD, "/", O_RDONLY | O_DIRECTORY, 0);
	CHECK(fd >= 0 && bionic_getdents(fd, text, sizeof(text)) > 0);
	close(fd);
	CHECK(bionic___getcwd(text, sizeof(text)) == (int)strlen(text) + 1);
	uint64_t mask;
	CHECK(bionic___rt_sigprocmask(SIG_BLOCK, NULL, &mask, sizeof(mask)) == 0);
	int word = 1;
	CHECK(bionic___futex_wait(&word, 2, NULL) == -EAGAIN && bionic___futex_wake(&word, 1) == 0);
	CHECK(bionic___get_tls() == bionic___get_tls() && bionic___get_tls()[1] == (void *)pthread_self());
	CHECK(bionic_strntoumax(" 0x1fg", &end, 0, 6) == 0x1f && *end == 'g' && bionic_strntoumax("-1234", NULL, 10, 3) == (uintmax_t)-12);
	struct timeval time;
	CHECK(*bionic_strtotimeval("12.0345x", &time) == 'x' && time.tv_sec == 12 && time.tv_usec == 34500);
#ifdef __arm__
	for (int i = 0; i < 256; i++)
		CHECK(bionic___popcount_tab[i] == __builtin_popcount(i));
#endif
}
#endif

static void arguments(void)
{
	char dir[] = "/tmp/bionic_args_XXXXXX", path[64], text[4096];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/file", dir);
	int file = open(path, O_CREAT | O_RDWR, 0600), opath = open(path, O_PATH);
	CHECK(bionic_realpath(path, text) == text && !strcmp(text, path));
	errno = 0;
	CHECK(bionic_fgetxattr(opath, "user.none", text, sizeof(text)) == -1 && errno != EBADF);
	CHECK(bionic_fgetxattr(-1, "user.none", text, sizeof(text)) == -1 && errno == EBADF);
	CHECK(bionic_unlockpt(file) == -1 && errno == ENOTTY);
	CHECK(bionic_faccessat(AT_FDCWD, path, R_OK, 0) == 0);
	CHECK(bionic_faccessat(AT_FDCWD, path, R_OK, AT_SYMLINK_NOFOLLOW) == -1 && errno == EINVAL);
	CHECK(bionic_faccessat(AT_FDCWD, path, 1234 & ~7, 0) == -1 && errno == EINVAL);
	snprintf(text, sizeof(text), "/proc/self/fd/%d", file);
	unlink(path);
	CHECK(!bionic_realpath(text, NULL) && errno == ENOENT);
	CHECK(!bionic_realpath(NULL, NULL) && errno == EINVAL);
	close(file);
	close(opath);
	rmdir(dir);

	char *const args[] = { "none", NULL };
	CHECK(bionic_fexecve(-1, args, args + 1) == -1 && errno == EBADF);
	unsetenv("TMPDIR");
	char *name = bionic_tempnam("/a/b", NULL);
	CHECK(name && !strncmp(name, "/a/b/tempnam.", 13) && strlen(name) == 23);
	free(name);
	size_t size;
	CHECK(!bionic_open_memstream(NULL, &size) && errno == EINVAL);

	double load[3];
	CHECK(bionic_getloadavg(load, -1) == -1 && bionic_getloadavg(load, 9) == 3 && load[0] >= 0);
	CHECK(bionic_getdomainname(text, 0) == -1 && errno == EINVAL && bionic_getdomainname(text, sizeof(text)) == 0);
	CHECK(bionic_mallopt(-1000, 1) == 0 && bionic_mallopt(-100, 1) == 1 && bionic_mallopt(-101, 0) == 1);
	if (bionic_getlogin())
		CHECK(bionic_getlogin_r(text, 0) == ERANGE && bionic_getlogin_r(text, sizeof(text)) == 0 && !strcmp(text, bionic_getlogin()));

	bionic_if_freenameindex(NULL);
	unsigned char bytes[16];
	CHECK(bionic_ether_aton_r("01:23:45:67:89:aB", bytes) == bytes && !memcmp(bytes, "\x01\x23\x45\x67\x89\xab", 6));
	CHECK(!bionic_ether_aton_r("1:23:45:67:89:ab", bytes) && !bionic_ether_aton_r("01:23:45:67:89:ab ", bytes));
	CHECK(bionic_inet_nsap_addr("0x1122.33+44", bytes, sizeof(bytes)) == 4 && !memcmp(bytes, "\x11\x22\x33\x44", 4));
	CHECK(bionic_inet_nsap_addr("0x123", bytes, sizeof(bytes)) == 0 && bionic_inet_nsap_addr("12", bytes, sizeof(bytes)) == 0);
	CHECK(!strcmp(bionic_inet_nsap_ntoa(3, (const unsigned char *)"\x11\xab\x33", text), "0x11.AB33"));
	CHECK(!strcmp(bionic___p_class(1), "IN") && !strcmp(bionic___p_class(9), "CLASS9") && !strcmp(bionic___p_class(-1), "BADCLASS"));
	CHECK(!strcmp(bionic___p_type(28), "AAAA") && !strcmp(bionic___p_type(999), "TYPE999") && !strcmp(bionic___p_type(-1), "BADTYPE"));

	static const struct {
		const char *text;
		size_t size;
		int length;
	} encoded[] = {
		{ "aGVsbG8=", 5, 5 }, { "aGVsbG8=", 4, -1 }, { " aGVs bG8 = ", 5, 5 }, { "aGVsbA==", 4, 4 }, { "aGVs", 3, 3 }, { "aGVs", 2, -1 },
		{ "aGVsbA=", 16, -1 }, { "aGVsbG8", 16, -1 }, { "aGVsbG9=", 16, -1 }, { "aG=x", 16, -1 }, { "a*==", 16, -1 }, { "", 0, 0 },
	};
	for (size_t i = 0; i < sizeof(encoded) / sizeof(encoded[0]); i++) {
		unsigned char *exact = malloc(encoded[i].size ? encoded[i].size : 1);
		CHECK(bionic___b64_pton(encoded[i].text, exact, encoded[i].size) == encoded[i].length);
		CHECK(encoded[i].length <= 0 || !memcmp(exact, "hello", encoded[i].length));
		free(exact);
	}
}

/* processes */

int bionic_posix_spawn(pid_t *, const char *, void *const *, void *const *, char *const [], char *const []);
int bionic_posix_spawnattr_init(void **);
int bionic_posix_spawnattr_destroy(void **);
int bionic_posix_spawnattr_setflags(void **, short);
int bionic_posix_spawnattr_setsigmask(void **, const unsigned long *);
int bionic_posix_spawnattr_getsigmask(void *const *, unsigned long *);
int bionic_posix_spawn_file_actions_init(void **);
int bionic_posix_spawn_file_actions_destroy(void **);
int bionic_posix_spawn_file_actions_adddup2(void **, int, int);
int bionic_posix_spawn_file_actions_addchdir_np(void **, const char *);
int bionic_posix_spawn_file_actions_addfchdir_np(void **, int);

static void spawn(void)
{
	GUARDED(void *, attr);
	GUARDED(void *, actions);
	GUARDED(unsigned long, mask);
	unsigned long wanted = 1UL << (SIGUSR1 - 1);
	CHECK(!bionic_posix_spawnattr_init(&attr.value) && !bionic_posix_spawn_file_actions_init(&actions.value));
	CHECK(bionic_posix_spawnattr_setflags(&attr.value, 0x400) == EINVAL && !bionic_posix_spawnattr_setflags(&attr.value, 8));
	CHECK(!bionic_posix_spawnattr_setsigmask(&attr.value, &wanted));
	CHECK(!bionic_posix_spawnattr_getsigmask(&attr.value, &mask.value) && mask.value == wanted);
	INTACT(mask);

	int fds[2], status;
	pid_t pid;
	char text[8] = "";
	char *const args[] = { "sh", "-c", "echo hello", NULL };
	CHECK(!pipe(fds) && !bionic_posix_spawn_file_actions_adddup2(&actions.value, fds[1], STDOUT_FILENO));
	CHECK(!bionic_posix_spawn(&pid, "/bin/sh", &actions.value, &attr.value, args, NULL));
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	close(fds[1]);
	CHECK(read(fds[0], text, sizeof(text)) == 6 && !memcmp(text, "hello", 5));
	close(fds[0]);

	/* the child reports an absent program, as on Android */
	CHECK(!bionic_posix_spawn(&pid, "/absent", NULL, NULL, args, NULL));
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 127);

	char *const in_proc[] = { "sh", "-c", "test $(pwd) = /proc", NULL };
	int proc = open("/proc", O_RDONLY | O_DIRECTORY);
	bionic_posix_spawn_file_actions_destroy(&actions.value);
	CHECK(!bionic_posix_spawn_file_actions_init(&actions.value));
	CHECK(!bionic_posix_spawn_file_actions_addchdir_np(&actions.value, "/dev"));
	CHECK(!bionic_posix_spawn_file_actions_addfchdir_np(&actions.value, proc));
	CHECK(!bionic_posix_spawn(&pid, "/bin/sh", &actions.value, NULL, in_proc, NULL));
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	close(proc);

	char *const session[] = { "sh", "-c", "read -r _ _ _ _ _ session _ < /proc/$$/stat; test $session = $$", NULL };
	CHECK(!bionic_posix_spawnattr_setflags(&attr.value, 0x80));
	CHECK(!bionic_posix_spawn(&pid, "/bin/sh", NULL, &attr.value, session, NULL));
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	bionic_posix_spawnattr_destroy(&attr.value);
	bionic_posix_spawn_file_actions_destroy(&actions.value);
	INTACT(attr);
	INTACT(actions);
}

/* the locale of the host program must not reach the guest */

int bionic_snprintf(char *, size_t, const char *, ...);
int bionic_sscanf(const char *, const char *, ...);
int bionic_swscanf(const wchar_t *, const wchar_t *, ...);
int bionic___snprintf_chk(char *, size_t, int, size_t, const char *, ...);
int bionic_asprintf(char **, const char *, ...);
int bionic_swprintf(wchar_t *, size_t, const wchar_t *, ...);
int bionic_fprintf(FILE *, const char *, ...);
int bionic_fscanf(FILE *, const char *, ...);
wint_t bionic_fputwc(wchar_t, FILE *);
wint_t bionic_fgetwc(FILE *);
FILE *bionic_fdopen(int, const char *);
double bionic_atof(const char *);
struct lconv *bionic_localeconv(void);
char *bionic_nl_langinfo(int);
int bionic_strcasecmp(const char *, const char *);
char *bionic_strcasestr(const char *, const char *);
int bionic_tolower(int);
int bionic_toupper(int);
char *bionic_strptime(const char *, const char *, struct tm *);
wint_t bionic_btowc(int);
int bionic_wctob(wint_t);
char *bionic___gnu_strerror_r(int, char *, size_t);
int bionic_sigpause(int);

static void in_host_locale(const char *name)
{
	if (!setlocale(LC_ALL, name))
		fprintf(stderr, "no host locale %s\n", name);
	char text[32], *allocated;
	wchar_t wide[8];
	double value;
	CHECK(bionic_snprintf(text, sizeof(text), "%.2f %ls", 1.25, L"\u20ac") == 8 && !strcmp(text, "1.25 \u20ac"));
	CHECK(bionic___snprintf_chk(text, sizeof(text), 0, sizeof(text), "%g", 0.5) == 3 && !strcmp(text, "0.5"));
	CHECK(bionic___snprintf_chk(text, sizeof(text), 0, sizeof(text), "%%p%p%d", NULL, 7) == 6 && !strcmp(text, "%p0x07"));
	CHECK(bionic_snprintf(text, sizeof(text), "%ld%%%5.2s|%lc%C", 7L, "abc", L'\u20ac', L'\u20ac') == 14 && !strcmp(text, "7%   ab|\u20ac\u20ac"));
	CHECK(bionic_snprintf(text, sizeof(text), "%'d", 1234567) == 7 && !strcmp(text, "1234567"));
	errno = ENOENT;
	CHECK(bionic_snprintf(text, sizeof(text), "%m") > 0 && !strcmp(text, "No such file or directory"));
	CHECK(bionic_asprintf(&allocated, "%.1f", -2.5) == 4 && !strcmp(allocated, "-2.5"));
	free(allocated);
	CHECK(bionic_swprintf(wide, 8, L"%.1f", 1.5) == 3 && !wcscmp(wide, L"1.5"));
	CHECK(bionic_sscanf("3.75", "%lf", &value) == 1 && value == 3.75 && bionic_atof("3.75") == 3.75);
	CHECK(!strcmp(bionic_localeconv()->decimal_point, ".") && !strcmp(bionic_nl_langinfo(51), "."));
	CHECK(!bionic_strcasecmp("TITLE", "title") && bionic_tolower('I') == 'i' && bionic_toupper('i') == 'I');
	CHECK(bionic_tolower(EOF) == EOF && bionic_toupper(0xe9) == 0xe9 && bionic_strcasestr("A TITLE", "title"));
	struct tm tm = { 0 };
	CHECK(bionic_strptime("May 5", "%b %d", &tm) && tm.tm_mon == 4 && tm.tm_mday == 5);
	CHECK(bionic_btowc('a') == L'a' && bionic_btowc(0xe9) == WEOF && bionic_wctob(L'a') == 'a' && bionic_wctob(0xe9) == EOF);

	FILE *f = tmpfile();
	CHECK(f && bionic_fprintf(f, "%.1f", 1.5) == 3);
	rewind(f);
	CHECK(bionic_fscanf(f, "%lf", &value) == 1 && value == 1.5);
	fclose(f);
	CHECK((f = tmpfile()) && bionic_fputwc(L'\u20ac', f) == L'\u20ac' && ftell(f) == 3);
	rewind(f);
	CHECK(bionic_fgetwc(f) == L'\u20ac');
	fclose(f);

	const char *before = setlocale(LC_ALL, NULL);
	char saved[512];
	snprintf(saved, sizeof(saved), "%s", before);
	CHECK(bionic_setlocale(LC_ALL, "C") && bionic_setlocale(LC_ALL, "") && !strcmp(setlocale(LC_ALL, NULL), saved));
	setlocale(LC_ALL, "C");
}

static void scan(void)
{
	float value = 0;
	char text[8] = "", next = 0;
	wchar_t wide = 0;
	int number = -1;
	CHECK(bionic_sscanf("1.5s!", "%as%c", &value, text) == 2 && value == 1.5f && text[0] == '!');
	value = 0;
	CHECK(bionic_swscanf(L"1.5s!", L"%as%lc", &value, &wide) == 2 && value == 1.5f && wide == L'!');
	CHECK(bionic_sscanf("-0b", "%i%c", &number, &next) == 2 && number == 0 && next == 'b');
}

static void host_locale(void)
{
	in_host_locale("C");
	in_host_locale("de_DE.UTF-8");
	in_host_locale("tr_TR.UTF-8");
}

char *bionic___fgets_chk(char *, int, FILE *, size_t);
size_t bionic_fread(void *, size_t, size_t, FILE *);
ssize_t bionic_getline(char **, size_t *, FILE *);
int bionic_fgetc(FILE *);
int bionic_feof(FILE *);

struct mntent *bionic_getmntent(FILE *);
struct mntent *bionic_getmntent_r(FILE *, struct mntent *, char *, int);

static void mount_table(void)
{
	char text[] = "# comment\nnone /a\\040b tmpfs rw,nodev 0 1\nshort line\n/dev/x / ext4 ro 0 0", buffer[64];
	FILE *f = fmemopen(text, sizeof(text) - 1, "r");
	struct mntent entry;
	CHECK(f && bionic_getmntent_r(f, &entry, buffer, sizeof(buffer)) == &entry);
	CHECK(!strcmp(entry.mnt_fsname, "none") && !strcmp(entry.mnt_dir, "/a\\040b") && !strcmp(entry.mnt_type, "tmpfs"));
	CHECK(!strcmp(entry.mnt_opts, "rw,nodev") && entry.mnt_freq == 0 && entry.mnt_passno == 1);
	struct mntent *next = bionic_getmntent(f);
	CHECK(next && !strcmp(next->mnt_fsname, "/dev/x") && !strcmp(next->mnt_opts, "ro"));
	CHECK(!bionic_getmntent(f));
	fclose(f);
}

static void end_of_file(void)
{
	char path[] = "/tmp/libc_abi.XXXXXX", text[8] = "", *line = NULL;
	size_t size = 0;
	int fd = mkstemp(path);
	FILE *f = fopen(path, "r");
	CHECK(fd >= 0 && f);
	CHECK(bionic_fgetc(f) == EOF && bionic_feof(f));
	CHECK(bionic_fread(text, 0, 1, f) == 0 && bionic_feof(f));
	CHECK(write(fd, "a", 1) == 1 && bionic_fgetc(f) == 'a' && bionic_fgetc(f) == EOF);
	CHECK(write(fd, "b", 1) == 1 && bionic_fread(text, 1, 1, f) == 1 && *text == 'b' && bionic_fread(text, 1, 1, f) == 0);
	CHECK(write(fd, "c", 1) == 1 && bionic___fgets_chk(text, sizeof(text), f, sizeof(text)) && !strcmp(text, "c"));
	CHECK(write(fd, "d", 1) == 1 && bionic_getline(&line, &size, f) == 1 && *line == 'd' && bionic_feof(f));
	free(line);
	fclose(f);
	close(fd);
	unlink(path);
}

int bionic_close_range(unsigned, unsigned, int);
int bionic_ptsname_r(int, char *, size_t);
#if defined(__GLIBC__) && defined(__LP64__)
struct guest_mallinfo {
	size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost;
};
struct guest_mallinfo bionic_mallinfo(void);
#endif

static void on_signal(int sig)
{
	(void)sig;
}

static void contracts(void)
{
	char text[32] = "";
	CHECK(bionic___gnu_strerror_r(0, text, sizeof(text)) == text && !strcmp(text, "Success"));
	struct statfs fs;
	CHECK(!bionic_statfs("/proc", (struct guest_statfs *)&fs) && !(fs.f_flags & 0x20));
	int fd = open("/dev/null", O_RDONLY);
	FILE *f = bionic_fdopen(fd, "re");
	CHECK(f && fcntl(fd, F_GETFD) == FD_CLOEXEC);
	fclose(f);

	CHECK(bionic_close_range(2, 1, 0) == -1 && (errno == EINVAL || errno == ENOSYS));
	fd = fcntl(STDERR_FILENO, F_DUPFD, 1000);
	CHECK(!bionic_close_range(fd, ~0U, 0) || errno == ENOSYS);
	errno = 0;
	CHECK(bionic_ptsname_r(0, NULL, 0) == EINVAL && errno == EINVAL);

	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	CHECK(!sigprocmask(SIG_BLOCK, &set, NULL) && signal(SIGUSR1, on_signal) != SIG_ERR && !raise(SIGUSR1));
	CHECK(bionic_sigpause(SIGUSR1) == -1 && errno == EINTR);
	CHECK(bionic_sigpause(0) == -1 && errno == EINVAL);
	CHECK(!sigprocmask(SIG_UNBLOCK, &set, NULL));

#if defined(__GLIBC__) && defined(__LP64__)
	struct guest_mallinfo info = bionic_mallinfo();
	CHECK(info.arena == info.uordblks + info.fordblks && info.keepcost <= info.fordblks);
#endif
}

/* Libraries for API levels below 23 use entries of __sF as the standard streams. */

static void old_streams(void)
{
	extern const unsigned char bionic___sF[][sizeof(void *) == 8 ? 152 : 84];
	int bionic_fclose(FILE *), bionic_fflush_unlocked(FILE *), bionic_ferror_unlocked(FILE *), bionic_fileno_unlocked(FILE *);
	long bionic_ftell(FILE *);
	off_t bionic_ftello(FILE *);
	void bionic_rewind(FILE *), bionic_setlinebuf(FILE *);
	FILE *bionic_freopen(const char *, const char *, FILE *);
	size_t bionic_fread(void *, size_t, size_t, FILE *), bionic_fwrite(const void *, size_t, size_t, FILE *);
	size_t bionic___fread_chk(void *, size_t, size_t, FILE *, size_t), bionic___fwrite_chk(const void *, size_t, size_t, FILE *, size_t);
	FILE *in = (FILE *)bionic___sF[0], *out = (FILE *)bionic___sF[1];

	fflush(stdout);
	pid_t child = fork();
	if (!child) {
		char path[] = "/tmp/old_streamsXXXXXX", buffer[8] = { 0 };
		int fd = mkstemp(path);
		failures = 0;
		CHECK(fd >= 0 && bionic_freopen(path, "w", out));
		bionic_setlinebuf(out);
		CHECK(bionic___fwrite_chk("abcd", 1, 4, out, 5) == 4 && bionic_ftell(out) == 4 && bionic_ftello(out) == 4);
		CHECK(bionic_fflush_unlocked(out) == 0 && bionic_ferror_unlocked(out) == 0 && bionic_fileno_unlocked(out) == fileno(stdout));
		bionic_rewind(out);
		CHECK(bionic_fwrite("x", 1, 1, out) == 1 && bionic_fclose(out) == 0);
		CHECK(bionic_freopen(path, "r", in) && bionic___fread_chk(buffer, 1, 4, in, sizeof(buffer)) == 4 && !strcmp(buffer, "xbcd"));
		CHECK(bionic_fclose(in) == 0);
		unlink(path);
		_exit(failures != 0);
	}
	int status = -1;
	CHECK(waitpid(child, &status, 0) == child && status == 0);
}

/* functions whose host version has other arguments or types */

int bionic_pthread_attr_init(void *attr), bionic_pthread_attr_destroy(void *attr), bionic_pthread_attr_setstacksize(void *attr, size_t size);
int bionic_timer_create(clockid_t clock, struct sigevent *event, timer_t *timer);
int bionic_openpty(int *controller, int *terminal, char *name, const void *attributes, const void *size);
pid_t bionic_forkpty(int *controller, char *name, const void *attributes, const void *size);
int bionic_tgkill(int tgid, int tid, int sig);
void bionic___assert(const char *file, int line, const char *expression);

static size_t timer_stack;
static sem_t timer_done;

static void timer_thread(union sigval value)
{
	pthread_attr_t attr;
	if (value.sival_int == 7 && !pthread_getattr_np(pthread_self(), &attr)) {
		pthread_attr_getstacksize(&attr, &timer_stack);
		pthread_attr_destroy(&attr);
	}
	sem_post(&timer_done);
}

static void host_arguments(void)
{
	// __assert must print its arguments and abort
	int output[2];
	char text[128] = { 0 };
	CHECK(pipe(output) == 0);
	fflush(stdout);
	pid_t child = fork();
	if (!child) {
		dup2(output[1], 2);
		bionic___assert("file.c", 42, "a == b");
		_exit(0);
	}
	close(output[1]);
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
	CHECK(read(output[0], text, sizeof(text) - 1) > 0 && strstr(text, "file.c:42") && strstr(text, "a == b"));
	close(output[0]);

	// the stack size of the guest attributes must reach the thread of the timer
#ifndef __SANITIZE_THREAD__ // it cannot follow the thread of the host timer
	long attr[16];
	struct sigevent event = { .sigev_notify = SIGEV_THREAD, .sigev_value.sival_int = 7 };
	event.sigev_notify_function = timer_thread;
	event.sigev_notify_attributes = (void *)attr;
	timer_t timer;
	const size_t stack = 64 << 20; // larger than the stacks that the host keeps for new threads
	sem_init(&timer_done, 0, 0);
	CHECK(bionic_pthread_attr_init(attr) == 0 && bionic_pthread_attr_setstacksize(attr, stack) == 0);
	int created = bionic_timer_create(CLOCK_MONOTONIC, &event, &timer);
	CHECK(created == 0);
	if (!created) {
		struct itimerspec soon = { .it_value.tv_nsec = 1000000 };
		struct timespec limit;
		clock_gettime(CLOCK_REALTIME, &limit);
		limit.tv_sec += 10;
		CHECK(timer_settime(timer, 0, &soon, NULL) == 0 && sem_timedwait(&timer_done, &limit) == 0);
		CHECK(timer_stack > stack / 2);
		timer_delete(timer);
	}
	bionic_pthread_attr_destroy(attr);
#endif

	struct guest_termios set = { 0 }, get;
	int controller, terminal;
	if (bionic_openpty(&controller, &terminal, NULL, NULL, NULL)) {
		printf("skip openpty: %s\n", strerror(errno));
	} else {
		CHECK(bionic_tcgetattr(terminal, &set) == 0);
		close(controller);
		close(terminal);
		set.lflag ^= 8; // ECHO
		CHECK(bionic_openpty(&controller, &terminal, NULL, &set, NULL) == 0);
		CHECK(bionic_tcgetattr(terminal, &get) == 0 && !memcmp(&set, &get, sizeof(set)));
		close(controller);
		close(terminal);
		child = bionic_forkpty(&controller, NULL, &set, NULL);
		if (!child)
			_exit(bionic_tcgetattr(0, &get) || memcmp(&set, &get, sizeof(set)) || getsid(0) != getpid() ? 1 : 9);
		CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 9);
		close(controller);
	}

	// the thread signal of libbacktrace
	calls = 0;
	struct guest_sigaction action = { .handler = handler };
	CHECK(bionic_sigaction(33, &action, NULL) == 0);
	CHECK(bionic_tgkill(getpid(), syscall(SYS_gettid), 33) == 0);
	usleep(1); // TSan delivers the signal in the next blocking call
	CHECK(calls == 1);
	signal(SIGRTMIN, SIG_DFL);
}

/* functions of the NDK without a host function */

const char *bionic___gnu_basename(const char *path);
const char *bionic_getprogname(void);
int bionic_at_quick_exit(void (*function)(void));
int bionic_fdprintf(int fd, const char *format, ...);
extern int bionic___isthreaded;
int bionic___system_property_foreach(void (*callback)(const void *info, void *cookie), void *cookie);
const void *bionic___system_property_find_nth(unsigned int n);
const void *bionic___system_property_find(const char *name);
int bionic___system_property_read(const void *info, char *name, char *value);
uint32_t bionic___system_property_serial(const void *info);
bool bionic___system_property_wait(const void *info, uint32_t old_serial, uint32_t *new_serial, const struct timespec *timeout);
FILE *bionic_funopen(const void *cookie, int (*read)(void *, char *, int), int (*write)(void *, const char *, int),
                     long (*seek)(void *, long, int), int (*close)(void *));
FILE *bionic_funopen64(const void *cookie, int (*read)(void *, char *, int), int (*write)(void *, const char *, int),
                       int64_t (*seek)(void *, int64_t, int), int (*close)(void *));

static struct { long position; int64_t position64; int whence, closed; char text[8]; } memory;

static int memory_read(void *cookie, char *buffer, int size)
{
	CHECK(cookie == &memory);
	memset(buffer, 'r', size);
	return size;
}

static int memory_write(void *cookie, const char *buffer, int size)
{
	CHECK(cookie == &memory && size < (int)sizeof(memory.text));
	memcpy(memory.text, buffer, size);
	return size;
}

static int failing_write(void *cookie, const char *buffer, int size)
{
	errno = EIO;
	return -1;
}

static long memory_seek(void *cookie, long offset, int whence)
{
	CHECK(cookie == &memory);
	memory.whence = whence;
	return memory.position = offset;
}

static int64_t memory_seek64(void *cookie, int64_t offset, int whence)
{
	CHECK(cookie == &memory);
	memory.whence = whence;
	return memory.position64 = offset;
}

static int memory_close(void *cookie)
{
	CHECK(cookie == &memory);
	memory.closed++;
	return 0;
}

static void count_property(const void *info, void *cookie)
{
	++*(unsigned *)cookie;
}

struct property { _Atomic uint32_t serial; char value[92]; char name[16]; };

static void *update_property(void *argument)
{
	struct property *property = argument;
	usleep(20000);
	strcpy(property->value, "second");
	atomic_store(&property->serial, 6u << 24 | 2);
	syscall(SYS_futex, &property->serial, FUTEX_WAKE, INT_MAX, NULL, NULL, 0);
	return NULL;
}

static void properties(void)
{
	static struct property property = { 5u << 24, "first", "name" };
	char name[32], value[92];
	uint32_t serial = bionic___system_property_serial(&property);
	CHECK(serial == 5u << 24 && bionic___system_property_read(&property, name, value) == 5);
	CHECK(!strcmp(name, "name") && !strcmp(value, "first"));

	pthread_t thread;
	CHECK(pthread_create(&thread, NULL, update_property, &property) == 0);
	CHECK(bionic___system_property_wait(&property, serial, &serial, NULL) && serial == (6u << 24 | 2));
	CHECK(bionic___system_property_read(&property, NULL, value) == 6 && !strcmp(value, "second"));
	pthread_join(thread, NULL);

	const void *sdk = bionic___system_property_find("ro.build.version.sdk");
	CHECK(sdk && bionic___system_property_serial(sdk) == 2u << 24);

	char path[PATH_MAX] = "", *zone = realpath("/etc/localtime", path) ? strstr(path, "/zoneinfo/") : NULL;
	const void *timezone_name = bionic___system_property_find("persist.sys.timezone");
	CHECK(timezone_name && bionic___system_property_read(timezone_name, NULL, value) > 0);
	CHECK(!strcmp(value, zone ? zone + strlen("/zoneinfo/") : "GMT"));
}

static void exit_quickly(void)
{
	_exit(7);
}

static void ndk(void)
{
	CHECK(!strcmp(bionic___gnu_basename("/a/b"), "b") && !*bionic___gnu_basename("/a/") && !strcmp(bionic___gnu_basename("c"), "c"));
	CHECK(bionic___isthreaded);

	char *const short_name = program_invocation_short_name;
	static char path[] = "/usr/bin/muppet"; // libbsd keeps the pointer
	program_invocation_short_name = path;
	CHECK(!strcmp(bionic_getprogname(), "muppet"));
	static char empty[] = "";
	program_invocation_short_name = empty;
	CHECK(!strcmp(bionic_getprogname(), "<unknown>"));
	program_invocation_short_name = short_name;

	FILE *f = bionic_funopen(&memory, memory_read, memory_write, memory_seek, memory_close);
	CHECK(f && fseek(f, 0x1234000, SEEK_SET) == 0 && memory.position == 0x1234000 && memory.whence == SEEK_SET);
	CHECK(fgetc(f) == 'r' && fclose(f) == 0 && memory.closed == 1);
#ifdef __GLIBC__
	if (sizeof(long) == 4) {
		f = bionic_funopen(&memory, memory_read, NULL, memory_seek, NULL);
		CHECK(fseeko64(f, 0x123456000, SEEK_SET) == -1 && errno == EOVERFLOW);
		fclose(f);
	}
	f = bionic_funopen64(&memory, memory_read, NULL, memory_seek64, memory_close);
	CHECK(f && fseeko64(f, 0x123456000, SEEK_SET) == 0 && memory.position64 == 0x123456000);
	CHECK(fputc('w', f) == EOF && fclose(f) == 0 && memory.closed == 2);
#endif
	f = bionic_funopen(&memory, NULL, memory_write, NULL, NULL);
	CHECK(f && fputs("text", f) >= 0 && fflush(f) == 0 && !strcmp(memory.text, "text"));
	CHECK(fseek(f, 0, SEEK_SET) == -1 && errno == ESPIPE && fclose(f) == 0);
	f = bionic_funopen(&memory, NULL, failing_write, NULL, NULL);
	CHECK(f && fputc('w', f) == 'w' && fflush(f) == EOF && ferror(f));
	fclose(f);
	errno = 0;
	CHECK(!bionic_funopen(&memory, NULL, NULL, memory_seek, NULL) && errno == EINVAL);

#ifdef __GLIBC__
	void bionic___fseterr(FILE *);
	size_t bionic___freadahead(FILE *);
	char text[] = "abcd";
	f = fmemopen(text, 4, "r");
	CHECK(!ferror(f) && bionic___freadahead(f) == 0 && fgetc(f) == 'a' && bionic___freadahead(f) == 3);
	ungetc('x', f);
	CHECK(bionic___freadahead(f) == 4);
	bionic___fseterr(f);
	CHECK(ferror(f));
	clearerr(f);
	CHECK(!ferror(f));
	fclose(f);
#endif

	int fds[2];
	char buffer[8] = { 0 };
	CHECK(pipe(fds) == 0 && bionic_fdprintf(fds[1], "%d", 42) == 2 && read(fds[0], buffer, sizeof(buffer)) == 2 && !strcmp(buffer, "42"));
	close(fds[0]);
	close(fds[1]);

	unsigned count = 0;
	bionic___system_property_foreach(count_property, &count);
	CHECK(count && bionic___system_property_find_nth(count - 1) && !bionic___system_property_find_nth(count));
	uint32_t serial = 1;
	CHECK(!bionic___system_property_wait(NULL, 0, &serial, &(struct timespec){ .tv_nsec = 1000000 }) && serial == 1);

#ifdef __arm__
	int bionic___atomic_cmpxchg(int, int, volatile int *);
	int bionic___atomic_swap(int, volatile int *);
	int bionic___atomic_inc(volatile int *);
	int bionic___atomic_dec(volatile int *);
	volatile int value = 1;
	CHECK(bionic___atomic_cmpxchg(2, 3, &value) != 0 && value == 1);
	CHECK(bionic___atomic_cmpxchg(1, 3, &value) == 0 && value == 3);
	CHECK(bionic___atomic_swap(5, &value) == 3 && bionic___atomic_inc(&value) == 5 && bionic___atomic_dec(&value) == 6 && value == 5);
#endif

	pid_t child = fork();
	if (!child) {
		bionic_at_quick_exit(exit_quickly);
		quick_exit(0);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 7);
}

static void time_and_text(void)
{
	char *bionic_nl_langinfo(int);
	char *bionic_strerror(int);
	char *bionic_strptime(const char *, const char *, struct tm *);
	size_t bionic_strftime(char *, size_t, const char *, const struct tm *);
	struct tm *bionic_localtime_r(const time_t *, struct tm *);
	time_t bionic_mktime(struct tm *);

	CHECK(!strcmp(bionic_strerror(134), "Unknown error 134") && !strcmp(bionic_strerror(EAGAIN), "Try again"));
	CHECK(!strcmp(bionic_nl_langinfo(2), "%F %T %z") && !strcmp(bionic_nl_langinfo(54), "^[nN]") && !*bionic_nl_langinfo(55));
	char text[64];
	CHECK(bionic_regerror(1, NULL, text, 8) == 26 && !strcmp(text, "regexec"));

	const char *old = getenv("TZ");
	char *saved = old ? strdup(old) : NULL;
	setenv("TZ", "AAA0", 1);
	tzset();
	setenv("TZ", "PST8PDT,M3.2.0,M11.1.0", 1);
	time_t time = 1475619727;
	struct tm tm;
	CHECK(bionic_localtime_r(&time, &tm) && tm.tm_hour == 15);

	tm = (struct tm){ .tm_isdst = 0 };
	CHECK(bionic_strftime(text, sizeof(text), "<%Z>", &tm) == 5 && !strcmp(text, "<PST>"));
	tm.tm_isdst = 2;
	CHECK(bionic_strftime(text, sizeof(text), "<%Z>", &tm) == 5 && !strcmp(text, "<PDT>"));
	tm.tm_isdst = -1;
	CHECK(bionic_strftime(text, sizeof(text), "<%Z>", &tm) == 2);
	setenv("TZ", "UTC0", 1);
	tzset();
	tm.tm_isdst = 1;
	CHECK(bionic_strftime(text, sizeof(text), "<%Z>", &tm) == 2);

	errno = 0;
	tm = (struct tm){ .tm_year = 116, .tm_mday = 40 };
	CHECK(bionic_mktime(&tm) == 1454976000 && tm.tm_mon == 1 && tm.tm_mday == 9 && errno == 0);
	tm = (struct tm){ .tm_year = INT_MAX, .tm_mday = 10 };
	CHECK(bionic_mktime(&tm) == -1 && errno == EOVERFLOW);
	if (saved)
		setenv("TZ", saved, 1);
	else
		unsetenv("TZ");
	free(saved);
	tzset();

	memset(&tm, 0, sizeof(tm));
	const char *end = bionic_strptime("2016-10-04 12:05 am +0530x", "%F %I:%M %P %z", &tm);
	CHECK(end && *end == 'x' && tm.tm_hour == 0 && tm.tm_min == 5 && tm.tm_mday == 4 && tm.tm_gmtoff == 19800);
	CHECK(!bionic_strptime("12:05 xm", "%I:%M %p", &tm));
}

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
struct block {
	void *address;
	size_t size;
	int count;
};

#define BLOCKS 440

static void count_block(uintptr_t base, size_t size, void *arg)
{
	struct block *blocks = arg;
	for (int i = 0; i < BLOCKS; i++)
		blocks[i].count += blocks[i].address == (void *)base && size >= blocks[i].size;
}

static void *iterate_heap(void *arg)
{
	static const size_t sizes[] = { 8, 16, 60, 100, 500, 3000, 20000, 65536, 131072, 600000, 2097152 };
	static struct block blocks[BLOCKS];
	for (int i = 0; i < BLOCKS; i++) {
		size_t size = sizes[i / 40];
		// a hole between the blocks
		void *hole = malloc(size);
		blocks[i] = (struct block){ i % 5 ? malloc(size) : memalign(64 << i % 8, size), size, 0 };
		free(hole);
	}
	bionic_malloc_disable();
	int result = bionic_malloc_iterate(0, UINTPTR_MAX, count_block, blocks);
	bionic_malloc_enable();
	CHECK(!result);
	for (int i = 0; i < BLOCKS; i++) {
		CHECK(blocks[i].count == 1);
		free(blocks[i].address);
	}
	return NULL;
}

static void heap_iteration(void)
{
	pthread_t thread;
	iterate_heap(NULL);
	CHECK(!pthread_create(&thread, NULL, iterate_heap, NULL) && !pthread_join(thread, NULL));
}
#endif

int bionic_open(const char *, int, ...);
int bionic_fcntl(int, int, ...);
int bionic_dup(int);
int bionic_pipe(int *);
int bionic_socket(int, int, int);
FILE *bionic_fopen(const char *, const char *);
DIR *bionic_opendir(const char *);
int bionic_getifaddrs(struct ifaddrs **);

#define REFUSED(call) (errno = 0, (call) && errno == EMFILE)

static void fill_descriptors(void)
{
	struct ifaddrs *list;
	struct rlimit limit;
	int fd, last = -1, fds[2];
	CHECK(!getrlimit(RLIMIT_NOFILE, &limit));
	limit.rlim_cur = 200;
	CHECK(!setrlimit(RLIMIT_NOFILE, &limit));
	while ((fd = bionic_open("/dev/null", O_RDONLY)) >= 0)
		last = fd;
	CHECK(errno == EMFILE && last == 199);
	CHECK(REFUSED(bionic_open("/dev/null", O_RDONLY) == -1));
	CHECK(REFUSED(bionic_dup(0) == -1));
	CHECK(REFUSED(bionic_fcntl(0, F_DUPFD, 0) == -1));
	CHECK(REFUSED(bionic_socket(AF_UNIX, SOCK_STREAM, 0) == -1));
	CHECK(REFUSED(!bionic_fopen("/dev/null", "r")));
	CHECK(REFUSED(!bionic_opendir("/")));
	CHECK(REFUSED(bionic_getifaddrs(&list) == -1));
	close(100);
	CHECK(REFUSED(bionic_pipe(fds) == -1));
	CHECK(REFUSED(bionic_fcntl(0, F_DUPFD, 101) == -1));
	CHECK(bionic_fcntl(0, F_DUPFD, 200) == -1 && errno == EINVAL);
	CHECK(bionic_open("/dev/null", O_RDONLY) == 100);
}

/* The kernel of the TV stops a process that gets EMFILE, so a child process has the full table. */
static void full_descriptor_table(void)
{
	int status;
	fflush(NULL);
	pid_t pid = fork();
	if (!pid) {
		failures = 0;
		fill_descriptors();
		_exit(failures != 0);
	}
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
}

int main(int argc, char **argv)
{
	static const struct {
		const char *name;
		void (*run)(void);
	} tests[] = {
		{ "netdb", netdb },
		{ "signals", signals },
		{ "signal_chain", signal_chain },
		{ "layouts", layouts },
		{ "strings", strings },
		{ "multibyte", multibyte },
		{ "fortify", fortify },
		{ "files", files },
		{ "system_calls", system_calls },
		{ "descriptor_owners", descriptor_owners },
		{ "full_descriptor_table", full_descriptor_table },
#if defined(__arm__) || defined(__x86_64__)
		{ "jumps", jumps },
#endif
		{ "math", math },
		{ "walks", walks },
		{ "spawn", spawn },
		{ "host_locale", host_locale },
		{ "scan", scan },
		{ "contracts", contracts },
		{ "end_of_file", end_of_file },
		{ "mount_table", mount_table },
		{ "fork_handlers", fork_handlers },
		{ "old_streams", old_streams },
		{ "host_arguments", host_arguments },
		{ "ndk", ndk },
		{ "properties", properties },
		{ "time_and_text", time_and_text },
		{ "arguments", arguments },
		{ "resolver", resolver },
		{ "system_call", system_call },
#ifndef __LP64__
		{ "private_names", private_names },
#endif
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
		{ "heap_iteration", heap_iteration },
#endif
	};
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		if (argc > 1 && strcmp(argv[1], tests[i].name))
			continue;
		int before = failures;
		tests[i].run();
		printf("%s %s\n", failures == before ? "ok" : "FAIL", tests[i].name);
	}
	return failures != 0;
}
