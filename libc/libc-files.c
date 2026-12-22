// Path matching and directory walks. The flags, the results and the structures have other values in bionic.
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <ftw.h>
#include <glob.h>
#include <limits.h>
#include <search.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct flag {
	int bionic, host;
};

static int to_host(const struct flag *map, size_t count, int flags)
{
	int host = 0;
	for (size_t i = 0; i < count; i++)
		if (flags & map[i].bionic)
			host |= map[i].host;
	return host;
}
#define TO_HOST(map, flags) to_host(map, sizeof(map) / sizeof((map)[0]), flags)

int bionic_fnmatch(const char *pattern, const char *string, int flags)
{
	static const struct flag map[] = {
		{ 0x01, FNM_NOESCAPE }, { 0x02, FNM_PATHNAME }, { 0x04, FNM_PERIOD }, { 0x08, FNM_LEADING_DIR }, { 0x10, FNM_CASEFOLD },
	};
	return fnmatch(pattern, string, TO_HOST(map, flags));
}

/* glob */

struct bionic_glob {
	size_t gl_pathc, gl_matchc, gl_offs;
	int gl_flags;
	char **gl_pathv;
	int (*gl_errfunc)(const char *, int);
	void (*gl_closedir)(void *);
	void *(*gl_readdir)(void *);
	void *(*gl_opendir)(const char *);
	int (*gl_lstat)(const char *, void *);
	int (*gl_stat)(const char *, void *);
};

#define BIONIC_GLOB_APPEND 0x0001
#define BIONIC_GLOB_DOOFFS 0x0002
#define BIONIC_GLOB_ALTDIRFUNC 0x0040
#define BIONIC_GLOB_MAGCHAR 0x0100
#define BIONIC_GLOB_NOSPACE (-1)
#define BIONIC_GLOB_ABORTED (-2)
#define BIONIC_GLOB_NOMATCH (-3)

// The directory entries of Bionic always have the 64-bit layout, and the callbacks of the guest return them.
#ifdef __GLIBC__
#define host_glob_t glob64_t
#define host_glob glob64
#define host_globfree globfree64
#else
#define host_glob_t glob_t
#define host_glob glob
#define host_globfree globfree
#endif

// The host declares glob as a leaf function, so the compiler removes the stores that are not volatile.
static __thread volatile struct glob_callbacks {
	void *(*readdir)(void *);
	void *(*opendir)(const char *);
	int (*error)(const char *, int);
} guest_glob;

// Bionic keeps the slash at the end of the directory name for the callbacks.
static const char *with_slash(const char *dir, char buf[PATH_MAX])
{
	size_t length = strlen(dir);
	if (!length || length > PATH_MAX - 2 || dir[length - 1] == '/' || !strcmp(dir, "."))
		return dir;
	memcpy(buf, dir, length);
	memcpy(buf + length, "/", 2);
	return buf;
}

static int glob_error(const char *dir, int error)
{
	char buf[PATH_MAX];
	return guest_glob.error(with_slash(dir, buf), error);
}

#ifdef GLOB_ALTDIRFUNC
static void *glob_opendir(const char *dir)
{
	char buf[PATH_MAX];
	return guest_glob.opendir(with_slash(dir, buf));
}

// glibc before 2.27 ignores the entries without an inode number.
static void *glob_readdir(void *dir)
{
	struct dirent64 *entry = guest_glob.readdir(dir);
	if (entry && !entry->d_ino)
		entry->d_ino = 1;
	return entry;
}
#endif

