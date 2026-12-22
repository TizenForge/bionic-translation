#include <dlfcn.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timex.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libc-stdio.h"

#define PROP_NAME_MAX  32
#define PROP_VALUE_MAX 92

// The layout of Android 12. The high byte of the serial number is the length of the value.
struct prop_info {
	_Atomic uint32_t serial;
	char value[PROP_VALUE_MAX];
	char name[];
};

static struct prop_info codename = { (sizeof("REL") - 1) << 24, "REL", "ro.build.version.codename" };
static struct prop_info release = { (sizeof("12") - 1) << 24, "12", "ro.build.version.release" };
static struct prop_info sdk = { (sizeof("31") - 1) << 24, "31", "ro.build.version.sdk" };
static struct prop_info timezone_name = { (sizeof("GMT") - 1) << 24, "GMT", "persist.sys.timezone" };
static struct prop_info *const props[] = { &codename, &release, &sdk, &timezone_name };

// ICU finds the local time zone only with this property.
__attribute__((constructor)) static void set_timezone_name(void)
{
	char path[PATH_MAX];
	const char *name = realpath("/etc/localtime", path) ? strstr(path, "/zoneinfo/") : NULL;
	if (!name || strlen(name += strlen("/zoneinfo/")) >= PROP_VALUE_MAX)
		return;
	strcpy(timezone_name.value, name);
	timezone_name.serial = strlen(name) << 24;
}

// The first process of Android writes this area, and its children only read it.
enum { AREA_SIZE = 128 * 1024 };
static struct area {
	_Atomic uint32_t serial;
	_Atomic uint32_t used;
	char data[];
} no_area, *area = &no_area;

// As in bionic, this flag shows that the value is after the name, and that only the callback gives it.
#define LONG_VALUE (1 << 16)
static const char long_value_error[] = "Must use __system_property_read_callback() to read";

static const char *long_value(const struct prop_info *info)
{
	return info->name + strlen(info->name) + 1;
}

static const struct prop_info *first_property(void)
{
	return props[0];
}

static size_t property_size(size_t name_length, size_t value_length)
{
	return (name_length + 1 + (value_length ? value_length + 1 : 0) + sizeof(uint32_t) - 1) & -sizeof(uint32_t);
}

static const struct prop_info *next_property(const struct prop_info *info)
{
	const char *next = area->data;
	for (size_t i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
		if (info == props[i] && i + 1 < sizeof(props) / sizeof(props[0]))
			return props[i + 1];
		if (info == props[i])
			info = NULL;
	}
	if (info)
		next = info->name + property_size(strlen(info->name), atomic_load(&info->serial) & LONG_VALUE ? strlen(long_value(info)) : 0);
	return next < area->data + atomic_load_explicit(&area->used, memory_order_acquire) ? (const struct prop_info *)next : NULL;
}

const struct prop_info *bionic___system_property_find(const char *name)
{
	const struct prop_info *info = first_property();
	while (info && strcmp(info->name, name))
		info = next_property(info);
	return info;
}

