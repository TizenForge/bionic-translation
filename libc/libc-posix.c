// Functions that the host has too, but with other results for invalid arguments or other sizes.
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <wchar.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

struct bionic_passwd;

extern char **environ;

/* memory of a process */

// /proc/<pid>/mem ignores the protection of a page, but process_vm_readv and process_vm_writev obey it.
static size_t accessible_size(FILE *maps, uintptr_t address, size_t size, bool is_write)
{
	char line[PATH_MAX + 128];
	size_t found = 0;
	rewind(maps);
	while (found < size && fgets(line, sizeof(line), maps)) {
		unsigned long start, end;
		char permissions[5];
		if (sscanf(line, "%lx-%lx %4s", &start, &end, permissions) != 3 || end <= address + found)
			continue;
		if (start > address + found || permissions[is_write] == '-')
			break;
		found = end - address;
	}
	return found < size ? found : size;
}

// The kernel of Samsung has no process_vm_readv and no process_vm_writev.
static ssize_t copy_process_memory(pid_t pid, const struct iovec *local, size_t local_count, const struct iovec *remote, size_t remote_count, bool is_write)
{
	char path[64];
	ssize_t total = 0;
	size_t local_offset = 0;
	size_t local_size = 0;
	for (size_t i = 0; i < local_count; i++)
		local_size += local[i].iov_len;
	if (!local_size || !remote_count)
		return 0;
	snprintf(path, sizeof(path), "/proc/%d/mem", pid);
	int memory = open(path, (is_write ? O_WRONLY : O_RDONLY) | O_CLOEXEC);
	snprintf(path, sizeof(path), "/proc/%d/maps", pid);
	FILE *maps = memory < 0 ? NULL : fopen(path, "re");
	if (!maps) {
		int error = errno == ENOENT ? ESRCH : errno == EACCES ? EPERM : errno;
		if (memory >= 0)
			close(memory);
		errno = error;
		return -1;
	}
	for (size_t i = 0; i < remote_count; i++) {
		const uintptr_t address = (uintptr_t)remote[i].iov_base;
		const size_t size = accessible_size(maps, address, remote[i].iov_len, is_write);
		for (size_t done = 0; done < size;) {
			while (local_count && local_offset == local->iov_len) {
				local++;
				local_count--;
				local_offset = 0;
			}
			if (!local_count)
				goto end;
			char *buffer = (char *)local->iov_base + local_offset;
			size_t part = local->iov_len - local_offset < size - done ? local->iov_len - local_offset : size - done;
			ssize_t ret = syscall(is_write ? SYS_pwrite64 : SYS_pread64, memory, buffer, part,
#ifdef __arm__
					      0, // the kernel demands an even register for the 64-bit offset
#endif
#ifdef __LP64__
					      address + done);
#else
					      (unsigned long)(address + done), 0UL);
#endif
			if (ret <= 0) {
				errno = ret ? errno : EFAULT;
				total = total ? total : -1;
				goto end;
			}
			done += ret;
			local_offset += ret;
			total += ret;
		}
		if (size < remote[i].iov_len) {
			errno = EFAULT;
			total = total ? total : -1;
			goto end;
		}
	}
end:;
	int error = errno;
	fclose(maps);
	close(memory);
	errno = error;
	return total;
}

ssize_t bionic_process_vm_readv(pid_t pid, const struct iovec *local, unsigned long local_count, const struct iovec *remote, unsigned long remote_count,
				unsigned long flags)
{
	ssize_t ret = process_vm_readv(pid, local, local_count, remote, remote_count, flags);
	return ret < 0 && errno == ENOSYS && !flags ? copy_process_memory(pid, local, local_count, remote, remote_count, false) : ret;
}

ssize_t bionic_process_vm_writev(pid_t pid, const struct iovec *local, unsigned long local_count, const struct iovec *remote, unsigned long remote_count,
				 unsigned long flags)
{
	ssize_t ret = process_vm_writev(pid, local, local_count, remote, remote_count, flags);
	return ret < 0 && errno == ENOSYS && !flags ? copy_process_memory(pid, local, local_count, remote, remote_count, true) : ret;
}

/* files */

struct fd_path {
	char text[32];
};

static struct fd_path fd_path(int fd)
{
	struct fd_path path;
	snprintf(path.text, sizeof(path.text), "/proc/self/fd/%d", fd);
	return path;
}