int bionic_glob(const char *pattern, int flags, int (*errfunc)(const char *, int), struct bionic_glob *result)
{
	static const struct flag map[] = {
		{ BIONIC_GLOB_APPEND, GLOB_APPEND }, { BIONIC_GLOB_DOOFFS, GLOB_DOOFFS }, { 0x0004, GLOB_ERR }, { 0x0008, GLOB_MARK },
		{ 0x0010, GLOB_NOCHECK }, { 0x0020, GLOB_NOSORT }, { 0x2000, GLOB_NOESCAPE },
#ifdef __GLIBC__
		{ 0x0080, GLOB_BRACE }, { 0x0200, GLOB_NOMAGIC }, { 0x0800, GLOB_TILDE }, { BIONIC_GLOB_ALTDIRFUNC, GLOB_ALTDIRFUNC },
#endif
	};
	int append = flags & BIONIC_GLOB_APPEND;
	if (!append) {
		result->gl_pathc = 0;
		result->gl_pathv = NULL;
		if (!(flags & BIONIC_GLOB_DOOFFS))
			result->gl_offs = 0;
	}
	result->gl_matchc = 0;
	result->gl_flags = flags & ~BIONIC_GLOB_MAGCHAR;
	result->gl_errfunc = errfunc;
#ifndef GLOB_ALTDIRFUNC
	if (flags & BIONIC_GLOB_ALTDIRFUNC) {
		errno = ENOSYS;
		return BIONIC_GLOB_ABORTED;
	}
#endif

	// The host has no list to extend when the first call found nothing.
	if (!result->gl_pathv)
		flags &= ~BIONIC_GLOB_APPEND;
	host_glob_t host = { .gl_pathc = result->gl_pathc, .gl_pathv = result->gl_pathv, .gl_offs = result->gl_offs };
	struct glob_callbacks outer = guest_glob;
	guest_glob.error = errfunc;
#ifdef GLOB_ALTDIRFUNC
	if (flags & BIONIC_GLOB_ALTDIRFUNC) {
		guest_glob.readdir = result->gl_readdir;
		guest_glob.opendir = result->gl_opendir;
		host.gl_closedir = result->gl_closedir;
		host.gl_readdir = (void *)glob_readdir;
		host.gl_opendir = glob_opendir;
		host.gl_lstat = (void *)result->gl_lstat;
		host.gl_stat = (void *)result->gl_stat;
	}
#endif
	// The pattern that GLOB_NOCHECK adds is not a match.
	int host_flags = TO_HOST(map, flags);
	int ret = host_glob(pattern, host_flags & ~GLOB_NOCHECK, errfunc ? glob_error : NULL, &host);
	if (!ret)
		result->gl_matchc = host.gl_pathc - result->gl_pathc;
	else if (ret == GLOB_NOMATCH && host_flags & GLOB_NOCHECK)
		ret = host_glob(pattern, host_flags, errfunc ? glob_error : NULL, &host);
	guest_glob = outer;
	result->gl_pathc = host.gl_pathc;
	result->gl_pathv = host.gl_pathv;
	if (strpbrk(pattern, "*?["))
		result->gl_flags |= BIONIC_GLOB_MAGCHAR;
	switch (ret) {
	case 0: return 0;
	case GLOB_NOSPACE: return BIONIC_GLOB_NOSPACE;
	case GLOB_NOMATCH: return BIONIC_GLOB_NOMATCH;
	default: return BIONIC_GLOB_ABORTED;
	}
}

void bionic_globfree(struct bionic_glob *result)
{
	if (!result->gl_pathv)
		return;
	host_glob_t host = { .gl_pathc = result->gl_pathc, .gl_pathv = result->gl_pathv, .gl_offs = result->gl_offs };
	host_globfree(&host);
	result->gl_pathv = NULL;
	result->gl_pathc = 0;
}

/* directory walks */

// The host passes no argument to its callback.
static __thread struct walk {
	int (*ftw)(const char *, const struct stat *, int);
	int (*nftw)(const char *, const struct stat *, int, struct FTW *);
} walk;

static int type_to_guest(int type)
{
	switch (type) {
	case FTW_F: return 0;
	case FTW_D: return 1;
	case FTW_DNR: return 2;
	case FTW_DP: return 3;
	case FTW_NS: return 4;
	case FTW_SL: return 5;
	case FTW_SLN: return 6;
	default: return type;
	}
}

static int visit(const char *path, const struct stat *buf, int type, struct FTW *position)
{
	if (walk.nftw)
		return walk.nftw(path, buf, type_to_guest(type), position);
	return walk.ftw(path, buf, type_to_guest(type == FTW_SLN ? FTW_NS : type));
}