int bionic___system_property_area_init(void)
{
	struct area *new_area = mmap(NULL, AREA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (new_area == MAP_FAILED)
		return -1;
	area = new_area;
	return 0;
}

int bionic___system_properties_init(void)
{
	return area == &no_area ? -1 : mprotect(area, AREA_SIZE, PROT_READ);
}

static void wake(_Atomic uint32_t *serial)
{
	syscall(SYS_futex, serial, FUTEX_WAKE, INT_MAX, NULL, NULL, 0);
}

int bionic___system_property_add(const char *name, unsigned int name_length, const char *value, unsigned int value_length)
{
	bool is_long = value_length >= PROP_VALUE_MAX;
	if (!name_length || name_length > AREA_SIZE || value_length > AREA_SIZE || (is_long && strncmp(name, "ro.", strlen("ro."))))
		return -1;
	size_t size = sizeof(struct prop_info) + property_size(name_length, is_long ? value_length : 0);
	if (area == &no_area || size > AREA_SIZE - sizeof(*area) - area->used)
		return -1;
	struct prop_info *info = (struct prop_info *)(area->data + area->used);
	memcpy(info->name, name, name_length);
	info->name[name_length] = 0;
	if (is_long) {
		memcpy(info->name + name_length + 1, value, value_length);
		info->name[name_length + 1 + value_length] = 0;
		value = long_value_error;
		value_length = strlen(long_value_error);
	}
	memcpy(info->value, value, value_length);
	info->value[value_length] = 0;
	atomic_store_explicit(&info->serial, value_length << 24 | (is_long ? LONG_VALUE : 0), memory_order_relaxed);
	atomic_fetch_add_explicit(&area->used, size, memory_order_release);
	atomic_fetch_add(&area->serial, 1);
	wake(&area->serial);
	return 0;
}

int bionic___system_property_update(struct prop_info *info, const char *value, unsigned int length)
{
	if (length >= PROP_VALUE_MAX || area == &no_area)
		return -1;
	uint32_t serial = atomic_load(&info->serial);
	// An odd serial number tells the readers that the value changes.
	atomic_store_explicit(&info->serial, serial | 1, memory_order_relaxed);
	atomic_thread_fence(memory_order_release);
	memcpy(info->value, value, length);
	info->value[length] = 0;
	atomic_store_explicit(&info->serial, length << 24 | (((serial | 1) + 1) & 0xffffff), memory_order_release);
	wake(&info->serial);
	atomic_fetch_add(&area->serial, 1);
	wake(&area->serial);
	return 0;
}

int bionic___system_property_read(const struct prop_info *prop_info, char *name, char *value)
{
	uint32_t serial;
	do {
		while ((serial = atomic_load_explicit(&prop_info->serial, memory_order_acquire)) & 1)
			syscall(SYS_futex, &prop_info->serial, FUTEX_WAIT, serial, NULL, NULL, 0);
		memcpy(value, prop_info->value, (serial >> 24) + 1);
		atomic_thread_fence(memory_order_acquire);
	} while (serial != atomic_load_explicit(&prop_info->serial, memory_order_relaxed));
	if (name)
		snprintf(name, PROP_NAME_MAX, "%s", prop_info->name);
	return serial >> 24;
}

void bionic___system_property_read_callback(const struct prop_info *prop_info, void (*callback)(void *cookie, const char *name, const char *value, uint32_t serial), void *cookie)
{
	char value[PROP_VALUE_MAX];
	uint32_t length = bionic___system_property_read(prop_info, NULL, value);
	bool is_long = atomic_load(&prop_info->serial) & LONG_VALUE;
	callback(cookie, prop_info->name, is_long ? long_value(prop_info) : value, length << 24 | (atomic_load(&prop_info->serial) & 0xffffff));
}

int bionic___system_property_get(const char *name, char *value)
{
	const struct prop_info *prop_info = bionic___system_property_find(name);

	if (prop_info)
		return bionic___system_property_read(prop_info, NULL, value);
	*value = 0;
	return 0;
}

int bionic___system_property_foreach(void (*callback)(const struct prop_info *prop_info, void *cookie), void *cookie)
{
	for (const struct prop_info *info = first_property(); info; info = next_property(info))
		callback(info, cookie);
	return 0;
}

const struct prop_info *bionic___system_property_find_nth(unsigned int n)
{
	const struct prop_info *info = first_property();
	while (info && n--)
		info = next_property(info);
	return info;
}

uint32_t bionic___system_property_serial(const struct prop_info *prop_info)
{
	return atomic_load(&prop_info->serial);
}

uint32_t bionic___system_property_area_serial(void)
{
	return atomic_load(&area->serial);
}

#define PROP_MSG_SETPROP2 0x00020001

int bionic___system_property_set(const char *name, const char *value)
{
	if (!name)
		return -1;
	if (!value)
		value = "";
	uint32_t command = PROP_MSG_SETPROP2, name_length = strlen(name), value_length = strlen(value);
	if (value_length >= PROP_VALUE_MAX && strncmp(name, "ro.", strlen("ro.")))
		return -1;
	const struct sockaddr_un address = { AF_UNIX, "/dev/socket/property_service" };
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	const struct iovec message[] = {
		{ &command, sizeof(command) }, { &name_length, sizeof(name_length) }, { (void *)name, name_length },
		{ &value_length, sizeof(value_length) }, { (void *)value, value_length },
	};
	int32_t result = -1;
	if (connect(fd, (const struct sockaddr *)&address, sizeof(address)) || writev(fd, message, 5) < 0
	    || recv(fd, &result, sizeof(result), MSG_WAITALL) != sizeof(result))
		result = -1;
	int error = errno;
	close(fd);
	errno = error;
	return result ? -1 : 0;
}

bool bionic___system_property_wait(const struct prop_info *prop_info, uint32_t old_serial, uint32_t *new_serial, const struct timespec *timeout)
{
	const _Atomic uint32_t *serial = prop_info ? &prop_info->serial : &area->serial;
	uint32_t value;
	while ((value = atomic_load(serial)) == old_serial) {
		if (syscall(SYS_futex, serial, FUTEX_WAIT, old_serial, timeout, NULL, 0) && errno == ETIMEDOUT)
			return false;
	}
	*new_serial = value;
	return true;
}

// actually misc stuff

void android_set_abort_message(const char *msg)
{
	printf("android_set_abort_message called: '%s'\n", msg);
	//	exit(1);
}

char *bionic_getenv(const char *name) {
	if(!name) {
		printf("!!! NULL passed to %s\n", __func__);
	}

	/* no point returning anything else, apps mix this with using hardcoded paths */
	if(!strcmp(name, "ANDROID_ROOT"))
		return "/system";

	return getenv(name);
}

/* glibc before 2.33 has mknod and mknodat only as __xmknod and __xmknodat, and the TV has 2.30.
 * The bionic mode_t and dev_t are 32 bits on 32-bit ARM, and the kernel takes the same encoding. */
int bionic_mknodat(int dirfd, const char *path, unsigned int mode, unsigned int dev)
{
	return syscall(SYS_mknodat, dirfd, path, mode, dev);
}

int bionic_mknod(const char *path, unsigned int mode, unsigned int dev)
{
	return syscall(SYS_mknodat, AT_FDCWD, path, mode, dev);
}

// glibc before 2.32 rejects AT_SYMLINK_NOFOLLOW.
int bionic_fchmodat(int dirfd, const char *path, mode_t mode, int flags)
{
	if (flags & ~AT_SYMLINK_NOFOLLOW) {
		errno = EINVAL;
		return -1;
	}
	if (!flags)
		return fchmodat(dirfd, path, mode, 0);

	int fd = openat(dirfd, path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat st;
	char link[sizeof("/proc/self/fd/") + 10];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	int ret = fstat(fd, &st);
	if (!ret && S_ISLNK(st.st_mode)) {
		errno = ENOTSUP;
		ret = -1;
	}
	if (!ret)
		ret = chmod(link, mode);
	int saved = errno;
	close(fd);
	errno = saved;
	return ret;
}

#ifndef __LP64__
// _FILE_OFFSET_BITS=64 gives struct rlimit of the host 64-bit fields.
struct bionic_rlimit {
	uint32_t rlim_cur, rlim_max;
};

// The prlimit function of glibc 2.24 refuses a 64-bit limit that does not fit, also the value for "no limit".
int bionic_prlimit(pid_t pid, int resource, const struct bionic_rlimit *new_limit, struct bionic_rlimit *old_limit)
{
	struct rlimit64 new64, old64;
	if (new_limit) {
		new64.rlim_cur = new_limit->rlim_cur == UINT32_MAX ? RLIM64_INFINITY : new_limit->rlim_cur;
		new64.rlim_max = new_limit->rlim_max == UINT32_MAX ? RLIM64_INFINITY : new_limit->rlim_max;
	}
	if (prlimit64(pid, resource, new_limit ? &new64 : NULL, old_limit ? &old64 : NULL))
		return -1;
	if (old_limit) {
		old_limit->rlim_cur = old64.rlim_cur == RLIM64_INFINITY ? UINT32_MAX : old64.rlim_cur;
		old_limit->rlim_max = old64.rlim_max == RLIM64_INFINITY ? UINT32_MAX : old64.rlim_max;
	}
	return 0;
}

__attribute__((constructor)) static void set_personality(void)
{
	int old = personality(0xffffffff);
	if (old != -1)
		personality((old & ~PER_MASK) | PER_LINUX32);
}

void *bionic___bionic_brk;

int bionic_brk(void *end)
{
	int result = brk(end);
	bionic___bionic_brk = sbrk(0);
	return result;
}

// The memory allocator of the host also moves the break, so only the check for an overflow uses the variable of the guest.
void *bionic_sbrk(intptr_t increment)
{
	uintptr_t old = (uintptr_t)(bionic___bionic_brk ? bionic___bionic_brk : sbrk(0));
	if (increment > 0 ? (uintptr_t)increment > UINTPTR_MAX - old : -(uintptr_t)increment > old) {
		errno = ENOMEM;
		return (void *)-1;
	}
	void *result = sbrk(increment);
	bionic___bionic_brk = sbrk(0);
	return result;
}
#endif

static void *resolv_symbol(const char *name)
{
	static void *resolv;
	if (!resolv)
		resolv = dlopen("libresolv.so.2", RTLD_NOW);
	return resolv ? dlsym(resolv, name) : NULL;
}

// The 2.34 and later versions of libc have the plain names, and older ones have only the names with the prefix.
static void *res_symbol(const char *name)
{
	void *symbol = dlsym(RTLD_DEFAULT, name);
	if (!symbol)
		symbol = resolv_symbol(name);
	if (!symbol)
		errno = ENOSYS;
	return symbol;
}

int bionic___b64_ntop(const unsigned char *src, size_t length, char *dst, size_t size)
{
	int (*real)(const unsigned char *, size_t, char *, size_t) = res_symbol("__b64_ntop");
	return real ? real(src, length, dst, size) : -1;
}

/* system calls that the C library of the TV or of older hosts does not export */

ssize_t bionic_getrandom(void *buf, size_t size, unsigned int flags)
{
	return syscall(SYS_getrandom, buf, size, flags);
}

int bionic_getentropy(void *buf, size_t size)
{
	if (size > 256) {
		errno = EIO;
		return -1;
	}
	int saved = errno;
	for (size_t done = 0; done < size;) {
		ssize_t count = bionic_getrandom((char *)buf + done, size - done, 0);
		if (count < 0 && errno != EINTR)
			return -1;
		if (count > 0)
			done += count;
	}
	errno = saved;
	return 0;
}

int bionic_memfd_create(const char *name, unsigned int flags)
{
	return syscall(SYS_memfd_create, name, flags);
}

int bionic_renameat2(int old_dirfd, const char *old_path, int new_dirfd, const char *new_path, unsigned int flags)
{
	return syscall(SYS_renameat2, old_dirfd, old_path, new_dirfd, new_path, flags);
}

#ifdef SYS_statx
int bionic_statx(int dirfd, const char *path, int flags, unsigned int mask, void *buf)
{
	return syscall(SYS_statx, dirfd, path, flags, mask, buf);
}
#endif

int bionic_lchmod(const char *path, mode_t mode)
{
	return bionic_fchmodat(AT_FDCWD, path, mode, AT_SYMLINK_NOFOLLOW);
}

ssize_t bionic_copy_file_range(int in, int64_t *in_offset, int out, int64_t *out_offset, size_t size, unsigned int flags)
{
	return syscall(SYS_copy_file_range, in, in_offset, out, out_offset, size, flags);
}

#ifdef SYS_close_range
#ifndef CLOSE_RANGE_UNSHARE
#define CLOSE_RANGE_UNSHARE 2
#endif
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC 4
#endif
int bionic_close_range(unsigned int first, unsigned int last, int flags)
{
	int ret = syscall(SYS_close_range, first, last, flags);
	// the 5.4 kernel of the TV returns EINVAL for this number, and callers expect ENOSYS for an old kernel
	if (ret == -1 && errno == EINVAL && first <= last && !(flags & ~(CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC)))
		errno = ENOSYS;
	return ret;
}
#endif

int bionic_ptsname_r(int fd, char *buf, size_t size)
{
	int ret = buf ? ptsname_r(fd, buf, size) : EINVAL;
	if (ret)
		errno = ret;
	return ret;
}

#ifdef __arm__
int bionic_cacheflush(long start, long end, long flags)
{
	__builtin___clear_cache((char *)start, (char *)end);
	return 0;
}
#endif

int bionic_android_get_device_api_level(void)
{
	return atoi(bionic___system_property_find("ro.build.version.sdk")->value);
}

int bionic_issetugid(void)
{
	return 0;
}

// The host keeps atexit in the static part of the C library, so dlsym cannot find it.
int bionic_atexit(void (*function)(void))
{
	return atexit(function);
}

#ifdef __arm__
// The run-time ABI permits a change of r0, ip, lr and the flags only.
asm(".pushsection .text\n.arm\n.balign 4\n.globl bionic___aeabi_read_tp\n.type bionic___aeabi_read_tp, %function\n"
    "bionic___aeabi_read_tp:\n\tmrc p15, 0, r0, c13, c0, 3\n\tbx lr\n.popsection");
#endif

#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0
#endif

// Kernels before 5.17 do not have names for memory, which Android always has. The names are for diagnostics only.
int bionic_prctl(int option, unsigned long a, unsigned long b, unsigned long c, unsigned long d)
{
	int error = errno, result = prctl(option, a, b, c, d);
	if (result < 0 && errno == EINVAL && option == PR_SET_VMA && a == PR_SET_VMA_ANON_NAME) {
		errno = error;
		return 0;
	}
	return result;
}

// glibc reads the structure before the system call, and Android gives an invalid address to the kernel.
int bionic_adjtimex(struct timex *t)
{
	return syscall(SYS_adjtimex, t);
}

int bionic_clock_adjtime(clockid_t clock, struct timex *t)
{
	return syscall(SYS_clock_adjtime, clock, t);
}