// The kernel refuses these calls for a descriptor with O_PATH, and the path of the descriptor has no such limit.
static bool needs_path(int fd, int saved)
{
	if (errno != EBADF)
		return false;
	int flags = fcntl(fd, F_GETFL);
	if (flags == -1 || !(flags & O_PATH)) {
		errno = EBADF;
		return false;
	}
	errno = saved;
	return true;
}

ssize_t bionic_fgetxattr(int fd, const char *name, void *value, size_t size)
{
	int saved = errno;
	ssize_t ret = fgetxattr(fd, name, value, size);
	return ret == -1 && needs_path(fd, saved) ? getxattr(fd_path(fd).text, name, value, size) : ret;
}

int bionic_fsetxattr(int fd, const char *name, const void *value, size_t size, int flags)
{
	int saved = errno;
	int ret = fsetxattr(fd, name, value, size, flags);
	return ret == -1 && needs_path(fd, saved) ? setxattr(fd_path(fd).text, name, value, size, flags) : ret;
}

ssize_t bionic_flistxattr(int fd, char *list, size_t size)
{
	int saved = errno;
	ssize_t ret = flistxattr(fd, list, size);
	return ret == -1 && needs_path(fd, saved) ? listxattr(fd_path(fd).text, list, size) : ret;
}

int bionic_faccessat(int dirfd, const char *path, int mode, int flags)
{
	if (flags || (mode != F_OK && !(mode & (R_OK | W_OK | X_OK)))) {
		errno = EINVAL;
		return -1;
	}
	return faccessat(dirfd, path, mode, 0);
}

int bionic_fexecve(int fd, char *const *argv, char *const *envp)
{
	execve(fd_path(fd).text, argv, envp);
	if (errno == ENOENT)
		errno = EBADF;
	return -1;
}

char *bionic_realpath(const char *path, char *result)
{
	if (!path) {
		errno = EINVAL;
		return NULL;
	}
	int fd = open(path, O_PATH | O_CLOEXEC);
	if (fd == -1)
		return NULL;
	struct stat opened, named;
	char name[PATH_MAX];
	ssize_t length = fstat(fd, &opened) ? -1 : readlink(fd_path(fd).text, name, sizeof(name) - 1);
	int saved = errno;
	close(fd);
	if (length == -1) {
		errno = saved;
		return NULL;
	}
	name[length] = 0;
	// The kernel adds " (deleted)" to the name of a removed file.
	if (stat(name, &named) || opened.st_dev != named.st_dev || opened.st_ino != named.st_ino) {
		errno = ENOENT;
		return NULL;
	}
	errno = saved;
	return result ? strcpy(result, name) : strdup(name);
}

char *bionic_tempnam(const char *dir, const char *prefix)
{
	const char *tmpdir = getenv("TMPDIR");
	if (tmpdir)
		dir = tmpdir;
	char *path;
	if (asprintf(&path, "%s/%sXXXXXXXXXX", dir ? dir : "/data/local/tmp", prefix ? prefix : "tempnam.") == -1)
		return NULL;
	// mktemp has a warning at link time, and mkstemp and unlink would need a directory that exists.
	static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
	extern uint32_t arc4random_uniform(uint32_t);
	char *end = path + strlen(path);
	struct stat unused;
	do {
		for (int i = 1; i <= 10; i++)
			end[-i] = letters[arc4random_uniform(sizeof(letters) - 1)];
	} while (!lstat(path, &unused));
	if (errno == ENOENT)
		return path;
	free(path);
	return NULL;
}

FILE *bionic_open_memstream(char **buffer, size_t *size)
{
	if (!buffer || !size) {
		errno = EINVAL;
		return NULL;
	}
	return open_memstream(buffer, size);
}

FILE *bionic_open_wmemstream(wchar_t **buffer, size_t *size)
{
	if (!buffer || !size) {
		errno = EINVAL;
		return NULL;
	}
	return open_wmemstream(buffer, size);
}

int bionic_unlockpt(int fd)
{
	int unlock = 0;
	return ioctl(fd, TIOCSPTLCK, &unlock);
}

/* system */

int bionic_getdomainname(char *name, size_t size)
{
	struct utsname uts;
	if (uname(&uts))
		return -1;
	if (strlen(uts.domainname) >= size) {
		errno = EINVAL;
		return -1;
	}
	strcpy(name, uts.domainname);
	return 0;
}