static int start_walk(const char *path, struct walk next, int fds, int flags)
{
	if (fds < 1) {
		errno = EINVAL;
		return -1;
	}
	struct walk previous = walk;
	walk = next;
	int ret = nftw(path, visit, fds, flags);
	walk = previous;
	return ret;
}

int bionic_ftw(const char *path, int (*callback)(const char *, const struct stat *, int), int fds)
{
	return start_walk(path, (struct walk){ .ftw = callback }, fds, 0);
}

int bionic_nftw(const char *path, int (*callback)(const char *, const struct stat *, int, struct FTW *), int fds, int flags)
{
	static const struct flag map[] = {
		{ 0x01, FTW_PHYS }, { 0x02, FTW_MOUNT }, { 0x04, FTW_DEPTH }, { 0x08, FTW_CHDIR },
	};
	return start_walk(path, (struct walk){ .nftw = callback }, fds, TO_HOST(map, flags));
}

int bionic_ftw64(const char *path, int (*callback)(const char *, const struct stat *, int), int fds)
{
	return bionic_ftw(path, callback, fds);
}

int bionic_nftw64(const char *path, int (*callback)(const char *, const struct stat *, int, struct FTW *), int fds, int flags)
{
	return bionic_nftw(path, callback, fds, flags);
}

/* hash tables: the bionic table grows, and the host table does not */

struct bionic_hsearch_data {
	struct table {
		ENTRY *entries; // never more than half full
		size_t mask;
		size_t used;
	} *table;
};

static ENTRY *find_entry(const struct table *table, const char *key)
{
	size_t hash = (size_t)14695981039346656037u;
	for (const char *c = key; *c; c++)
		hash = (hash ^ (unsigned char)*c) * (sizeof(size_t) == 4 ? 16777619u : (size_t)1099511628211u);
	for (size_t i = hash, step = 0;; i += ++step) {
		ENTRY *entry = &table->entries[i & table->mask];
		if (!entry->key || !strcmp(entry->key, key))
			return entry;
	}
}

static int grow_table(struct table *table)
{
	struct table bigger = { .mask = table->mask * 2 + 1, .used = table->used };
	bigger.entries = calloc(bigger.mask + 1, sizeof(*bigger.entries));
	if (!bigger.entries)
		return 0;
	for (size_t i = 0; i <= table->mask; i++) {
		if (table->entries[i].key)
			*find_entry(&bigger, table->entries[i].key) = table->entries[i];
	}
	free(table->entries);
	*table = bigger;
	return 1;
}

int bionic_hcreate_r(size_t count, struct bionic_hsearch_data *data)
{
	(void)count;
	struct table *table = malloc(sizeof(*table));
	if (!table)
		return 0;
	*table = (struct table){ calloc(16, sizeof(ENTRY)), 15, 0 };
	if (!table->entries) {
		free(table);
		return 0;
	}
	data->table = table;
	return 1;
}

void bionic_hdestroy_r(struct bionic_hsearch_data *data)
{
	if (!data->table)
		return;
	free(data->table->entries);
	free(data->table);
	data->table = NULL;
}

int bionic_hsearch_r(ENTRY item, ACTION action, ENTRY **result, struct bionic_hsearch_data *data)
{
	struct table *table = data->table;
	ENTRY *entry = find_entry(table, item.key);
	if (!entry->key) {
		if (action == FIND) {
			errno = ESRCH;
			return 0;
		}
		if (table->used * 2 >= table->mask) {
			if (!grow_table(table))
				return 0;
			entry = find_entry(table, item.key);
		}
		*entry = item;
		table->used++;
	}
	*result = entry;
	return 1;
}

static struct bionic_hsearch_data global_table;

int bionic_hcreate(size_t count)
{
	return global_table.table ? 1 : bionic_hcreate_r(count, &global_table);
}

void bionic_hdestroy(void)
{
	bionic_hdestroy_r(&global_table);
}

ENTRY *bionic_hsearch(ENTRY item, ACTION action)
{
	ENTRY *result;
	if (!global_table.table && !bionic_hcreate_r(0, &global_table))
		return NULL;
	return bionic_hsearch_r(item, action, &result, &global_table) ? result : NULL;
}