int bionic_getloadavg(double averages[], int n)
{
	struct sysinfo info;
	if (n < 0 || sysinfo(&info))
		return -1;
	if (n > 3)
		n = 3;
	for (int i = 0; i < n; i++)
		averages[i] = info.loads[i] / (double)(1 << SI_LOAD_SHIFT);
	return n;
}

// Android has no user accounting database.
void bionic_setutent(void)
{
}

void bionic_endutent(void)
{
}

void *bionic_getutent(void)
{
	return NULL;
}

void *bionic_pututline(const void *entry)
{
	(void)entry;
	return NULL;
}

int bionic_utmpname(const char *path)
{
	(void)path;
	errno = ENOTSUP;
	return -1;
}

/* network */

void bionic_if_freenameindex(struct if_nameindex *list)
{
	if (list)
		if_freenameindex(list);
}

static int hex_value(char c)
{
	return isxdigit((unsigned char)c) ? (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10) : -1;
}

struct ether_addr *bionic_ether_aton_r(const char *s, struct ether_addr *address)
{
	for (int i = 0; i < ETHER_ADDR_LEN; i++, s += 3) {
		int high = hex_value(s[0]), low = high < 0 ? -1 : hex_value(s[1]);
		if (low < 0 || s[2] != (i < ETHER_ADDR_LEN - 1 ? ':' : 0))
			return NULL;
		address->ether_addr_octet[i] = high << 4 | low;
	}
	return address;
}

struct ether_addr *bionic_ether_aton(const char *s)
{
	static struct ether_addr address;
	return bionic_ether_aton_r(s, &address);
}

unsigned int bionic_inet_nsap_addr(const char *s, unsigned char *binary, int size)
{
	unsigned int length = 0;
	if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X'))
		return 0;
	for (s += 2; *s && length < (unsigned int)size;) {
		if (*s == '.' || *s == '+' || *s == '/') {
			s++;
			continue;
		}
		int high = hex_value(s[0]), low = high < 0 ? -1 : hex_value(s[1]);
		if (low < 0)
			return 0;
		binary[length++] = high << 4 | low;
		s += 2;
	}
	return length;
}

char *bionic_inet_nsap_ntoa(int length, const unsigned char *binary, char *s)
{
	static char buffer[2 + 255 * 3];
	char *start = s ? s : buffer, *p = start;
	p += sprintf(p, "0x");
	if (length > 255)
		length = 255;
	for (int i = 0; i < length; i++)
		p += sprintf(p, i % 2 == 0 && i + 1 < length ? "%02X." : "%02X", binary[i]);
	return start;
}

static bool add_bits(unsigned char *dst, size_t size, size_t bits, int value)
{
	if (!dst)
		return true;
	size_t i = bits / 8;
	if (i >= size)
		return false;
	int shifted = value << (10 - bits % 8);
	if (bits % 8 == 0)
		dst[i] = 0;
	dst[i] |= shifted >> 8;
	if (bits % 8 <= 2)
		return true;
	if (i + 1 < size)
		dst[i + 1] = shifted;
	return i + 1 < size || !(shifted & 0xff);
}

// The host needs one more byte than the result has.
int bionic___b64_pton(const char *src, unsigned char *dst, size_t size)
{
	size_t bits = 0;
	for (; *src && *src != '='; src++) {
		int c = (unsigned char)*src, value;
		if (isspace(c))
			continue;
		if (c >= 'A' && c <= 'Z')
			value = c - 'A';
		else if (c >= 'a' && c <= 'z')
			value = c - 'a' + 26;
		else if (c >= '0' && c <= '9')
			value = c - '0' + 52;
		else if (c == '+' || c == '/')
			value = c == '+' ? 62 : 63;
		else
			return -1;
		if (!add_bits(dst, size, bits, value))
			return -1;
		bits += 6;
	}
	size_t length = bits / 8, rest = bits % 8;
	if (!*src)
		return rest ? -1 : (int)length;
	if (rest != 2 && rest != 4)
		return -1;
	int pads = 0;
	for (; *src; src++) {
		if (*src == '=')
			pads++;
		else if (!isspace((unsigned char)*src))
			return -1;
	}
	if (pads != (rest == 4 ? 2 : 1) || (dst && length < size && dst[length]))
		return -1;
	return length;
}
