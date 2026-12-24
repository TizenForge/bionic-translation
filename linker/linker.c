/*
 * Copyright (C) 2008, 2009 The Android Open Source Project
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#if LINKER_DEBUG
#define LINKER_DEBUG_PRINTF(...) PRINT(__VA_ARGS__)
#else
#define LINKER_DEBUG_PRINTF(...)
#endif

#include <linux/auxvec.h>
#include <linux/magic.h>

#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdnoreturn.h>
#include <string.h>
#include <stdalign.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <fnmatch.h>
#include <gnu/lib-names.h>

#include <pthread.h>

#include <sys/mman.h>
#include <sys/param.h>

#include <libgen.h>
/* we need to link against libunwind anyway, might as well use it */
#define UNW_LOCAL_ONLY
#include <libunwind.h>

/* eglGetProcAddress to import funny extensions that Android exports but Mesa sometimes doesn't */
#include <EGL/egl.h>

/* sigsetjmp may or may not be a macro; we can't wrap it, so we need to substitute it for the system version when linking */
#include <setjmp.h>

/* special private C library header - see Android.mk */
#include "bionic_tls.h"

#include "strlcpy.h"

#include "../wrapper/wrapper.h"

#include "config.h"
#include "linker.h"
#include "linker_debug.h"
#include "linker_environ.h"
#include "linker_tls.h"
#include "linker_format.h"
#include "linker_relocs.h"
#include "linker_sleb128.h"


/* Assume average path length of 64 and max 8 paths */
#define LDPATH_BUFSIZE	  2048
#define LDPATH_MAX	  16

#define LDPRELOAD_BUFSIZE 512
#define LDPRELOAD_MAX	  8

#ifdef __LP64__
#define ELF_R_SYM   ELF64_R_SYM
#define ELF_R_TYPE  ELF64_R_TYPE
#define ELF_ST_BIND ELF64_ST_BIND
#define ELF_ST_TYPE ELF64_ST_TYPE
#else
#define ELF_R_SYM   ELF32_R_SYM
#define ELF_R_TYPE  ELF32_R_TYPE
#define ELF_ST_BIND ELF32_ST_BIND
#define ELF_ST_TYPE ELF32_ST_TYPE
#endif

/* >>> IMPORTANT NOTE - READ ME BEFORE MODIFYING <<<
 *
 * Do NOT use malloc() and friends or pthread_*() code here.
 * Don't use printf() either; it's caused mysterious memory
 * corruption in the past.
 * The linker runs before we bring up libc and it's easiest
 * to make sure it does not depend on any complex libc features
 *
 * open issues / todo:
 *
 * - are we doing everything we should for ARM_COPY relocations?
 * - cleaner error reporting
 * - after linking, set as much stuff as possible to READONLY
 *   and NOEXEC
 * - linker hardcodes PAGE_SIZE and PAGE_MASK because the kernel
 *   headers provide versions that are negative...
 * - allocate space for soinfo structs dynamically instead of
 *   having a hard limit (64)
 */

static bool apkenv_read_dynamic(soinfo *si);
static bool apkenv_relocate(soinfo *si);
static bool apkenv_protect_relro(const soinfo *si);
static bool apkenv_apply_ifunc_relocs(bool apply);

struct namespace_link {
	struct android_namespace_t *target;
	char **sonames; // NULL for all the libraries
};

/* The lists of paths and names end with NULL. */
struct android_namespace_t {
	char *name;
	bool isolated;
	bool exempt_list_enabled;
	char **ld_paths;
	char **default_paths;
	char **permitted_paths;
	struct namespace_link *links;
	size_t link_count;
};

bool apkenv_is_quiet;

__attribute__((format(printf, 1, 2))) static void apkenv_notice(const char *format, ...)
{
	va_list arguments;
	if (apkenv_is_quiet)
		return;
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
}

/* Its paths are apkenv_ldpaths and apkenv_sopaths, and it also has the libraries of the host. */
struct android_namespace_t apkenv_default_namespace = { .name = "(default)" };
struct android_namespace_t *apkenv_anonymous_namespace = &apkenv_default_namespace;

static int apkenv_socount = 0;
static soinfo apkenv_sopool[SO_MAX];
static soinfo *apkenv_freelist = NULL;
static soinfo *apkenv_solist = &apkenv_libdl_info;
static soinfo *apkenv_sonext = &apkenv_libdl_info;

bool do_we_have_this_handle(void *handle)
{
	soinfo *si;
	for (si = apkenv_solist; si != NULL; si = si->next) {
		if (si == handle)
			return true;
	}

	return false;
}

/* A handle of this pool never belongs to the host. */
bool apkenv_is_stale_handle(const void *handle)
{
	return (const soinfo *)handle >= apkenv_sopool && (const soinfo *)handle < apkenv_sopool + SO_MAX && !do_we_have_this_handle((void *)handle);
}

int apkenv_target_sdk_version;

static char apkenv_ldpaths_buf[LDPATH_BUFSIZE];
static const char *apkenv_ldpaths[LDPATH_MAX + 1];


#if LINKER_DEBUG
int apkenv_debug_verbosity = 0;
#endif

static int apkenv_pid;


#if STATS
struct _link_stats apkenv_linker_stats;
#endif

#if COUNT_PAGES
uint32_t apkenv_bitmask[4096];
#endif

/* These are not in <elf.h>. */
#define VERSYM_HIDDEN 0x8000
#define VERSYM_VERSION 0x7fff

#ifndef DF_1_PIE
#define DF_1_PIE 0x08000000
#endif

#ifndef PT_ARM_EXIDX
#define PT_ARM_EXIDX 0x70000001 /* .ARM.exidx segment */
#endif

static char apkenv___linker_dl_err_buf[768];
#define DL_ERR(fmt, x...)                                                                     \
	do {                                                                                  \
		format_buffer(apkenv___linker_dl_err_buf, sizeof(apkenv___linker_dl_err_buf), \
			      fmt, ##x);                       \
		DEBUG("dl_err filled:" fmt "\n", ##x);                                                         \
	} while (0)

const char *apkenv_linker_get_error(void)
{
	return (const char *)&apkenv___linker_dl_err_buf[0];
}

enum {
	WRAPPER_DYNHOOK,
	WRAPPER_THUMB_INJECTION,
	WRAPPER_UNHOOKED,
	WRAPPER_ARM_INJECTION,
};

/*
 * This function is an empty stub where GDB locates a breakpoint to get notified
 * about linker activity.
 */
// extern void __attribute__((noinline)) rtld_db_dlactivity(void);

// static struct r_debug _r_debug = {1, NULL, &rtld_db_dlactivity,
//                                   RT_CONSISTENT, 0};
/* apkenv */
// this will be filled by the main executable (either to &_r_debug, or to the address taken from DT_DEBUG)
struct r_debug *_r_debug_ptr;

#define rtld_db_dlactivity() ((void (*)(void))_r_debug_ptr->r_brk)()

static struct link_map *apkenv_r_debug_head, *apkenv_r_debug_tail;
static unsigned long long apkenv_load_count, apkenv_unload_count;

static void apkenv_insert_soinfo_into_debug_map(soinfo *info)
{
	struct link_map *map;

	/* Copy the necessary fields into the debug structure.
	 */
	map = &(info->linkmap);
	map->l_addr = info->base;
	map->l_name = info->fullpath;
	map->l_ld = (void *)info->dynamic;

	/* Stick the new library at the end of the list.
	 * gdb tends to care more about libc than it does
	 * about leaf libraries, and ordering it this way
	 * reduces the back-and-forth over the wire.
	 */
	if (apkenv_r_debug_tail) {
		apkenv_r_debug_tail->l_next = map;
		map->l_prev = apkenv_r_debug_tail;
		map->l_next = 0;
	} else {
		/* apkenv: for sending to gdb */
		apkenv_r_debug_head = map;
		map->l_prev = 0;
		map->l_next = 0;
	}
	apkenv_r_debug_tail = map;
}

static void apkenv_remove_soinfo_from_debug_map(soinfo *info)
{
	struct link_map *map = &(info->linkmap);

	if (apkenv_r_debug_head == map)
		apkenv_r_debug_head = map->l_next;
	if (apkenv_r_debug_tail == map)
		apkenv_r_debug_tail = map->l_prev;

	if (map->l_prev)
		map->l_prev->l_next = map->l_next;
	if (map->l_next)
		map->l_next->l_prev = map->l_prev;
}

static bool apkenv_is_traced(void)
{
	char status[1024];
	int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t size = read(fd, status, sizeof(status) - 1);
	close(fd);
	if (size <= 0)
		return false;
	status[size] = '\0';
	const char *tracer = strstr(status, "TracerPid:");
	return tracer && atoi(tracer + sizeof("TracerPid:") - 1) != 0;
}

/* Another thread in dl_iterate_phdr of glibc crashes on the entries of this linker in its link map, so add them only for a debugger. */
static void apkenv_notify_gdb_of_libraries(void)
{
	if (!_r_debug_ptr || !apkenv_r_debug_head || !apkenv_is_traced())
		return;

	struct link_map *tmap = _r_debug_ptr->r_map;
	while (tmap->l_next != NULL)
		tmap = tmap->l_next;

	_r_debug_ptr->r_state = RT_ADD;
	rtld_db_dlactivity();

	/* append android libs before notifying gdb */
	tmap->l_next = apkenv_r_debug_head;
	apkenv_r_debug_head->l_prev = tmap;

	_r_debug_ptr->r_state = RT_CONSISTENT;
	rtld_db_dlactivity();

	/* restore so that ld-linux doesn't freak out */
	tmap->l_next = NULL;
	apkenv_r_debug_head->l_prev = NULL;
}

/* A guest program finds this list through DT_DEBUG. It has the same entries as dl_iterate_phdr, and the program is first. */
static soinfo *apkenv_executable;
static void apkenv_guest_dlactivity(void)
{
}
static struct r_debug apkenv_guest_debug = { .r_version = 1, .r_brk = (ElfW(Addr))(uintptr_t)apkenv_guest_dlactivity };
static struct link_map *apkenv_guest_maps;
static size_t apkenv_guest_map_count, apkenv_guest_map_capacity;

static void apkenv_add_guest_map(ElfW(Addr) base, const char *name, const ElfW(Phdr) *phdr, size_t phnum)
{
	if (apkenv_guest_map_count == apkenv_guest_map_capacity) {
		apkenv_guest_map_capacity = apkenv_guest_map_capacity ? apkenv_guest_map_capacity * 2 : 64;
		struct link_map *maps = realloc(apkenv_guest_maps, apkenv_guest_map_capacity * sizeof(*maps));
		if (!maps)
			abort();
		apkenv_guest_maps = maps;
	}
	ElfW(Dyn) *dynamic = NULL;
	for (size_t i = 0; i < phnum; i++) {
		if (phdr[i].p_type == PT_DYNAMIC)
			dynamic = (ElfW(Dyn) *)(base + phdr[i].p_vaddr);
	}
	apkenv_guest_maps[apkenv_guest_map_count++] = (struct link_map){ .l_addr = base, .l_name = (char *)name, .l_ld = dynamic };
}

static int apkenv_add_host_library_to_guest_maps(struct dl_phdr_info *info, size_t size, void *data)
{
	apkenv_add_guest_map(info->dlpi_addr, info->dlpi_name, info->dlpi_phdr, info->dlpi_phnum);
	return 0;
}

/* The caller holds the linker lock. */
static void apkenv_update_guest_debug(void)
{
	if (!apkenv_executable)
		return;
	apkenv_guest_debug.r_state = RT_ADD;
	apkenv_guest_map_count = 0;
	apkenv_add_guest_map(apkenv_executable->base, apkenv_executable->fullpath, apkenv_executable->phdr, apkenv_executable->phnum);
	for (const soinfo *si = apkenv_solist; si; si = si->next) {
		if (si->phdr && si != apkenv_executable)
			apkenv_add_guest_map(si->base, si->fullpath, si->phdr, si->phnum);
	}
	dl_iterate_phdr(apkenv_add_host_library_to_guest_maps, NULL);
	for (size_t i = 0; i < apkenv_guest_map_count; i++) {
		apkenv_guest_maps[i].l_prev = i ? &apkenv_guest_maps[i - 1] : NULL;
		apkenv_guest_maps[i].l_next = i + 1 < apkenv_guest_map_count ? &apkenv_guest_maps[i + 1] : NULL;
	}
	apkenv_guest_debug.r_map = apkenv_guest_maps;
	apkenv_guest_debug.r_state = RT_CONSISTENT;
	apkenv_guest_dlactivity();
}

/* The kernel started the host program, so it describes the host program and its start. */
unsigned long bionic_getauxval(unsigned long type)
{
	const soinfo *si = apkenv_executable;
	if (!si)
		return getauxval(type);
	switch (type) {
	case AT_PHDR:
		return (uintptr_t)si->phdr;
	case AT_PHNUM:
		return si->phnum;
	case AT_ENTRY:
		return si->base + ((const ElfW(Ehdr) *)si->base)->e_entry;
	case AT_SECURE:
		return 0;
	default:
		return getauxval(type);
	}
}

static void apkenv_notify_gdb_of_load(soinfo *info)
{
	apkenv_load_count++;
	apkenv_insert_soinfo_into_debug_map(info);
	apkenv_notify_gdb_of_libraries();
	apkenv_update_guest_debug();
}

static void apkenv_notify_gdb_of_unload(soinfo *info)
{
	apkenv_unload_count++;
	apkenv_remove_soinfo_from_debug_map(info);
	apkenv_notify_gdb_of_libraries();
	apkenv_update_guest_debug();
}

static void list_add(struct soinfo_list *list, soinfo *si)
{
	if (list->count == list->capacity) {
		list->capacity = list->capacity ? list->capacity * 2 : 4;
		if (!(list->items = realloc(list->items, list->capacity * sizeof(*list->items))))
			abort();
	}
	list->items[list->count++] = si;
}

static bool list_contains(const struct soinfo_list *list, const soinfo *si)
{
	for (size_t i = 0; i < list->count; i++) {
		if (list->items[i] == si)
			return true;
	}
	return false;
}

static void list_remove(struct soinfo_list *list, const soinfo *si)
{
	for (size_t i = 0; i < list->count; i++) {
		if (list->items[i] == si) {
			memmove(&list->items[i], &list->items[i + 1], (--list->count - i) * sizeof(*list->items));
			return;
		}
	}
}

static soinfo *apkenv_alloc_info(const char *name)
{
	soinfo *si;

	if (strlen(name) >= SOINFO_NAME_LEN) {
		DL_ERR("%5d library name %s too long", apkenv_pid, name);
		return NULL;
	}

	/* The apkenv_freelist is populated when we call apkenv_free_info(), which in turn is
	   done only by dlclose(), which is not likely to be used.
	*/
	if (!apkenv_freelist) {
		if (apkenv_socount == SO_MAX) {
			DL_ERR("%5d too many libraries when loading %s", apkenv_pid, name);
			return NULL;
		}
		apkenv_freelist = apkenv_sopool + apkenv_socount++;
		apkenv_freelist->next = NULL;
	}

	si = apkenv_freelist;
	apkenv_freelist = apkenv_freelist->next;

	/* Make sure we get a clean block of soinfo */
	memset(si, 0, sizeof(soinfo));
	apkenv_strlcpy((char *)si->name, name, sizeof(si->name));
	apkenv_sonext->next = si;
	si->next = NULL;
	si->refcount = 0;
	apkenv_sonext = si;

	TRACE("%5d name %s: allocated soinfo @ %p\n", apkenv_pid, name, si);
	return si;
}

static void apkenv_free_info(soinfo *si)
{
	soinfo *prev = NULL, *trav;

	TRACE("%5d name %s: freeing soinfo @ %p\n", apkenv_pid, si->name, si);

	if (si == apkenv_executable)
		apkenv_executable = NULL;
	free(si->secondary_namespaces);
	__tls_unregister_module(si->tls_module_id);
	while (si->tls_index_list != NULL) {
		struct tls_index_list *prev = si->tls_index_list;
		si->tls_index_list = si->tls_index_list->next;
		free(prev);
	}

	for (trav = apkenv_solist; trav != NULL; trav = trav->next) {
		if (trav == si)
			break;
		prev = trav;
	}
	if (trav == NULL) {
		/* si was not ni apkenv_solist */
		DL_ERR("%5d name %s is not in apkenv_solist!", apkenv_pid, si->name);
		return;
	}

	/* prev will never be NULL, because the first entry in apkenv_solist is
	   always the static apkenv_libdl_info.
	*/
	prev->next = si->next;
	if (si == apkenv_sonext)
		apkenv_sonext = prev;
	si->next = apkenv_freelist;
	apkenv_freelist = si;
}

/* For a given PC, find the .so that it belongs to.
 * Returns the base address of the .ARM.exidx section
 * for that .so, and the number of 8-byte entries
 * in that section (via *pcount).
 *
 * Intended to be called by libc's __gnu_Unwind_Find_exidx().
 *
 * This function is exposed via dlfcn.c and libdl.so.
 */
#if defined(__arm__)
_Unwind_Ptr bionic_dl_unwind_find_exidx(_Unwind_Ptr pc, int *pcount)
{
	soinfo *si = apkenv_find_containing_library((const void *)pc);
	if (si && si->ARM_exidx_count) {
		*pcount = si->ARM_exidx_count;
		return (_Unwind_Ptr)(si->base + (uint64_t)si->ARM_exidx);
	}
	*pcount = 0;
	return NULL;
}

/* The glibc version sees only the libraries that glibc loaded, so the unwinder of an app library does not find its own exception table. */
_Unwind_Ptr __real___gnu_Unwind_Find_exidx(_Unwind_Ptr pc, int *pcount);

/* The option --wrap connects the copy of the unwinder in this library to this function. */
_Unwind_Ptr __wrap___gnu_Unwind_Find_exidx(_Unwind_Ptr pc, int *pcount)
{
	_Unwind_Ptr exidx = bionic_dl_unwind_find_exidx(pc, pcount);
	return exidx ? exidx : __real___gnu_Unwind_Find_exidx(pc, pcount);
}

_Unwind_Ptr bionic___gnu_Unwind_Find_exidx(_Unwind_Ptr pc, int *pcount) __attribute__((alias("__wrap___gnu_Unwind_Find_exidx")));

#ifdef HAVE_GCC_EH
/* The header of GCC defines these names as macros on ARM, but libc.so exports them as functions. */
struct _Unwind_Context;
int _Unwind_VRS_Get(struct _Unwind_Context *context, int class, uint32_t reg, int representation, void *value);
int _Unwind_VRS_Set(struct _Unwind_Context *context, int class, uint32_t reg, int representation, void *value);

uint32_t bionic__Unwind_GetGR(struct _Unwind_Context *context, int reg)
{
	uint32_t value = 0;
	_Unwind_VRS_Get(context, 0, reg, 0, &value);
	return value;
}

void bionic__Unwind_SetGR(struct _Unwind_Context *context, int reg, uint32_t value)
{
	_Unwind_VRS_Set(context, 0, reg, 0, &value);
}

uint32_t bionic__Unwind_GetIP(struct _Unwind_Context *context)
{
	return bionic__Unwind_GetGR(context, 15) & ~1u;
}

uint32_t bionic__Unwind_GetIPInfo(struct _Unwind_Context *context, int *ip_before_insn)
{
	*ip_before_insn = 0;
	return bionic__Unwind_GetIP(context);
}

void bionic__Unwind_SetIP(struct _Unwind_Context *context, uint32_t value)
{
	bionic__Unwind_SetGR(context, 15, value | (bionic__Unwind_GetGR(context, 15) & 1));
}
#endif
#elif defined(DLFO_STRUCT_HAS_EH_DBASE)
int __real__dl_find_object(void *pc, struct dl_find_object *result);

/* The option --wrap connects the copy of the unwinder in this library to this function. */
int __wrap__dl_find_object(void *pc, struct dl_find_object *result)
{
	soinfo *si = apkenv_find_containing_library(pc);
	if (!si)
		return __real__dl_find_object(pc, result);

	for (size_t i = 0; i < si->phnum; i++) {
		if (si->phdr[i].p_type == PT_GNU_EH_FRAME) {
			*result = (struct dl_find_object){
				.dlfo_map_start = (void *)si->base,
				.dlfo_map_end = (void *)(si->base + si->size),
				.dlfo_eh_frame = (void *)(si->base + si->phdr[i].p_vaddr),
			};
			return 0;
		}
	}
	return -1;
}
#endif

/* Here, we only have to provide a callback to iterate across all the
 * loaded libraries. gcc_eh does the rest. We also use this ourselves,
 * so compile this even on 32bit arm */
struct host_iteration {
	int (*cb)(struct dl_phdr_info *info, size_t size, void *data);
	void *data;
	unsigned long long adds, subs;
};

static int apkenv_read_host_counters(struct dl_phdr_info *info, size_t size, void *data)
{
	struct host_iteration *host = data;
	host->adds = info->dlpi_adds;
	host->subs = info->dlpi_subs;
	return 1;
}

static int apkenv_visit_host_library(struct dl_phdr_info *info, size_t size, void *data)
{
	const struct host_iteration *host = data;
	struct dl_phdr_info sum = *info;
	sum.dlpi_adds = host->adds;
	sum.dlpi_subs = host->subs;
	return host->cb(&sum, sizeof(sum), host->data);
}

int bionic_dl_iterate_phdr(int (*cb)(struct dl_phdr_info *info, size_t size, void *data),
			   void *data)
{
	struct host_iteration host = { .cb = cb, .data = data };
	int rv = 0;

	dl_iterate_phdr(apkenv_read_host_counters, &host);
	apkenv_lock();
	apkenv_update_guest_debug();
	/* Unwinders keep a cache until a counter changes, so each entry must have the same sum of both linkers.
	 * The host can load a library during this call. The old sum makes the next call different. */
	host.adds += apkenv_load_count;
	host.subs += apkenv_unload_count;
	for (soinfo *si = apkenv_solist; si != NULL; si = si->next) {
		if (si->phdr == NULL)
			continue;
		struct dl_phdr_info dl_info = {
			.dlpi_addr = si->base,
			.dlpi_name = si->fullpath,
			.dlpi_phdr = si->phdr,
			.dlpi_phnum = si->phnum,
			.dlpi_adds = host.adds,
			.dlpi_subs = host.subs,
			.dlpi_tls_modid = si->tls_module_id,
			.dlpi_tls_data = si->tls_module_id ? __tls_find_block(si->tls_module_id) : NULL,
		};
		if ((rv = cb(&dl_info, sizeof(struct dl_phdr_info), data)) != 0)
			break;
	}
	apkenv_unlock();

	if (rv)
		return rv;
	else
		return dl_iterate_phdr(apkenv_visit_host_library, &host);
}

static inline bool is_gnu_hash(soinfo *si)
{
	return (si->flags & FLAG_GNU_HASH);
}

static uint32_t apkenv_sysvhash(struct symbol_name *symbol_name);

uint32_t apkenv_sysvhash_of(const char *name)
{
	return apkenv_sysvhash(&(struct symbol_name){ .name = name });
}

static uint32_t apkenv_sysvhash(struct symbol_name *symbol_name)
{
	if(!symbol_name->has_sysv_hash) {
		const unsigned char *name = (const unsigned char *)symbol_name->name;
		uint32_t h = 0, g;

		while (*name) {
			h = (h << 4) + *name++;
			g = h & 0xf0000000;
			h ^= g;
			h ^= g >> 24;
		}

		symbol_name->sysv_hash = h;
		symbol_name->has_sysv_hash = true;
	}

	return symbol_name->sysv_hash;
}

static uint32_t apkenv_gnuhash(struct symbol_name *symbol_name)
{
	if(!symbol_name->has_gnu_hash) {
		uint32_t h = 5381;
		const unsigned char* name = (const unsigned char *)(symbol_name->name);
		while (*name != 0) {
			h += (h << 5) + *name++; // h*33 + c = h + h * 32 + c = h + h << 5 + c
		}

		symbol_name->gnu_hash = h;
		symbol_name->has_gnu_hash = true;
	}

	return symbol_name->gnu_hash;
}

static bool is_symbol_global_and_defined(const soinfo *si, const ElfW(Sym) *s) {
	/* only concern ourselves with global and weak symbol definitions */
	if (ELF_ST_BIND(s->st_info) == STB_GLOBAL ||
	    ELF_ST_BIND(s->st_info) == STB_WEAK) {
		return s->st_shndx != SHN_UNDEF;
	} else if (ELF_ST_BIND(s->st_info) != STB_LOCAL) {
		WARN("unexpected ST_BIND value: %d for '%s' in '%s'",
		     ELF_ST_BIND(s->st_info), si->strtab + s->st_name, si->name);
	}

	return false;
}

/* The version that a reference of the library needs, if there is one. */
static void apkenv_set_version(const soinfo *si, size_t index, struct symbol_name *symbol)
{
	ElfW(Versym) version = si->versym ? si->versym[index] & VERSYM_VERSION : 0;
	if (version <= VER_NDX_GLOBAL)
		return;

	const char *need = si->verneed;
	for (size_t i = 0; i < si->verneed_count; i++) {
		const ElfW(Verneed) *entry = (const ElfW(Verneed) *)need;
		const char *aux = need + entry->vn_aux;
		for (size_t j = 0; j < entry->vn_cnt; j++) {
			const ElfW(Vernaux) *aux_entry = (const ElfW(Vernaux) *)aux;
			if ((aux_entry->vna_other & VERSYM_VERSION) == version) {
				symbol->version = si->strtab + aux_entry->vna_name;
				symbol->version_hash = aux_entry->vna_hash;
				return;
			}
			aux += aux_entry->vna_next;
		}
		need += entry->vn_next;
	}

	const char *def = si->verdef;
	for (size_t i = 0; i < si->verdef_count; i++) {
		const ElfW(Verdef) *entry = (const ElfW(Verdef) *)def;
		if (!(entry->vd_flags & VER_FLG_BASE) && (entry->vd_ndx & VERSYM_VERSION) == version) {
			symbol->version = si->strtab + ((const ElfW(Verdaux) *)(def + entry->vd_aux))->vda_name;
			symbol->version_hash = entry->vd_hash;
			return;
		}
		def += entry->vd_next;
	}
}

static bool apkenv_version_matches(const soinfo *si, uint32_t index, const struct symbol_name *symbol)
{
	if (!si->versym)
		return true;
	if (!symbol->version)
		return !(si->versym[index] & VERSYM_HIDDEN);

	ElfW(Versym) version = VER_NDX_GLOBAL; // for a library that does not define the version
	const char *def = si->verdef;
	for (size_t i = 0; i < si->verdef_count; i++) {
		const ElfW(Verdef) *entry = (const ElfW(Verdef) *)def;
		if (!(entry->vd_flags & VER_FLG_BASE) && entry->vd_hash == symbol->version_hash &&
		    !strcmp(symbol->version, si->strtab + ((const ElfW(Verdaux) *)(def + entry->vd_aux))->vda_name)) {
			version = entry->vd_ndx & VERSYM_VERSION;
			break;
		}
		def += entry->vd_next;
	}
	return version == (si->versym[index] & VERSYM_VERSION);
}

static ElfW(Sym) * apkenv__elf_lookup_sysv(soinfo *si, struct symbol_name *symbol_name)
{
	const char *name = symbol_name->name;
	uint32_t hash = apkenv_sysvhash(symbol_name);

	TRACE_TYPE(LOOKUP, "SEARCH %s in %s@%p h=%x(elf) %zd",
	           name, si->name, (void *)si->base, hash, hash % si->nbucket);

	for (uint32_t n = si->bucket[hash % si->nbucket]; n != 0; n = si->chain[n]) {
		ElfW(Sym) *s = si->symtab + n;
		if (!strcmp(si->strtab + s->st_name, name) && is_symbol_global_and_defined(si, s) && apkenv_version_matches(si, n, symbol_name)) {
			TRACE_TYPE(LOOKUP, "FOUND %s in %s (%p) %zd",
			           name, si->name, (void *)(s->st_value), (size_t)(s->st_size));
			return s;
		}
	}

	TRACE_TYPE(LOOKUP, "NOT FOUND %s in %s@%p h=%x(elf) %zd",
	           symbol_name->name, si->name, (void *)si->base, hash, hash % si->nbucket);

	return NULL;
}

static ElfW(Sym) * apkenv__elf_lookup_gnu(soinfo *si, struct symbol_name *symbol_name)
{
	const char *name = symbol_name->name;
	uint32_t hash = apkenv_gnuhash(symbol_name);
	uint32_t h2 = hash >> si->gnu_shift2;
	uint32_t bloom_mask_bits = sizeof(ElfW(Addr))*8;
	uint32_t word_num = (hash / bloom_mask_bits) & si->gnu_maskwords;
	ElfW(Addr) bloom_word = si->gnu_bloom_filter[word_num];

	TRACE_TYPE(LOOKUP, "SEARCH %s in %s@%p h=%x(gnu) %zd",
	           name, si->name, (void *)si->base, hash, hash % si->nbucket);

	// test against bloom filter
	if ((1 & (bloom_word >> (hash % bloom_mask_bits)) & (bloom_word >> (h2 % bloom_mask_bits))) == 0)
		return NULL;

	// bloom test says "probably yes"...
	uint32_t n = si->bucket[hash % si->nbucket];
	if (n == 0)
		return NULL;

	do {
		ElfW(Sym)* s = si->symtab + n;
		if (((si->chain[n] ^ hash) >> 1) == 0 &&
		    strcmp(si->strtab + s->st_name, name) == 0 &&
		    is_symbol_global_and_defined(si, s) && apkenv_version_matches(si, n, symbol_name)) {
			TRACE_TYPE(LOOKUP, "FOUND %s in %s (%p) %zd",
			           name, si->name, (void *)(s->st_value), (size_t)(s->st_size));
			return s;
		}
	} while ((si->chain[n++] & 1) == 0);

	TRACE_TYPE(LOOKUP, "NOT FOUND %s in %s@%p h=%x(gnu) %zd",
	           symbol_name->name, si->name, (void *)si->base, hash, hash % si->nbucket);

	return NULL;
}

static ElfW(Sym) * apkenv__elf_lookup(soinfo *si, struct symbol_name *symbol_name)
{
	return is_gnu_hash(si) ? apkenv__elf_lookup_gnu(si, symbol_name) : apkenv__elf_lookup_sysv(si, symbol_name);
}

static const struct soinfo_list *apkenv_scope;

/* The global group comes first, then the libraries of the dlopen call in breadth-first order. */
static ElfW(Sym) *apkenv_lookup_in_scope(soinfo *si, size_t index, soinfo **owner)
{
	ElfW(Sym) *s = &si->symtab[index];
	struct symbol_name symbol = { .name = si->strtab + s->st_name };
	/* A search in the library itself gives the same definition. */
	ElfW(Sym) *own = is_symbol_global_and_defined(si, s) ? s : NULL;

	*owner = si;
	apkenv_set_version(si, index, &symbol);
	if (si->symbolic && (s = apkenv__elf_lookup(si, &symbol)))
		return s;
	for (size_t i = 0; i < apkenv_scope->count; i++) {
		if (own && apkenv_scope->items[i] == si)
			return own;
		if ((s = apkenv__elf_lookup(apkenv_scope->items[i], &symbol))) {
			*owner = apkenv_scope->items[i];
			return s;
		}
	}
	return NULL;
}

static bool apkenv_is_member(const struct android_namespace_t *ns, const soinfo *si)
{
	if (si->primary_namespace == ns)
		return true;
	for (size_t i = 0; i < si->secondary_namespace_count; i++) {
		if (si->secondary_namespaces[i] == ns)
			return true;
	}
	return false;
}

/* A library of a namespace also sees its dependencies in other namespaces, but not the dependencies of those. */
static bool apkenv_is_visible(const struct android_namespace_t *ns, const soinfo *si)
{
	if (apkenv_is_member(ns, si))
		return true;
	for (size_t i = 0; i < si->parents.count; i++) {
		if (si->parents.items[i]->primary_namespace == ns)
			return true;
	}
	return false;
}

/* Breadth-first, as each library comes before its dependencies. */
static void apkenv_collect_dependencies(soinfo *root, struct soinfo_list *list)
{
	static uint32_t walk;
	size_t first = list->count;

	walk++;
	root->walk = walk;
	list_add(list, root);
	for (size_t i = first; i < list->count; i++) {
		const struct soinfo_list *children = &list->items[i]->children;
		for (size_t j = 0; j < children->count; j++) {
			if (children->items[j]->walk != walk) {
				children->items[j]->walk = walk;
				if (apkenv_is_visible(root->primary_namespace, children->items[j]))
					list_add(list, children->items[j]);
			}
		}
	}
}

static ElfW(Sym) *apkenv_lookup_in_group(soinfo *root, const soinfo *after, soinfo **found, struct symbol_name *symbol)
{
	struct soinfo_list list = { 0 };
	ElfW(Sym) *s = NULL;

	apkenv_collect_dependencies(root, &list);
	for (size_t i = 0; !s && i < list.count; i++) {
		if (after) {
			if (list.items[i] == after)
				after = NULL;
		} else if ((s = apkenv__elf_lookup(list.items[i], symbol))) {
			*found = list.items[i];
		}
	}
	free(list.items);
	return s;
}

/* This is used by dlsym(). It searches a library and its dependencies in breadth-first order. */
ElfW(Sym) *apkenv_lookup_in_library(soinfo **found, struct symbol_name *symbol)
{
	return apkenv_lookup_in_group(*found, NULL, found, symbol);
}

/* RTLD_DEFAULT, or RTLD_NEXT with a library to start after. Code of the host is not in a group, so it sees all the libraries. */
ElfW(Sym) *apkenv_lookup(struct symbol_name *symbol, soinfo **found, soinfo *caller, bool next)
{
	ElfW(Sym) *s;

	for (soinfo *si = next && caller ? caller->next : apkenv_solist; si; si = si->next) {
		if ((!caller || ((si->rtld_flags & RTLD_GLOBAL) && apkenv_is_member(caller->primary_namespace, si))) &&
		    (s = apkenv__elf_lookup(si, symbol))) {
			*found = si;
			return s;
		}
	}
	return caller ? apkenv_lookup_in_group(caller->group_root, next ? caller : NULL, found, symbol) : NULL;
}

/* A resolver of the library selects the implementation. */
ElfW(Addr) apkenv_call_ifunc_resolver(ElfW(Addr) resolver)
{
#if defined(__aarch64__)
	struct { unsigned long size, hwcap, hwcap2; } arg = { sizeof(arg), getauxval(AT_HWCAP), getauxval(AT_HWCAP2) };
	return ((ElfW(Addr) (*)(uint64_t, void *))resolver)(arg.hwcap | (1ULL << 62), &arg);
#elif defined(__arm__)
	return ((ElfW(Addr) (*)(unsigned long))resolver)(getauxval(AT_HWCAP));
#else
	return ((ElfW(Addr) (*)(void))resolver)();
#endif
}

ElfW(Addr) apkenv_symbol_address(const soinfo *si, const ElfW(Sym) *sym)
{
	ElfW(Addr) addr = si->base + sym->st_value;
	return ELF_ST_TYPE(sym->st_info) == STT_GNU_IFUNC ? apkenv_call_ifunc_resolver(addr) : addr;
}

static bool apkenv_contains(const soinfo *si, const void *addr)
{
	ElfW(Addr) offset = (ElfW(Addr))addr - si->base;
	if (offset >= si->size)
		return false;
	for (size_t i = 0; i < si->phnum; i++) {
		if (si->phdr[i].p_type == PT_LOAD && offset - si->phdr[i].p_vaddr < si->phdr[i].p_memsz)
			return true;
	}
	return false;
}

soinfo *apkenv_find_containing_library(const void *addr)
{
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if (apkenv_contains(si, addr))
			return si;
	}
	return NULL;
}

/* Includes the space between and after the segments. */
soinfo *apkenv_find_library_at(const void *addr)
{
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if ((ElfW(Addr))addr - si->base < si->size)
			return si;
	}
	return NULL;
}

static bool symbol_matches_soaddr(const ElfW(Sym)* sym, ElfW(Addr) soaddr) {
	return sym->st_shndx != SHN_UNDEF &&
	       ELF_ST_TYPE(sym->st_info) != STT_TLS &&
	       soaddr >= sym->st_value &&
	       soaddr < sym->st_value + sym->st_size;
}

ElfW(Sym) * apkenv_find_containing_symbol_sysv(const void *addr, soinfo *si)
{
	ElfW(Addr) soaddr = (ElfW(Addr))(addr) - si->base;

	/* Search the library's symbol table for any defined symbol which
	 * contains this address */
	for (size_t i = 0; i < si->nchain; i++) {
		ElfW(Sym) *sym = &si->symtab[i];

		if (symbol_matches_soaddr(sym, soaddr)) {
			return sym;
		}
	}

	return NULL;
}

ElfW(Sym) * apkenv_find_containing_symbol_gnu(const void *addr, soinfo *si)
{
	ElfW(Addr) soaddr = (ElfW(Addr))(addr) - si->base;

	for (size_t i = 0; i < si->nbucket; ++i) {
		uint32_t n = si->bucket[i];

		if (n == 0) {
			continue;
		}

		do {
			ElfW(Sym)* sym = si->symtab + n;
			if (symbol_matches_soaddr(sym, soaddr)) {
				return sym;
			}
		} while ((si->chain[n++] & 1) == 0);
	}

	return NULL;
}

ElfW(Sym) * apkenv_find_containing_symbol(const void *addr, soinfo *si)
{
	return is_gnu_hash(si) ? apkenv_find_containing_symbol_gnu(addr, si) : apkenv_find_containing_symbol_sysv(addr, si);
}

#if 0
static void dump(soinfo *si)
{
	ElfW(Sym) *s = si->symtab;
	unsigned n;

	for(n = 0; n < si->nchain; n++) {
		TRACE("%5d %04d> %016lx: %02x %04x %016lx %016lx %s\n", apkenv_pid, n, s,
		       s->st_info, s->st_shndx, s->st_value, s->st_size,
		       si->strtab + s->st_name);
		s++;
	}
}
#endif

#define SOPATH_MAX 8

static const char *apkenv_sopaths[SOPATH_MAX + 1] = {
	"/vendor/lib",
	"/system/lib",
	/* APKENV_PREFIX "/lib/" APKENV_TARGET "/bionic/", */
#ifdef APKENV_LOCAL_BIONIC_PATH
	APKENV_LOCAL_BIONIC_PATH,
#endif
};

int apkenv_add_sopath(const char *path)
{
	int i;
	for (i = 0; i < SOPATH_MAX; i++) {
		if (apkenv_sopaths[i] == NULL) {
			apkenv_sopaths[i] = path;
			return 0;
		}

		if (strcmp(path, apkenv_sopaths[i]) == 0)
			return 0;
	}

	ERROR("too many apkenv_sopaths\n");
	return -1;
}

static int apkenv__open_lib(const char *name)
{
	int fd;
	struct stat filestat;

	TRACE("[ %5d apkenv__open_lib called with %s ]\n", apkenv_pid, name);

	if ((stat(name, &filestat) >= 0) && S_ISREG(filestat.st_mode)) {
		if ((fd = open(name, O_RDONLY | O_CLOEXEC)) >= 0)
			return fd;
	}

	return -1;
}

static bool apkenv_read_fully(int fd, void *buf, size_t size, off_t offset)
{
	size_t done = 0;
	while (done < size) {
		ssize_t n = pread(fd, (char *)buf + done, size - done, offset + done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		done += n;
	}
	return true;
}

#define ZIP_SEPARATOR "!/"
#define ZIP_END_SIZE 22
#define ZIP_ENTRY_SIZE 46
#define ZIP_LOCAL_SIZE 30

static uint32_t apkenv_zip_number(const unsigned char *data, int size)
{
	uint32_t value = 0;
	for (int i = 0; i < size; i++)
		value |= (uint32_t)data[i] << 8 * i;
	return value;
}

/* Returns the offset of the data, or -1 if the entry is absent, compressed or not page-aligned. */
static off64_t apkenv_find_zip_entry(int fd, off64_t file_size, const char *name)
{
	const size_t tail_size = file_size < ZIP_END_SIZE + UINT16_MAX ? file_size : ZIP_END_SIZE + UINT16_MAX;
	const size_t name_length = strlen(name);
	unsigned char local[ZIP_LOCAL_SIZE];
	unsigned char *directory = NULL;
	off64_t result = -1;

	unsigned char *tail = malloc(tail_size);
	if (!tail || tail_size < ZIP_END_SIZE || !apkenv_read_fully(fd, tail, tail_size, file_size - tail_size))
		goto out;
	size_t end = tail_size - ZIP_END_SIZE;
	while (end && memcmp(tail + end, "PK\5\6", 4))
		end--;
	if (memcmp(tail + end, "PK\5\6", 4))
		goto out;

	const size_t size = apkenv_zip_number(tail + end + 12, 4);
	const off64_t start = apkenv_zip_number(tail + end + 16, 4);
	if (start > file_size || (off64_t)size > file_size - start || !(directory = malloc(size)) || !apkenv_read_fully(fd, directory, size, start))
		goto out;
	for (size_t used = 0; size - used >= ZIP_ENTRY_SIZE;) {
		const unsigned char *entry = directory + used;
		const size_t length = apkenv_zip_number(entry + 28, 2);
		const size_t total = ZIP_ENTRY_SIZE + length + apkenv_zip_number(entry + 30, 2) + apkenv_zip_number(entry + 32, 2);
		if (memcmp(entry, "PK\1\2", 4) || total > size - used)
			break;
		used += total;
		if (length != name_length || memcmp(entry + ZIP_ENTRY_SIZE, name, length))
			continue;
		const off64_t header = apkenv_zip_number(entry + 42, 4);
		if (!apkenv_zip_number(entry + 10, 2) && apkenv_read_fully(fd, local, sizeof(local), header) && !memcmp(local, "PK\3\4", 4))
			result = header + ZIP_LOCAL_SIZE + apkenv_zip_number(local + 26, 2) + apkenv_zip_number(local + 28, 2);
		break;
	}
	if (result % PAGE_SIZE)
		result = -1;

out:
	free(directory);
	free(tail);
	return result;
}

/* Opens a regular file, or an entry of a zip file: "file.zip!/directory/entry". */
static int apkenv_open_path(const char *path, off64_t *offset)
{
	char zip_path[PATH_MAX];
	struct stat64 info;

	const char *separator = strstr(path, ZIP_SEPARATOR);
	if (separator && (size_t)(separator - path) < sizeof(zip_path)) {
		memcpy(zip_path, path, separator - path);
		zip_path[separator - path] = 0;
		int fd = apkenv__open_lib(zip_path);
		if (fd >= 0) {
			if (!fstat64(fd, &info) && (*offset = apkenv_find_zip_entry(fd, info.st_size, separator + strlen(ZIP_SEPARATOR))) >= 0)
				return fd;
			close(fd);
		}
	}
	*offset = 0;
	return apkenv__open_lib(path);
}

static bool apkenv_is_in_library_path(const char *directory)
{
	for (const char **path = apkenv_ldpaths; *path; path++) {
		char pattern[PATH_MAX];
		char prefix[PATH_MAX];
		size_t length = strcspn(*path, "*");
		if (length >= sizeof(prefix))
			continue;
		memcpy(prefix, *path, length);
		prefix[length] = 0;
		if (realpath(prefix, pattern)) {
			size_t used = strlen(pattern);
			// a path that ends before the wildcard with "/" must keep it
			if ((*path)[length] && length > 1 && (*path)[length - 1] == '/' && used + 1 < sizeof(pattern))
				pattern[used++] = '/';
			if (apkenv_strlcpy(pattern + used, *path + length, sizeof(pattern) - used) >= sizeof(pattern) - used)
				continue;
		} else if (apkenv_strlcpy(pattern, *path, sizeof(pattern)) >= sizeof(pattern)) {
			continue;
		}
		if (!fnmatch(pattern, directory, 0))
			return true;
	}
	return false;
}

/* Returns the entry of a DT_RUNPATH at *runpath, without the variables, and moves *runpath to the next one. */
static bool apkenv_next_runpath(const soinfo *si, const char **runpath, char *buf, size_t size)
{
	static const struct {
		const char *name;
		const char *value;
	} variables[] = {
		{ "$ORIGIN", NULL }, { "${ORIGIN}", NULL },
		{ "$LIB", sizeof(void *) == 8 ? "lib64" : "lib" }, { "${LIB}", sizeof(void *) == 8 ? "lib64" : "lib" },
	};
	const char *p = *runpath;
	size_t used = 0;

	if (!p || !*p)
		return false;
	while (*p && *p != ':' && used + 1 < size) {
		size_t i, length = 0;
		for (i = 0; i < sizeof(variables) / sizeof(*variables); i++) {
			length = strlen(variables[i].name);
			if (!strncmp(p, variables[i].name, length))
				break;
		}
		if (i == sizeof(variables) / sizeof(*variables)) {
			buf[used++] = *p++;
			continue;
		}
		const char *value = variables[i].value;
		size_t value_length = value ? strlen(value) : strrchr(si->fullpath, '/') ? (size_t)(strrchr(si->fullpath, '/') - si->fullpath) : 0;
		if (value_length >= size - used)
			break;
		memcpy(buf + used, value ? value : si->fullpath, value_length);
		used += value_length;
		p += length;
	}
	buf[used] = 0;
	p += strcspn(p, ":");
	*runpath = *p ? p + 1 : p;
	return true;
}

static int apkenv_open_in(const char *directory, const char *name, char *fullpath, off64_t *offset)
{
	int n = format_buffer(fullpath, SOINFO_NAME_LEN, "%s/%s", directory, name);
	if (n < 0 || n >= SOINFO_NAME_LEN) {
		WARN("Ignoring very long library path: %s/%s\n", directory, name);
		return -1;
	}
	return apkenv_open_path(fullpath, offset);
}

/* Only a library in the library path, or in the DT_RUNPATH of a library that the shim loaded, is for the shim. The host loads the others. */
static int apkenv_open_library(const char *name, const soinfo *needed_by, char *fullpath, off64_t *offset)
{
	const char *runpath = needed_by ? needed_by->runpath : NULL;
	char directory[PATH_MAX];
	int fd;

	const char *slash = strrchr(name, '/');
	if (slash) {
		char path[PATH_MAX];
		size_t length = slash == name ? 1 : slash - name;
		if (length >= sizeof(path) || strlen(name) >= SOINFO_NAME_LEN)
			return -1;
		memcpy(path, name, length);
		path[length] = 0;
		if (realpath(path, directory)) {
			bool ours = apkenv_is_in_library_path(directory);
			char entry[PATH_MAX];
			while (!ours && apkenv_next_runpath(needed_by, &runpath, entry, sizeof(entry)))
				ours = realpath(entry, path) && !strcmp(path, directory);
			if (ours && (fd = apkenv_open_path(name, offset)) >= 0) {
				strcpy(fullpath, name);
				return fd;
			}
		}
	}

	for (const char **path = apkenv_ldpaths; *path; path++) {
		if ((fd = apkenv_open_in(*path, name, fullpath, offset)) >= 0)
			return fd;
	}

	while (!slash && apkenv_next_runpath(needed_by, &runpath, directory, sizeof(directory))) {
		if ((fd = apkenv_open_in(directory, name, fullpath, offset)) >= 0)
			return fd;
	}

	for (const char **path = apkenv_sopaths; *path; path++) {
		if ((fd = apkenv_open_in(*path, name, fullpath, offset)) >= 0)
			return fd;
	}

	return -1;
}

static void apkenv_real_path(int fd, char *path, size_t size, bool is_in_zip)
{
	char link[32];
	char target[PATH_MAX + SOINFO_NAME_LEN];
	format_buffer(link, sizeof(link), "/proc/self/fd/%d", fd);
	ssize_t length = readlink(link, target, PATH_MAX);
	if (is_in_zip && length > 0) {
		const char *entry = strstr(path, ZIP_SEPARATOR);
		memcpy(target + length, entry, strlen(entry));
		length += strlen(entry);
	}
	if (length > 0 && (size_t)length < size && target[0] == '/') {
		memcpy(path, target, length);
		path[length] = 0;
	}
}

/* Returns the size of the memory from address 0 to the end of the last loadable segment, or 0 if there is none. */
static size_t apkenv_get_lib_extent(const ElfW(Ehdr) *ehdr, const ElfW(Phdr) *phdr)
{
	ElfW(Addr) max_vaddr = 0;

	for (int i = 0; i < ehdr->e_phnum; i++) {
		ElfW(Addr) end = phdr[i].p_vaddr + phdr[i].p_memsz;
		if (phdr[i].p_type != PT_LOAD)
			continue;
		if (phdr[i].p_filesz > phdr[i].p_memsz || end < phdr[i].p_vaddr)
			return 0;
		if (end > max_vaddr)
			max_vaddr = end;
	}

	return (max_vaddr + PAGE_SIZE - 1) & ~PAGE_MASK;
}

/* A data range below this size stays in the anonymous copy, because each mapping has a cost. */
#define MIN_FILE_MAPPING (16 * PAGE_SIZE)

/*
 * UEP refuses only executable mappings of a file. The pages before the first and after the last executable section
 * hold data, so the kernel can share them with the page cache. Returns false if the headers do not give a usable range.
 */
static bool apkenv_map_data_of_code_segment(int fd, off64_t file_offset, const ElfW(Ehdr) *ehdr, const ElfW(Phdr) *phdrs, int index, soinfo *si)
{
	const ElfW(Phdr) *phdr = &phdrs[index];
	struct stat info;
	ElfW(Addr) segment = phdr->p_vaddr & ~PAGE_MASK;
	ElfW(Addr) segment_end = phdr->p_vaddr + phdr->p_filesz;
	ElfW(Addr) first = segment_end, last = phdr->p_vaddr;
	ElfW(Addr) dynamic = 0;
	bool valid = false;

	if (si->code_start || (phdr->p_flags & (PF_X | PF_W)) != PF_X || phdr->p_filesz != phdr->p_memsz)
		return false;
	if ((phdr->p_vaddr ^ phdr->p_offset) & PAGE_MASK)
		return false;
	if (!ehdr->e_shoff || !ehdr->e_shnum || ehdr->e_shentsize != sizeof(ElfW(Shdr)))
		return false;
	/* access after the end of the file causes SIGBUS */
	if (fstat(fd, &info) || (uint64_t)file_offset + phdr->p_offset + phdr->p_filesz > (uint64_t)info.st_size)
		return false;

	for (int i = 0; i < ehdr->e_phnum; i++)
		if (phdrs[i].p_type == PT_DYNAMIC)
			dynamic = phdrs[i].p_vaddr;

	size_t size = ehdr->e_shnum * sizeof(ElfW(Shdr));
	ElfW(Shdr) *sections = malloc(size);
	if (!sections || !apkenv_read_fully(fd, sections, size, file_offset + ehdr->e_shoff)) {
		free(sections);
		return false;
	}
	for (int i = 0; i < ehdr->e_shnum; i++) {
		const ElfW(Shdr) *section = &sections[i];
		/* Android uses the same check to find section headers that do not describe the file */
		valid |= section->sh_type == SHT_DYNAMIC && section->sh_addr == dynamic;
		if ((section->sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) != (SHF_ALLOC | SHF_EXECINSTR))
			continue;
		if (section->sh_addr < phdr->p_vaddr || section->sh_addr >= segment_end || section->sh_size > segment_end - section->sh_addr)
			continue;
		if (section->sh_addr < first)
			first = section->sh_addr;
		if (section->sh_addr + section->sh_size > last)
			last = section->sh_addr + section->sh_size;
	}
	free(sections);
	if (!valid || first >= last)
		return false;

	ElfW(Addr) code = first & ~PAGE_MASK;
	ElfW(Addr) code_end = (last + PAGE_SIZE - 1) & ~PAGE_MASK;
	if (code_end > segment_end)
		code_end = segment_end;
	if (code - segment < MIN_FILE_MAPPING)
		code = segment;
	if (segment_end - code_end < MIN_FILE_MAPPING)
		code_end = segment_end;

	off64_t offset = file_offset + (phdr->p_offset & ~PAGE_MASK);
	const int flags = MAP_PRIVATE | MAP_FIXED;
	if (code != segment && mmap((void *)(si->base + segment), code - segment, PROT_READ | PROT_WRITE, flags, fd, offset) == MAP_FAILED)
		code = segment;
	if (code_end != segment_end && mmap((void *)(si->base + code_end), segment_end - code_end, PROT_READ | PROT_WRITE, flags, fd, offset + (code_end - segment)) == MAP_FAILED)
		code_end = segment_end;
	if (code == segment && code_end == segment_end)
		return false;

	si->code_start = si->base + code;
	si->code_end = si->base + code_end;
	return true;
}

/* UEP refuses each unsigned file, so one refusal is sufficient for all later files of the process. */
static bool apkenv_can_execute_file(int fd)
{
	static bool is_refused;
	if (is_refused)
		return false;
	void *page = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
	is_refused = page == MAP_FAILED;
	if (!is_refused)
		munmap(page, PAGE_SIZE);
	return !is_refused;
}

/* The kernel can share the pages of the file. If it does not permit code from the file, map only data. */
static bool apkenv_map_segment(int fd, off64_t file_offset, const ElfW(Phdr) *phdr, const soinfo *si, bool can_execute)
{
	struct stat info;
	off64_t end = file_offset + phdr->p_offset + phdr->p_filesz;
	size_t in_page = phdr->p_vaddr & PAGE_MASK;
	const bool is_data = !(phdr->p_flags & PF_X) && phdr->p_filesz >= PAGE_SIZE;
	const bool has_code_and_more = phdr->p_flags & PF_X && phdr->p_filesz != phdr->p_memsz;
	if (can_execute ? has_code_and_more : !is_data)
		return false;
	/* access after the end of the file causes SIGBUS */
	if (((file_offset + phdr->p_offset) & PAGE_MASK) != in_page || fstat(fd, &info) || end > info.st_size)
		return false;
	return mmap((void *)(si->base + phdr->p_vaddr - in_page), phdr->p_filesz + in_page, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_FIXED, fd, file_offset + phdr->p_offset - in_page) != MAP_FAILED;
}

/*
 * UEP of a TV before Tizen 6 can refuse code in a mapping of an unsigned file, but it does not check anonymous memory.
 * The file mapping is the first choice because its clean pages stay in the page cache. The copy keeps the relocations.
 */
static int apkenv_protect_code(const soinfo *si, ElfW(Addr) start, ElfW(Addr) end, int prot)
{
	void *code = (void *)start;
	size_t size = ((end + PAGE_SIZE - 1) & ~PAGE_MASK) - start;
	if (!mprotect(code, size, prot))
		return 0;

	int refusal = errno;
	void *content = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (content == MAP_FAILED)
		return -1;
	memcpy(content, code, size);
	int error = mmap(code, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) == MAP_FAILED ? -1 : 0;
	if (!error) {
		memcpy(code, content, size);
		__builtin___clear_cache((char *)start, (char *)start + size);
		error = mprotect(code, size, prot);
	}
	int saved_errno = errno;
	munmap(content, size);
	errno = saved_errno;
	if (!error)
		INFO("'%s' runs from a copy, mprotect of the file gave: %s\n", si->name, strerror(refusal));
	return error;
}

static bool apkenv_protect_segments(const soinfo *si)
{
	for (size_t i = 0; i < si->phnum; i++) {
		const ElfW(Phdr) *phdr = &si->phdr[i];
		uint32_t flags = phdr->p_flags;
		if (phdr->p_type != PT_LOAD || (flags & (PF_W | PF_X)) == PF_W)
			continue;

		ElfW(Addr) start = si->base + (phdr->p_vaddr & ~PAGE_MASK);
		ElfW(Addr) end = si->base + phdr->p_vaddr + phdr->p_memsz;
		int prot = PROT_READ | (flags & PF_W ? PROT_WRITE : 0) | (flags & PF_X ? PROT_EXEC : 0);
		int error = 0;
		if (start <= si->code_start && si->code_end <= end && si->code_start) {
			if (start != si->code_start)
				error |= mprotect((void *)start, si->code_start - start, PROT_READ);
			if (end != si->code_end)
				error |= mprotect((void *)si->code_end, end - si->code_end, PROT_READ);
			start = si->code_start;
			end = si->code_end;
		}
#if HAS_OWN_THREAD_POINTER
		if (flags & PF_X && __tls_has_own_thread_pointer)
			__tls_change_thread_register((void *)start, (void *)end);
#endif
		if (flags & PF_X)
			__builtin___clear_cache((char *)start, (char *)end);
		error |= flags & PF_X ? apkenv_protect_code(si, start, end, prot) : mprotect((void *)start, end - start, prot);
		if (error) {
			DL_ERR("cannot protect a segment of '%s': %s", si->name, strerror(errno));
			return false;
		}
	}
	return true;
}

/* apkenv_load_segments
 *
 *     This function loads all the loadable (PT_LOAD) segments into memory
 *     at their appropriate memory offsets off the base address.
 *
 * Args:
 *     fd: Open file descriptor to the library to load.
 *     file_offset: Offset of the library in the file.
 *     ehdr: Pointer to the ELF header of the library.
 *     phdr: Pointer to the program headers of the library.
 *     si: ptr to soinfo struct describing the shared object.
 *
 * Returns:
 *     0 on success, -1 on failure.
 */
static int
apkenv_load_segments(int fd, off64_t file_offset, const ElfW(Ehdr) *ehdr, const ElfW(Phdr) *phdr, soinfo *si)
{
	ElfW(Addr) base = (ElfW(Addr))si->base;
	int cnt;
	size_t len;
	ElfW(Addr) tmp;
	unsigned char *pbase;
	unsigned char *extra_base;
	size_t extra_len;
	size_t total_sz = 0;
	const bool can_execute = apkenv_can_execute_file(fd);

	TRACE("[ %5d - Begin loading segments for '%s' @ 0x%016lx ]\n",
	      apkenv_pid, si->name, (intptr_t)si->base);
	/* Now go through all the PT_LOAD segments and map them into memory
	 * at the appropriate locations. */
	for (cnt = 0; cnt < ehdr->e_phnum; ++cnt, ++phdr) {
		if (phdr->p_type == PT_LOAD) {
			DEBUG_DUMP_PHDR(phdr, "PT_LOAD", apkenv_pid);
			/* we want to map in the segment on a page boundary */
			tmp = base + (phdr->p_vaddr & (~PAGE_MASK));
			/* add the # of bytes we masked off above to the total length. */
			len = phdr->p_filesz + (phdr->p_vaddr & PAGE_MASK);
			pbase = (unsigned char *)tmp;

			TRACE("[ %d - Trying to load segment from '%s' @ 0x%016lx "
			      "(0x%016lx). p_vaddr=0x%016lx p_offset=0x%016lx ]\n",
			      apkenv_pid, si->name,
			      tmp, len, phdr->p_vaddr, phdr->p_offset);
			if (len != 0) {
				/* Tizen UEP allows anonymous memory with code. */
				pbase = mmap((void *)tmp, len, PROT_READ | PROT_WRITE,
					     MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
				/* The segment stays writable for the relocations, see apkenv_protect_segments. */
				unsigned char *copy = pbase;
				size_t copy_len = len;
				const bool mapped = pbase != MAP_FAILED && apkenv_map_segment(fd, file_offset, phdr, si, can_execute);
				if (pbase != MAP_FAILED && !mapped && apkenv_map_data_of_code_segment(fd, file_offset, ehdr, phdr - cnt, cnt, si)) {
					copy = (unsigned char *)(uintptr_t)si->code_start;
					copy_len = si->code_end - si->code_start;
				}
				if (pbase != MAP_FAILED && !mapped && !apkenv_read_fully(fd, copy, copy_len, file_offset + (phdr->p_offset & (~PAGE_MASK)) + (copy - pbase)))
					pbase = MAP_FAILED;
				if (pbase == MAP_FAILED) {
					DL_ERR("%d failed to map segment from '%s' @ 0x%016lx (0x%016lx). "
					       "p_vaddr=0x%016lx p_offset=0x%016lx",
					       apkenv_pid, si->name,
					       tmp, len, phdr->p_vaddr, phdr->p_offset);
					goto fail;
				}

				/* If 'len' didn't end on page boundary, and it's a writable
				 * segment, zero-fill the rest. */
				if ((len & PAGE_MASK) && (phdr->p_flags & PF_W))
					memset((void *)(pbase + len), 0, PAGE_SIZE - (len & PAGE_MASK));
			}
			/* Check to see if we need to extend the map for this segment to
			 * cover the diff between filesz and memsz (i.e. for bss).
			 *
			 *  base           _+---------------------+  page boundary
			 *                  .                     .
			 *                  |                     |
			 *                  .                     .
			 *  pbase          _+---------------------+  page boundary
			 *                  |                     |
			 *                  .                     .
			 *  base + p_vaddr _|                     |
			 *                  . \          \        .
			 *                  . | filesz   |        .
			 *  pbase + len    _| /          |        |
			 *     <0 pad>      .            .        .
			 *  extra_base     _+------------|--------+  page boundary
			 *               /  .            .        .
			 *               |  .            .        .
			 *               |  +------------|--------+  page boundary
			 *  extra_len->  |  |            |        |
			 *               |  .            | memsz  .
			 *               |  .            |        .
			 *               \ _|            /        |
			 *                  .                     .
			 *                  |                     |
			 *                 _+---------------------+  page boundary
			 */
			if (len != 0)
				tmp = (ElfW(Addr))(((intptr_t)pbase + len + PAGE_SIZE - 1) & (~PAGE_MASK));

			if (tmp < (base + phdr->p_vaddr + phdr->p_memsz)) {
				extra_len = base + phdr->p_vaddr + phdr->p_memsz - tmp;
				TRACE("[ %5d - Need to extend segment from '%s' @ 0x%016lx "
				      "(0x%016lx) ]\n",
				      apkenv_pid, si->name, tmp, extra_len);
				/* map in the extra page(s) as anonymous into the range.
				 * This is probably not necessary as we already mapped in
				 * the entire region previously, but we just want to be
				 * sure.
				 */
				extra_base = mmap((void *)tmp, extra_len,
						  PROT_READ | PROT_WRITE,
						  MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS,
						  -1, 0);
				if (extra_base == MAP_FAILED) {
					DL_ERR("[ %5d - failed to extend segment from '%s' @ 0x%016lx"
					       " (0x%016lx) ]",
					       apkenv_pid, si->name, tmp,
					       extra_len);
					goto fail;
				}
				/* TODO: Check if we need to memset-0 this region.
				 * Anonymous mappings are zero-filled copy-on-writes, so we
				 * shouldn't need to. */
				TRACE("[ %5d - Segment from '%s' extended @ 0x%016lx "
				      "(0x%016lx)\n",
				      apkenv_pid, si->name, (uint64_t)extra_base,
				      extra_len);
			}

			/* set the len here to show the full extent of the segment we
			 * just loaded, mostly for debugging */
			len = (((intptr_t)base + phdr->p_vaddr + phdr->p_memsz +
				PAGE_SIZE - 1) &
			       (~PAGE_MASK)) -
			      (intptr_t)pbase;
			TRACE("[ %5d - Successfully loaded segment from '%s' @ 0x%016lx "
			      "(0x%016lx). p_vaddr=0x%016lx p_offset=0x%016lx\n",
			      apkenv_pid, si->name,
			      (uint64_t)pbase, len, phdr->p_vaddr, phdr->p_offset);
			total_sz += len;
		} else if (phdr->p_type == PT_DYNAMIC) {
			DEBUG_DUMP_PHDR(phdr, "PT_DYNAMIC", apkenv_pid);
			/* this segment contains the dynamic linking information */
			si->dynamic = (ElfW(Dyn) *)(base + phdr->p_vaddr);
		} else if (phdr->p_type == PT_GNU_RELRO) {
			if ((phdr->p_vaddr >= si->size) || ((phdr->p_vaddr + phdr->p_memsz) > si->size) || ((base + phdr->p_vaddr + phdr->p_memsz) < base)) {
				DL_ERR("%d invalid GNU_RELRO in '%s' "
				       "p_vaddr=0x%016lx p_memsz=0x%016lx",
				       apkenv_pid, si->name,
				       phdr->p_vaddr, phdr->p_memsz);
				goto fail;
			}
			si->gnu_relro_start = (ElfW(Addr))(base + phdr->p_vaddr);
			si->gnu_relro_len = (size_t)phdr->p_memsz;
		} else {
#if defined(__arm__)
			if (phdr->p_type == PT_ARM_EXIDX) {
				DEBUG_DUMP_PHDR(phdr, "PT_ARM_EXIDX", apkenv_pid);
				/* exidx entries (used for stack unwinding) are 8 bytes each.
				 */
				si->ARM_exidx = (ElfW(Addr) *)phdr->p_vaddr;
				si->ARM_exidx_count = phdr->p_memsz / 8;
			}
#endif
		}
	}

	/* Sanity check */
	if (total_sz > si->size) {
		DL_ERR("%5d - Total length (0x%016lx) of mapped segments from '%s' is "
		       "greater than what was allocated (0x%016lx). THIS IS BAD!",
		       apkenv_pid, total_sz, si->name, si->size);
		goto fail;
	}

	TRACE("[ %5d - Finish loading segments for '%s' @ 0x%016lx. "
	      "Total memory footprint: 0x%016lx bytes ]\n",
	      apkenv_pid, si->name,
	      si->base, si->size);
	return 0;

fail:
	return -1;
}

/* A dependency that cannot link, for example because it needs a library that only Android has. */
struct excluded_file {
	struct excluded_file *next;
	dev_t device;
	ino_t inode;
};

static bool apkenv_is_loading_program;

/* The libraries of a dlopen call that are not in the process yet, and the options of the call. */
struct load_request {
	int flags;
	const struct android_dlextinfo *ext;
	soinfo *caller;
	struct android_namespace_t *ns;
	void **host_handle;
	char *reserved_addr;
	size_t reserved_size;
	struct soinfo_list loaded;
	struct excluded_file *excluded;
	soinfo *unusable; // the library that did not link
};

struct elf_file {
	const char *name;
	int fd;
	off64_t offset; // of the library in the file
	off64_t size;	// of the file
	ElfW(Ehdr) ehdr;
	ElfW(Phdr) *phdr;
};

static const char *apkenv_machine_name(int machine)
{
	switch (machine) {
	case EM_386: return "EM_386";
	case EM_AARCH64: return "EM_AARCH64";
	case EM_ARM: return "EM_ARM";
	case EM_X86_64: return "EM_X86_64";
	default: return "EM_???";
	}
}

static bool apkenv_verify_elf_header(const struct elf_file *file)
{
	const ElfW(Ehdr) *ehdr = &file->ehdr;
	const unsigned char *ident = ehdr->e_ident;
	const int bits = sizeof(void *) * 8;

	if (memcmp(ident, ELFMAG, SELFMAG)) {
		DL_ERR("\"%s\" has bad ELF magic: %02x%02x%02x%02x", file->name, ident[0], ident[1], ident[2], ident[3]);
	} else if (ident[EI_CLASS] != ELFCLASS32 && ident[EI_CLASS] != ELFCLASS64) {
		DL_ERR("\"%s\" has unknown ELF class: %d", file->name, ident[EI_CLASS]);
	} else if (ident[EI_CLASS] != (bits == 64 ? ELFCLASS64 : ELFCLASS32)) {
		DL_ERR("\"%s\" is %d-bit instead of %d-bit", file->name, 96 - bits, bits);
	} else if (ident[EI_DATA] != ELFDATA2LSB) {
		DL_ERR("\"%s\" not little-endian: %d", file->name, ident[EI_DATA]);
	} else if (ehdr->e_type != ET_DYN) {
		DL_ERR("\"%s\" has unexpected e_type: %d", file->name, ehdr->e_type);
	} else if (ehdr->e_version != EV_CURRENT) {
		DL_ERR("\"%s\" has unexpected e_version: %d", file->name, ehdr->e_version);
	} else if (ehdr->e_machine != LINKER_ELF_MACHINE) {
		DL_ERR("\"%s\" is for %s (%d) instead of %s (%d)", file->name, apkenv_machine_name(ehdr->e_machine), ehdr->e_machine,
		       apkenv_machine_name(LINKER_ELF_MACHINE), LINKER_ELF_MACHINE);
	} else if (apkenv_target_sdk_version >= 26 && ehdr->e_shentsize != sizeof(ElfW(Shdr))) {
		DL_ERR("\"%s\" has unsupported e_shentsize: 0x%x (expected 0x%zx)", file->name, ehdr->e_shentsize, sizeof(ElfW(Shdr)));
	} else if (apkenv_target_sdk_version >= 26 && ehdr->e_shstrndx == 0) {
		DL_ERR("\"%s\" has invalid e_shstrndx", file->name);
	} else {
		return true;
	}
	return false;
}

static bool apkenv_check_file_range(const struct elf_file *file, ElfW(Addr) offset, size_t size, size_t alignment)
{
	uint64_t available = file->size - file->offset;
	return offset > 0 && offset < available && size <= available - offset && offset % alignment == 0;
}

static void *apkenv_read_table(const struct elf_file *file, ElfW(Addr) offset, size_t size)
{
	void *table = malloc(size);
	if (table && !apkenv_read_fully(file->fd, table, size, file->offset + offset)) {
		free(table);
		table = NULL;
	}
	return table;
}

static bool apkenv_verify_dynamic_section(const struct elf_file *file)
{
	const char *name = file->name;
	const int count = file->ehdr.e_shnum;
	const ElfW(Shdr) *dynamic = NULL;
	size_t offset = 0, filesz = 0;
	bool valid = false;

	if (count == 0) {
		DL_ERR("\"%s\" has no section headers", name);
		return false;
	}
	size_t size = count * sizeof(ElfW(Shdr));
	ElfW(Shdr) *sections = NULL;
	if (!apkenv_check_file_range(file, file->ehdr.e_shoff, size, alignof(ElfW(Shdr))) ||
	    !(sections = apkenv_read_table(file, file->ehdr.e_shoff, size))) {
		DL_ERR("\"%s\" has invalid shdr offset/size: %zu/%zu", name, (size_t)file->ehdr.e_shoff, size);
		return false;
	}

	for (int i = 0; i < count && !dynamic; i++) {
		if (sections[i].sh_type == SHT_DYNAMIC)
			dynamic = &sections[i];
	}
	for (int i = 0; i < file->ehdr.e_phnum; i++) {
		if (file->phdr[i].p_type == PT_DYNAMIC) {
			offset = file->phdr[i].p_offset;
			filesz = file->phdr[i].p_filesz;
		}
	}

	if (!dynamic) {
		DL_ERR("\"%s\" .dynamic section header was not found", name);
	} else if (offset != dynamic->sh_offset) {
		DL_ERR("\"%s\" .dynamic section has invalid offset: 0x%zx, expected to match PT_DYNAMIC offset: 0x%zx",
		       name, (size_t)dynamic->sh_offset, offset);
	} else if (filesz != dynamic->sh_size) {
		DL_ERR("\"%s\" .dynamic section has invalid size: 0x%zx, expected to match PT_DYNAMIC filesz: 0x%zx",
		       name, (size_t)dynamic->sh_size, filesz);
	} else if (dynamic->sh_link >= (unsigned)count) {
		DL_ERR("\"%s\" .dynamic section has invalid sh_link: %d", name, dynamic->sh_link);
	} else if (sections[dynamic->sh_link].sh_type != SHT_STRTAB) {
		DL_ERR("\"%s\" .dynamic section has invalid link(%d) sh_type: %d (expected SHT_STRTAB)",
		       name, dynamic->sh_link, sections[dynamic->sh_link].sh_type);
	} else if (!apkenv_check_file_range(file, dynamic->sh_offset, dynamic->sh_size, alignof(ElfW(Dyn)))) {
		DL_ERR("\"%s\" has invalid offset/size of .dynamic section", name);
	} else if (!apkenv_check_file_range(file, sections[dynamic->sh_link].sh_offset, sections[dynamic->sh_link].sh_size, 1)) {
		DL_ERR("\"%s\" has invalid offset/size of the .strtab section linked from .dynamic section", name);
	} else {
		valid = true;
	}
	free(sections);
	return valid;
}

static bool apkenv_read_elf(struct elf_file *file)
{
	ssize_t size;
	do {
		size = pread64(file->fd, &file->ehdr, sizeof(file->ehdr), file->offset);
	} while (size < 0 && errno == EINTR);
	if (size < 0) {
		DL_ERR("can't read file \"%s\": %s", file->name, strerror(errno));
		return false;
	}
	if (size != sizeof(file->ehdr)) {
		DL_ERR("\"%s\" is too small to be an ELF executable: only found %zd bytes", file->name, size);
		return false;
	}
	if (!apkenv_verify_elf_header(file))
		return false;

	size_t count = file->ehdr.e_phnum;
	if (count < 1 || count > 65536 / sizeof(ElfW(Phdr))) {
		DL_ERR("\"%s\" has invalid e_phnum: %zd", file->name, count);
		return false;
	}
	size_t phdr_size = count * sizeof(ElfW(Phdr));
	if (file->ehdr.e_phentsize != sizeof(ElfW(Phdr)) ||
	    !apkenv_check_file_range(file, file->ehdr.e_phoff, phdr_size, alignof(ElfW(Phdr))) ||
	    !(file->phdr = apkenv_read_table(file, file->ehdr.e_phoff, phdr_size))) {
		DL_ERR("\"%s\" has invalid phdr offset/size: %zu/%zu", file->name, (size_t)file->ehdr.e_phoff, phdr_size);
		return false;
	}
	if (apkenv_target_sdk_version < 26)
		return true;

	if (!apkenv_verify_dynamic_section(file))
		return false;
	for (size_t i = 0; i < count; i++) {
		if (file->phdr[i].p_type == PT_LOAD && (file->phdr[i].p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) {
			DL_ERR("\"%s\": W+E load segments are not allowed", file->name);
			return false;
		}
	}
	return true;
}

static void apkenv_unmap_library(soinfo *si)
{
	if (!si->base)
		return;
	if (si->mapped_by_caller)
		mmap((void *)si->base, si->size, PROT_NONE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	else
		munmap((void *)si->base, si->size);
}

static bool apkenv_reserve_address_space(struct load_request *request, soinfo *si, bool is_root)
{
	const uint64_t flags = request->ext ? request->ext->flags : 0;
	if (request->reserved_addr && (is_root || (flags & ANDROID_DLEXT_RESERVED_ADDRESS_RECURSIVE))) {
		if (si->size <= request->reserved_size) {
			si->base = (ElfW(Addr))request->reserved_addr;
			si->mapped_by_caller = true;
			request->reserved_addr += si->size;
			request->reserved_size -= si->size;
			return true;
		}
		if (!(flags & ANDROID_DLEXT_RESERVED_ADDRESS_HINT)) {
			DL_ERR("reserved address space %zd smaller than %zd bytes needed for \"%s\"", request->reserved_size, si->size, si->fullpath);
			return false;
		}
	}

	void *base = mmap(NULL, si->size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) {
		DL_ERR("cannot reserve 0x%zx bytes for \"%s\": %s", si->size, si->fullpath, strerror(errno));
		return false;
	}
	si->base = (ElfW(Addr))base;
	return true;
}

static void apkenv_discard_library(soinfo *si)
{
	apkenv_unmap_library(si);
	free(si->children.items);
	free(si->parents.items);
	apkenv_free_info(si);
}

/* Maps a library and reads its dynamic section. The dependencies and the relocations come later. */
static soinfo *apkenv_map_library(struct load_request *request, struct android_namespace_t *ns, const char *name, struct elf_file *file, const struct stat64 *info, bool is_root)
{
	soinfo *si = NULL;
	size_t size;

	if (!apkenv_read_elf(file))
		goto fail;

	if (!(size = apkenv_get_lib_extent(&file->ehdr, file->phdr))) {
		DL_ERR("\"%s\" has no loadable segments", file->name);
		goto fail;
	}

	const char *bname = strrchr(name, '/');
	if (!(si = apkenv_alloc_info(bname ? bname + 1 : name)))
		goto fail;

	si->primary_namespace = ns;
	apkenv_strlcpy(si->fullpath, file->name, sizeof(si->fullpath));
	si->file_device = info->st_dev;
	si->file_inode = info->st_ino;
	si->file_size = info->st_size;
	si->file_time = info->st_mtim;
	si->file_offset = file->offset;
	si->rtld_flags = request->flags & (RTLD_GLOBAL | RTLD_NODELETE);
	si->size = size;
	si->dynamic = (ElfW(Dyn) *)-1;

	if (!apkenv_reserve_address_space(request, si, is_root))
		goto fail;
	if (apkenv_load_segments(file->fd, file->offset, &file->ehdr, file->phdr, si) < 0)
		goto fail;

	/* Crash handlers do not run on the TV, so the kernel fault address and this line are the only way to find the library of a crash. */
	apkenv_notice("bionic linker: loaded %s at 0x%08lx, size 0x%lx\n", name, (unsigned long)si->base, (unsigned long)si->size);

	/* this might not be right. Technically, we don't even need this info
	 * once we go through 'apkenv_load_segments'. */
	si->phdr = (ElfW(Phdr) *)((unsigned char *)si->base + file->ehdr.e_phoff);
	si->phnum = file->ehdr.e_phnum;

	if (!apkenv_read_dynamic(si))
		goto fail;

	free(file->phdr);
	return si;

fail:
	if (si)
		apkenv_discard_library(si);
	free(file->phdr);
	return NULL;
}

extern struct override_map lib_override_map;

static soinfo *apkenv_find_loaded_name(const struct android_namespace_t *ns, const char *name)
{
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if (!strcmp(name, si->name) && apkenv_is_member(ns, si))
			return si;
	}
	return NULL;
}

static soinfo *apkenv_find_loaded_soname(const struct android_namespace_t *ns, const char *name)
{
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if (si->soname && !strcmp(name, si->soname) && apkenv_is_member(ns, si))
			return si;
	}
	return NULL;
}

/* A new file can get the inode of a deleted library, so the size and the time must also match. */
static soinfo *apkenv_find_loaded_file(const struct android_namespace_t *ns, const struct stat64 *info, off64_t offset)
{
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if (si->file_inode == info->st_ino && si->file_device == info->st_dev && si->file_size == info->st_size && si->file_offset == offset &&
		    si->file_time.tv_sec == info->st_mtim.tv_sec && si->file_time.tv_nsec == info->st_mtim.tv_nsec && apkenv_is_member(ns, si))
			return si;
	}
	return NULL;
}

static void *apkenv_open_host_library(const char *name, int flags)
{
	if (!(flags & (RTLD_LAZY | RTLD_NOW)))
		flags |= RTLD_NOW;
	return dlopen(name, flags);
}

static bool apkenv_needs_host_libc(const soinfo *si)
{
	for (const ElfW(Dyn) *d = si->dynamic; d->d_tag != DT_NULL; d++) {
		if (d->d_tag == DT_NEEDED && !strcmp(si->strtab + d->d_un.d_val, LIBC_SO))
			return true;
	}
	return false;
}

static bool apkenv_is_excluded(const struct load_request *request, const struct stat64 *info)
{
	for (const struct excluded_file *file = request->excluded; file; file = file->next) {
		if (file->inode == info->st_ino && file->device == info->st_dev)
			return true;
	}
	return false;
}

static bool apkenv_is_under(const char *path, const char *directory, bool directly)
{
	size_t length = strlen(directory);
	if (strncmp(path, directory, length) || path[length] != '/')
		return false;
	return !directly || !strchr(path + length + 1, '/');
}

static bool apkenv_is_accessible(const struct android_namespace_t *ns, const char *path)
{
	if (!ns->isolated)
		return true;
	for (char **directory = ns->ld_paths; *directory; directory++) {
		if (apkenv_is_under(path, *directory, true))
			return true;
	}
	for (char **directory = ns->default_paths; *directory; directory++) {
		if (apkenv_is_under(path, *directory, true))
			return true;
	}
	for (char **directory = ns->permitted_paths; *directory; directory++) {
		if (apkenv_is_under(path, *directory, false))
			return true;
	}
	return false;
}

static bool apkenv_is_shared(const struct namespace_link *link, const char *soname)
{
	if (!link->sonames)
		return true;
	for (char **shared = link->sonames; soname && *shared; shared++) {
		if (!strcmp(*shared, soname))
			return true;
	}
	return false;
}

static soinfo *apkenv_find_linked_file(const struct android_namespace_t *ns, const struct stat64 *info, off64_t offset)
{
	for (size_t i = 0; i < ns->link_count; i++) {
		soinfo *si = apkenv_find_loaded_file(ns->links[i].target, info, offset);
		if (si && apkenv_is_shared(&ns->links[i], si->soname))
			return si;
	}
	return NULL;
}

/* Android has this list for old applications. */
static bool apkenv_is_exempt(const struct android_namespace_t *ns, const char *name)
{
	static const char *const exempt[] = {
		"libandroid_runtime.so", "libbinder.so", "libcrypto.so", "libcutils.so", "libexpat.so", "libgui.so", "libmedia.so",
		"libnativehelper.so", "libssl.so", "libstagefright.so", "libsqlite.so", "libui.so", "libutils.so",
	};
	static const char *const system = sizeof(void *) == 8 ? "/system/lib64/" : "/system/lib/";

	if (!ns->exempt_list_enabled || !apkenv_target_sdk_version || apkenv_target_sdk_version >= 24)
		return false;
	if (!strncmp(name, system, strlen(system)))
		name += strlen(system);
	for (size_t i = 0; i < sizeof(exempt) / sizeof(*exempt); i++) {
		if (!strcmp(name, exempt[i]))
			return true;
	}
	return false;
}

/* Finds or maps the library of an open file. */
static soinfo *apkenv_load_file(struct load_request *request, struct android_namespace_t *ns, const char *name, struct elf_file *file,
				char *path, soinfo *needed_by, bool search_links)
{
	const uint64_t ext_flags = needed_by || !request->ext ? 0 : request->ext->flags;
	const soinfo *user = needed_by ? needed_by : request->caller;
	struct stat64 info;
	struct statfs filesystem;
	soinfo *si;

	if (fstat64(file->fd, &info)) {
		DL_ERR("unable to stat file for the library \"%s\": %s", name, strerror(errno));
		return NULL;
	}
	if (file->offset % PAGE_SIZE) {
		DL_ERR("file offset for the library \"%s\" is not page-aligned: %lld", name, (long long)file->offset);
		return NULL;
	}
	if (file->offset < 0) {
		DL_ERR("file offset for the library \"%s\" is negative: %lld", name, (long long)file->offset);
		return NULL;
	}
	if (file->offset >= info.st_size) {
		DL_ERR("file offset for the library \"%s\" >= file size: %lld >= %lld", name, (long long)file->offset, (long long)info.st_size);
		return NULL;
	}
	if (!(ext_flags & ANDROID_DLEXT_FORCE_LOAD) &&
	    ((si = apkenv_find_loaded_file(ns, &info, file->offset)) || (search_links && (si = apkenv_find_linked_file(ns, &info, file->offset)))))
		return si;
	if (request->flags & RTLD_NOLOAD) {
		DL_ERR("library \"%s\" wasn't loaded and RTLD_NOLOAD prevented it", name);
		return NULL;
	}

	apkenv_real_path(file->fd, path, SOINFO_NAME_LEN, file->offset && !(ext_flags & ANDROID_DLEXT_USE_LIBRARY_FD));
	/* A file of memfd_create() has no directory. */
	if (!apkenv_is_accessible(ns, path) && !apkenv_is_exempt(ns, name) && (fstatfs(file->fd, &filesystem) || filesystem.f_type != TMPFS_MAGIC)) {
		DL_ERR("library \"%s\" needed or dlopened by \"%s\" is not accessible for the namespace \"%s\"", name,
		       user ? user->fullpath : "(unknown)", ns->name);
		return NULL;
	}
	file->size = info.st_size;
	if ((si = apkenv_map_library(request, ns, name, file, &info, !needed_by)))
		list_add(&request->loaded, si);
	return si;
}

static bool apkenv_uses_library_fd(const struct load_request *request, const char *name, const soinfo *needed_by, struct elf_file *file, char *path)
{
	const struct android_dlextinfo *ext = needed_by ? NULL : request->ext;
	if (!ext || !(ext->flags & ANDROID_DLEXT_USE_LIBRARY_FD))
		return false;
	file->fd = ext->library_fd;
	file->offset = ext->flags & ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET ? ext->library_fd_offset : 0;
	apkenv_strlcpy(path, name, SOINFO_NAME_LEN);
	return true;
}

/* The shim has the functions of these libraries, but no file with the name. */
static bool apkenv_is_in_shim(const char *name)
{
	return !strcmp(name, "libm.so") || !strcmp(name, "libdl_android.so") || !strcmp(name, "ld-android.so");
}

/* Android 10 moved these libraries, and only an older application can use the old path. */
static const char *apkenv_translate_icu_path(const char *name)
{
	static const char *const paths[][2] = {
#ifdef __LP64__
		{ "/system/lib64/libicuuc.so", "/apex/com.android.i18n/lib64/libicuuc.so" },
		{ "/system/lib64/libicui18n.so", "/apex/com.android.i18n/lib64/libicui18n.so" },
#else
		{ "/system/lib/libicuuc.so", "/apex/com.android.i18n/lib/libicuuc.so" },
		{ "/system/lib/libicui18n.so", "/apex/com.android.i18n/lib/libicui18n.so" },
#endif
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(*paths); i++) {
		if (strcmp(name, paths[i][0]))
			continue;
		if (!apkenv_target_sdk_version || apkenv_target_sdk_version >= 29)
			return NULL;
		return access(paths[i][1], F_OK) ? name : paths[i][1];
	}
	return name;
}

/* Returns NULL without an error for a library that only the host has. */
static soinfo *apkenv_find_in_default_namespace(struct load_request *request, const char *name, soinfo *needed_by, bool *failed)
{
	struct android_namespace_t *ns = &apkenv_default_namespace;
	/* An application can start although a library of Android is absent. */
	const bool optional = needed_by && needed_by->primary_namespace == ns;
	const size_t loaded = request->loaded.count;
	char path[SOINFO_NAME_LEN];
	struct elf_file file = { .name = path };
	struct stat64 info;
	bool refused_by_host = false;
	soinfo *si;

	if (!needed_by) {
		const char *translated = apkenv_translate_icu_path(name);
		if (!translated) {
			DL_ERR("library \"%s\" not found", name);
			*failed = true;
			return NULL;
		}
		name = translated;
	}
	*failed = false;

	// some libraries have `/system/lib/{name}` in DT_NEEDED, just strip the prefix
	if (!strncmp(name, "/system/lib/", strlen("/system/lib/")))
		name += strlen("/system/lib/");
	else if (!strncmp(name, "/system/lib64/", strlen("/system/lib64/")))
		name += strlen("/system/lib64/");

	for (int i = 0; i < lib_override_map.len; i++) {
		if (!strcmp(lib_override_map.overrides[i].from, name)) {
			name = lib_override_map.overrides[i].to;
			break;
		}
	}

	const char *bname = strrchr(name, '/');
	bname = bname ? bname + 1 : name;
	if (bname == name && (si = apkenv_find_loaded_soname(ns, name)))
		return si;

	const bool is_library_fd = apkenv_uses_library_fd(request, name, needed_by, &file, path);
	if (!is_library_fd)
		file.fd = apkenv_open_library(name, needed_by ? needed_by : request->caller, path, &file.offset);

	if (file.fd < 0) {
		if ((si = apkenv_find_loaded_name(ns, bname)))
			return si;
		if (needed_by) {
			if (!apkenv_open_host_library(name, RTLD_NOW | RTLD_GLOBAL) && !apkenv_is_in_shim(name)) {
				if (needed_by->is_program)
					DL_ERR("library \"%s\" not found: needed by main executable", name);
				else
					DL_ERR("library \"%s\" not found: needed by %s in namespace %s", name, needed_by->fullpath, needed_by->primary_namespace->name);
				*failed = !optional || needed_by->is_program;
			}
			return NULL;
		}
		if ((*request->host_handle = apkenv_open_host_library(name, request->flags)))
			return NULL;
		*failed = true;
		/* Android loads a library from each path, so the shim tries a file that the host refuses. */
		if (bname == name || strlen(name) >= sizeof(path) || (file.fd = apkenv_open_path(name, &file.offset)) < 0) {
			DL_ERR("library \"%s\" not found", name);
			return NULL;
		}
		strcpy(path, name);
		refused_by_host = true;
	}

	if (optional && request->excluded && !fstat64(file.fd, &info) && apkenv_is_excluded(request, &info)) {
		close(file.fd);
		return NULL;
	}
	si = apkenv_load_file(request, ns, name, &file, path, needed_by, false);
	if (!is_library_fd)
		close(file.fd);
	if (si && refused_by_host && request->loaded.count > loaded && apkenv_needs_host_libc(si)) {
		request->loaded.count--;
		apkenv_discard_library(si);
		si = NULL;
		DL_ERR("library \"%s\" not found", name);
	}
	if (!si && optional)
		apkenv_notice("bionic linker: \"%s\" starts without a dependency: %s\n", needed_by->fullpath, apkenv_linker_get_error());
	*failed = !si && !optional;
	return si;
}

static int apkenv_open_in_namespace(const struct android_namespace_t *ns, const char *name, const soinfo *needed_by, char *fullpath, off64_t *offset)
{
	const char *runpath = needed_by ? needed_by->runpath : NULL;
	char directory[PATH_MAX];
	int fd;

	if (strchr(name, '/')) {
		if (strlen(name) >= SOINFO_NAME_LEN)
			return -1;
		strcpy(fullpath, name);
		return apkenv_open_path(name, offset);
	}
	for (char **path = ns->ld_paths; *path; path++) {
		if ((fd = apkenv_open_in(*path, name, fullpath, offset)) >= 0)
			return fd;
	}
	while (apkenv_next_runpath(needed_by, &runpath, directory, sizeof(directory))) {
		if ((fd = apkenv_open_in(directory, name, fullpath, offset)) < 0)
			continue;
		apkenv_real_path(fd, fullpath, SOINFO_NAME_LEN, *offset);
		if (apkenv_is_accessible(ns, fullpath))
			return fd;
		close(fd);
	}
	for (char **path = ns->default_paths; *path; path++) {
		if ((fd = apkenv_open_in(*path, name, fullpath, offset)) >= 0)
			return fd;
	}
	return -1;
}

static soinfo *apkenv_load_in_namespace(struct load_request *request, struct android_namespace_t *ns, const char *name, soinfo *needed_by, bool search_links)
{
	char path[SOINFO_NAME_LEN];
	struct elf_file file = { .name = path };

	const bool is_library_fd = apkenv_uses_library_fd(request, name, needed_by, &file, path);
	if (!is_library_fd && (file.fd = apkenv_open_in_namespace(ns, name, needed_by ? needed_by : request->caller, path, &file.offset)) < 0) {
		if (needed_by)
			DL_ERR("library \"%s\" not found: needed by %s in namespace %s", name, needed_by->fullpath, needed_by->primary_namespace->name);
		else
			DL_ERR("library \"%s\" not found", name);
		return NULL;
	}
	soinfo *si = apkenv_load_file(request, ns, name, &file, path, needed_by, search_links);
	if (!is_library_fd)
		close(file.fd);
	return si;
}

/* The default namespace of Android is isolated and has only these folders below the system libraries. */
static bool apkenv_is_system_subdirectory(const char *path)
{
	static const char *const system = sizeof(void *) == 8 ? "/system/lib64" : "/system/lib";
	static const char *const permitted[] = { "/drm", "/extractors", "/hw" };
	const size_t length = strlen(system);

	if (!apkenv_is_under(path, system, false) || apkenv_is_under(path, system, true))
		return false;
	for (size_t i = 0; i < sizeof(permitted) / sizeof(*permitted); i++) {
		if (apkenv_is_under(path + length, permitted[i], false))
			return false;
	}
	return true;
}

/* A namespace other than the default one finds only the libraries that its paths and its links give. */
static soinfo *apkenv_find_in_namespace(struct load_request *request, struct android_namespace_t *ns, const char *name, soinfo *needed_by, bool *failed)
{
	char error[sizeof(apkenv___linker_dl_err_buf)];
	soinfo *si;

	*failed = false;
	const char *bname = strrchr(name, '/');
	bname = bname ? bname + 1 : name;
	if (bname == name) {
		if ((si = apkenv_find_loaded_soname(ns, name)))
			return si;
		for (size_t i = 0; i < ns->link_count; i++) {
			if (apkenv_is_shared(&ns->links[i], name) && (si = apkenv_find_loaded_soname(ns->links[i].target, name)))
				return si;
		}
	}

	if ((si = apkenv_load_in_namespace(request, ns, name, needed_by, true)))
		return si;
	strcpy(error, apkenv___linker_dl_err_buf);

	if (apkenv_is_exempt(ns, name)) {
		si = apkenv_find_in_default_namespace(request, name, needed_by, failed);
		if (si || !*failed)
			return si;
	}
	for (size_t i = 0; i < ns->link_count; i++) {
		if (!apkenv_is_shared(&ns->links[i], bname))
			continue;
		if (ns->links[i].target == &apkenv_default_namespace && apkenv_is_system_subdirectory(name))
			continue;
		*failed = false;
		if (ns->links[i].target == &apkenv_default_namespace)
			si = apkenv_find_in_default_namespace(request, name, needed_by, failed);
		else
			*failed = !(si = apkenv_load_in_namespace(request, ns->links[i].target, name, needed_by, false));
		if (!*failed)
			return si;
	}
	strcpy(apkenv___linker_dl_err_buf, error);
	*failed = true;
	return NULL;
}

static soinfo *apkenv_find_library(struct load_request *request, const char *name, soinfo *needed_by, bool *failed)
{
	struct android_namespace_t *ns = needed_by ? needed_by->primary_namespace : request->ns;
	if (ns == &apkenv_default_namespace)
		return apkenv_find_in_default_namespace(request, name, needed_by, failed);
	return apkenv_find_in_namespace(request, ns, name, needed_by, failed);
}

static soinfo *apkenv_load_dependency(struct load_request *request, const char *name, soinfo *si, bool *failed)
{
	soinfo *child = apkenv_find_library(request, name, si, failed);
	if (*failed || !child)
		return NULL;
	if (!child->group_root)
		child->group_root = child->primary_namespace == si->primary_namespace ? si->group_root : child;
	if (!list_contains(&si->children, child)) {
		list_add(&si->children, child);
		list_add(&child->parents, si);
	}
	return child;
}

/* The preloaded libraries come before the dependencies of the program. */
static bool apkenv_preload_libraries(struct load_request *request, soinfo *program)
{
	char *names = strdup(getenv("BIONIC_LD_PRELOAD") ?: ""), *rest = names;
	bool failed = false;
	for (char *name; !failed && (name = strsep(&rest, " :"));) {
		soinfo *si = *name ? apkenv_load_dependency(request, name, program, &failed) : NULL;
		if (si) {
			si->rtld_flags |= RTLD_GLOBAL;
			si->in_global_group = true;
		}
	}
	free(names);
	return !failed;
}

static bool apkenv_load_dependencies(struct load_request *request)
{
	for (size_t i = 0; i < request->loaded.count; i++) {
		soinfo *si = request->loaded.items[i];
		if (si->is_program && !apkenv_preload_libraries(request, si))
			return false;
		for (ElfW(Dyn) *d = si->dynamic; d->d_tag != DT_NULL; d++) {
			bool failed = false;
			if (d->d_tag == DT_NEEDED)
				apkenv_load_dependency(request, si->strtab + d->d_un.d_val, si, &failed);
			if (failed)
				return false;
		}
	}
	return true;
}

/* The real path of a folder, also of one in a zip file: "file.zip!/directory". */
static char *apkenv_resolve_folder(const char *path)
{
	const char *separator = strstr(path, ZIP_SEPARATOR);
	char *result = realpath(path, NULL);
	if (result || !separator)
		return result;
	char *zip_path = strndup(path, separator - path);
	char *real_zip_path = zip_path ? realpath(zip_path, NULL) : NULL;
	if (real_zip_path && asprintf(&result, "%s%s", real_zip_path, separator) < 0)
		abort();
	free(real_zip_path);
	free(zip_path);
	return result;
}

static char **apkenv_split(const char *text, char **list, bool are_paths)
{
	size_t count = 0;

	while (list && list[count])
		count++;
	for (;;) {
		char *item = NULL;
		size_t length = text ? strcspn(text, ":") : 0;
		if (length && !(item = strndup(text, length)))
			abort();
		if (item && are_paths) {
			char *path = apkenv_resolve_folder(item);
			free(item);
			item = path;
		}
		if (!(list = realloc(list, (count + 2) * sizeof(*list))))
			abort();
		if (item)
			list[count++] = item;
		list[count] = NULL;
		if (!text || !text[length])
			return list;
		text += length + 1;
	}
}

static char **apkenv_append(char **list, const char *const *other)
{
	for (; other && *other; other++)
		list = apkenv_split(*other, list, true);
	return list;
}

static void apkenv_add_link(struct android_namespace_t *from, struct android_namespace_t *to, char **sonames)
{
	if (!(from->links = realloc(from->links, (from->link_count + 1) * sizeof(*from->links))))
		abort();
	from->links[from->link_count++] = (struct namespace_link){ to, sonames };
}

struct android_namespace_t *apkenv_create_namespace(const char *name, const char *ld_path, const char *default_path, uint64_t type,
						    const char *permitted_path, struct android_namespace_t *parent)
{
	const bool is_shared = type & ANDROID_NAMESPACE_TYPE_SHARED;
	struct android_namespace_t *ns = calloc(1, sizeof(*ns));
	if (!ns || !(ns->name = strdup(name)))
		abort();
	ns->isolated = type & ANDROID_NAMESPACE_TYPE_ISOLATED;
	ns->exempt_list_enabled = type & ANDROID_NAMESPACE_TYPE_EXEMPT_LIST_ENABLED;
	ns->ld_paths = apkenv_split(ld_path, NULL, true);
	ns->default_paths = apkenv_split(default_path, NULL, true);
	ns->permitted_paths = apkenv_split(permitted_path, NULL, true);

	if (is_shared) {
		const bool is_default = parent == &apkenv_default_namespace;
		ns->ld_paths = apkenv_append(ns->ld_paths, is_default ? apkenv_ldpaths : (const char *const *)parent->ld_paths);
		ns->default_paths = apkenv_append(ns->default_paths, is_default ? apkenv_sopaths : (const char *const *)parent->default_paths);
		ns->permitted_paths = apkenv_append(ns->permitted_paths, (const char *const *)parent->permitted_paths);
		for (size_t i = 0; i < parent->link_count; i++)
			apkenv_add_link(ns, parent->links[i].target, parent->links[i].sonames);
	}
	for (soinfo *si = apkenv_solist; si; si = si->next) {
		const bool is_global = parent == &apkenv_default_namespace ? si->in_global_group : (si->rtld_flags & RTLD_GLOBAL) != 0;
		if (!apkenv_is_member(parent, si) || (!is_shared && !is_global))
			continue;
		const size_t count = si->secondary_namespace_count + 1;
		if (!(si->secondary_namespaces = realloc(si->secondary_namespaces, count * sizeof(*si->secondary_namespaces))))
			abort();
		si->secondary_namespaces[count - 1] = ns;
		si->secondary_namespace_count = count;
	}
	if (type & ANDROID_NAMESPACE_TYPE_ALSO_USED_AS_ANONYMOUS)
		apkenv_anonymous_namespace = ns;
	return ns;
}

bool apkenv_link_namespaces(struct android_namespace_t *from, struct android_namespace_t *to, const char *sonames)
{
	if (!to)
		to = &apkenv_default_namespace;
	if (!from) {
		DL_ERR("error linking namespaces: namespace_from is null.");
		return false;
	}
	if (!sonames || !*sonames) {
		DL_ERR("error linking namespaces \"%s\"->\"%s\": the list of shared libraries is empty.", from->name, to->name);
		return false;
	}
	apkenv_add_link(from, to, apkenv_split(sonames, NULL, false));
	return true;
}

bool apkenv_link_namespaces_all(struct android_namespace_t *from, struct android_namespace_t *to)
{
	if (!from || !to) {
		DL_ERR("error linking namespaces: %s is null.", from ? "namespace_to" : "namespace_from");
		return false;
	}
	apkenv_add_link(from, to, NULL);
	return true;
}

bool apkenv_init_anonymous_namespace(const char *sonames, const char *library_path)
{
	struct android_namespace_t *ns = apkenv_create_namespace("(anonymous)", NULL, library_path,
								 ANDROID_NAMESPACE_TYPE_ISOLATED | ANDROID_NAMESPACE_TYPE_ALSO_USED_AS_ANONYMOUS,
								 NULL, &apkenv_default_namespace);
	return apkenv_link_namespaces(ns, &apkenv_default_namespace, sonames);
}

static bool apkenv_write_all(int fd, const char *data, size_t size)
{
	while (size) {
		ssize_t written = write(fd, data, size);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			return false;
		data += written;
		size -= written;
	}
	return true;
}

/* Replaces each page that has the same content in the file, so the processes share it. */
static bool apkenv_map_equal_pages(int fd, off64_t offset, char *memory, size_t size)
{
	struct stat64 info;
	if (fstat64(fd, &info))
		return false;
	if (info.st_size < offset || (uint64_t)(info.st_size - offset) < size)
		return true;

	char *file = mmap64(NULL, size, PROT_READ, MAP_PRIVATE, fd, offset);
	if (file == MAP_FAILED)
		return false;
	bool mapped = true;
	for (size_t start = 0, end; mapped && start < size; start = end) {
		const bool equal = !memcmp(memory + start, file + start, PAGE_SIZE);
		for (end = start + PAGE_SIZE; end < size && equal == !memcmp(memory + end, file + end, PAGE_SIZE);)
			end += PAGE_SIZE;
		if (equal)
			mapped = mmap64(memory + start, end - start, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, offset + start) != MAP_FAILED;
	}
	munmap(file, size);
	return mapped;
}

static bool apkenv_share_relro(const struct load_request *request, const soinfo *root)
{
	const uint64_t flags = request->ext ? request->ext->flags : 0;
	const bool writes = flags & ANDROID_DLEXT_WRITE_RELRO;
	off64_t offset = 0;

	if (!(flags & (ANDROID_DLEXT_WRITE_RELRO | ANDROID_DLEXT_USE_RELRO)))
		return true;
	for (size_t i = 0; i < request->loaded.count; i++) {
		const soinfo *si = request->loaded.items[i];
		if (!si->gnu_relro_len || (si != root && !(flags & ANDROID_DLEXT_RESERVED_ADDRESS_RECURSIVE)))
			continue;
		char *start = (char *)(si->gnu_relro_start & ~PAGE_MASK);
		const size_t size = (si->gnu_relro_start + si->gnu_relro_len + PAGE_MASK - (ElfW(Addr))start) & ~PAGE_MASK;
		if ((writes && !apkenv_write_all(request->ext->relro_fd, start, size)) ||
		    !apkenv_map_equal_pages(request->ext->relro_fd, offset, start, size)) {
			DL_ERR("failed %s GNU RELRO section for \"%s\": %s", writes ? "serializing" : "mapping", si->fullpath, strerror(errno));
			return false;
		}
		offset += size;
	}
	return true;
}

bool apkenv_has_cfi_library;

static bool apkenv_find_cfi_check(soinfo *si)
{
	struct symbol_name symbol = { .name = "__cfi_check" };
	const ElfW(Sym) *sym = apkenv__elf_lookup(si, &symbol);
	if (!sym)
		return true;

	ElfW(Addr) address = si->base + sym->st_value;
#ifdef __arm__
	if (!(address & 1)) {
		DL_ERR("__cfi_check in not a Thumb function in the library \"%s\"", si->fullpath);
		return false;
	}
	address &= ~1;
#endif
	if (address & PAGE_MASK) {
		DL_ERR("unaligned __cfi_check in the library \"%s\"", si->fullpath);
		return false;
	}
	si->cfi_check = (cfi_check_t)(si->base + sym->st_value);
	return true;
}

static bool apkenv_relocate_group(soinfo *root, struct load_request *request)
{
	const struct soinfo_list *loaded = &request->loaded;
	struct soinfo_list scope = { 0 };
	bool linked = true;

	for (soinfo *si = apkenv_solist; si; si = si->next) {
		if (si->in_global_group && apkenv_is_member(root->primary_namespace, si))
			list_add(&scope, si);
	}
	apkenv_collect_dependencies(root, &scope);

	apkenv_scope = &scope;
	for (size_t i = 0; linked && i < loaded->count; i++) {
		if (loaded->items[i]->group_root == root && !(linked = apkenv_relocate(loaded->items[i])))
			request->unusable = loaded->items[i];
	}
	apkenv_scope = NULL;
	free(scope.items);
	return linked;
}

/*
 * The libraries that one dlopen call loads are a group with one scope and one reference count.
 * A library that another namespace gives starts a new group.
 */
static bool apkenv_link_loaded(soinfo *root, struct load_request *request)
{
	const struct soinfo_list *loaded = &request->loaded;
	bool linked = true;

	for (size_t i = 0; linked && i < loaded->count; i++) {
		if (loaded->items[i]->group_root == loaded->items[i])
			linked = apkenv_relocate_group(loaded->items[i], request);
	}

	for (size_t i = 0; linked && i < loaded->count; i++)
		linked = apkenv_protect_segments(loaded->items[i]);
	linked = apkenv_apply_ifunc_relocs(linked) && linked;
	for (size_t i = 0; linked && i < loaded->count; i++)
		linked = apkenv_protect_relro(loaded->items[i]) && apkenv_find_cfi_check(loaded->items[i]);
	linked = linked && apkenv_share_relro(request, root);
	if (!linked)
		return false;

	for (size_t i = 0; i < loaded->count; i++) {
		soinfo *si = loaded->items[i];
		si->flags |= FLAG_LINKED;
		if (si->cfi_check)
			__atomic_store_n(&apkenv_has_cfi_library, true, __ATOMIC_RELAXED);
		for (size_t j = 0; j < si->children.count; j++) {
			if (si->children.items[j]->group_root != si->group_root)
				si->children.items[j]->group_root->refcount++;
		}
		apkenv_notify_gdb_of_load(si);
	}
	return true;
}

static void apkenv_discard_loaded(struct load_request *request)
{
	for (size_t i = 0; i < request->loaded.count; i++) {
		soinfo *si = request->loaded.items[i];
		for (size_t j = 0; j < si->children.count; j++)
			list_remove(&si->children.items[j]->parents, si);
	}
	for (size_t i = 0; i < request->loaded.count; i++)
		apkenv_discard_library(request->loaded.items[i]);
	request->loaded.count = 0;
}

/* The result has a reference. A host library gives NULL and host_handle. */
soinfo *apkenv_load(const char *name, int flags, soinfo *caller, struct android_namespace_t *ns, const struct android_dlextinfo *ext, void **host_handle)
{
	struct load_request request = { .flags = flags, .ext = ext, .caller = caller, .ns = ns, .host_handle = host_handle };
	bool failed;

	if (ext && (ext->flags & (ANDROID_DLEXT_RESERVED_ADDRESS | ANDROID_DLEXT_RESERVED_ADDRESS_HINT))) {
		request.reserved_addr = ext->reserved_addr;
		request.reserved_size = ext->reserved_size;
	}

	soinfo *root;
	for (;;) {
		root = apkenv_find_library(&request, name, NULL, &failed);
		if (!root || !request.loaded.count)
			break;
		root->group_root = root;
		apkenv_is_loading_program = root->is_program;
		const bool is_linked = apkenv_load_dependencies(&request) && apkenv_link_loaded(root, &request);
		apkenv_is_loading_program = false;
		if (is_linked)
			break;

		/* The other libraries can have addresses in an unusable dependency, so all of them start again without it. */
		soinfo *unusable = request.unusable;
		const bool retry = unusable && unusable != root && unusable->primary_namespace == &apkenv_default_namespace;
		if (retry) {
			struct excluded_file *file = malloc(sizeof(*file));
			if (!file)
				abort();
			*file = (struct excluded_file){ request.excluded, unusable->file_device, unusable->file_inode };
			request.excluded = file;
			apkenv_notice("bionic linker: \"%s\" starts without a dependency: %s\n", root->fullpath, apkenv_linker_get_error());
		}
		apkenv_discard_loaded(&request);
		request.unusable = NULL;
		root = NULL;
		if (!retry)
			break;
		if (ext) {
			request.reserved_addr = ext->flags & (ANDROID_DLEXT_RESERVED_ADDRESS | ANDROID_DLEXT_RESERVED_ADDRESS_HINT) ? ext->reserved_addr : NULL;
			request.reserved_size = ext->reserved_size;
		}
	}
	while (request.excluded) {
		struct excluded_file *file = request.excluded;
		request.excluded = file->next;
		free(file);
	}

	for (size_t i = 0; root && i < request.loaded.count; i++) {
		soinfo *si = request.loaded.items[i];
		__tls_initialize_static_module(si->tls_module_id);
		struct symbol_name symbol = { .name = "__cxa_demangle" };
		ElfW(Sym) *sym;
		if (!strcmp(si->name, "libstdc++.so") && (sym = apkenv_lookup_in_library(&si, &symbol)))
			wrapper_set_cpp_demangler((void *)(intptr_t)(sym->st_value + si->base));
	}
	free(request.loaded.items);

	if (root)
		root->group_root->refcount++;
	return root;
}

static void apkenv_call_destructors(soinfo *si);

/* Releases one reference to the group of a library. */
void apkenv_unload(soinfo *si)
{
	soinfo *root = si->group_root;
	struct soinfo_list group = { 0 };
	struct soinfo_list external = { 0 };

	if ((root->rtld_flags & (RTLD_GLOBAL | RTLD_NODELETE)) || root->refcount == 0 || --root->refcount)
		return;

	list_add(&group, root);
	for (size_t i = 0; i < group.count; i++) {
		si = group.items[i];
		for (size_t j = 0; j < si->children.count; j++) {
			soinfo *child = si->children.items[j];
			list_remove(&child->parents, si);
			if (child->group_root != root)
				list_add(&external, child->group_root);
			else if (!child->parents.count && !list_contains(&group, child))
				list_add(&group, child);
		}
		si->children.count = 0;

		/* The members of a dependency cycle keep a parent. */
		for (soinfo *other = apkenv_solist; i + 1 == group.count && other; other = other->next) {
			if (other->group_root == root && !list_contains(&group, other)) {
				list_add(&group, other);
				break;
			}
		}
	}

	for (size_t i = 0; i < group.count; i++) {
		TRACE("%5d unloading '%s'\n", apkenv_pid, group.items[i]->name);
		apkenv_call_destructors(group.items[i]);
	}
	for (size_t i = 0; i < group.count; i++) {
		apkenv_notify_gdb_of_unload(group.items[i]);
		apkenv_discard_library(group.items[i]);
	}
	for (size_t i = 0; i < external.count; i++)
		apkenv_unload(external.items[i]);
	free(group.items);
	free(external.items);
}

#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif

/* --- TODO: move this into wrapper.c and use it to get rid of that file's dependency on magic assembly */

#ifndef __PIC__
#error position-independent code generation is needed to support copyable functions
#endif

// NOTE: to make this more general, it would be nice to be able to specify return type and parameter
// list, but we don't need that here
// NOTE: a copyable function cannot access static variables, because position-independent code uses
// relative offsets to reference those; anything it might need to access has to be passed to it using
// the adjacent_variable located next to the function in it's custom section (and therefore next
// to a copy of the function in a copy of that section)
// this will probably be a pointer-to-a-structure, and in fact our code currently assumes
// that sizeof(adjacent_variable_type) is sizeof(void *)
// NOTE: calling a copyable function at it's original address will have FUNC_ADJ_VAR
// return NULL, and you can't really call any external functions when FUNC_ADJ_VAR is NULL,
// so this should be avoided (also, is the section even executable?)
// NOTE: `;#` serves as a hack to comment out section parameters which would otherwise cause a conflict
// NOTE: alignment to PAGE_SIZE is used to fix an issue where aarch64 used `adrp` and gets an incorrect address in the new location

#define FUNC_ADJ_VAR(func_name) (func_name##_adj_data)

#define COPYABLE_FUNC(func_name)                                                                                                                                                            \
	extern const char __start_##func_name##_section;                                                                                                                                    \
	extern const char __stop_##func_name##_section;                                                                                                                                     \
	static void *func_name##_adj_data __attribute__((no_reorder)) __attribute__((section(#func_name "_section,\"a\";##"))) __attribute__((__used__)) __attribute__((aligned(PAGE_SIZE))) = NULL; \
	void __attribute__((no_reorder)) __attribute__((section(#func_name "_section,\"a\";#"))) __attribute__((__used__)) __attribute__((optimize("O0"))) __attribute__((no_stack_protector)) func_name(void)

void *alloc_executable_memory(size_t size)
{
	void *ptr = mmap(0, size,
			 PROT_READ | PROT_WRITE | PROT_EXEC,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (ptr == (void *)-1) {
		perror("mmap");
		return NULL;
	}
	return ptr;
}

typedef void (*funcptr)(void);

#define make_copy_of_function(func, data) _make_copy_of_function(func, &func##_adj_data, data, &__start_##func##_section, &__stop_##func##_section)

funcptr _make_copy_of_function(funcptr func, void *func_adj_data_addr, void *data, const void *func_section_start, const void *func_section_end)
{
	size_t sizeof_func_section = func_section_end - func_section_start;
	size_t func_off = (intptr_t)func - (intptr_t)func_section_start;
	size_t adj_var_off = (intptr_t)func_adj_data_addr - (intptr_t)func_section_start;

	void *testfuncsection_copy = alloc_executable_memory(sizeof_func_section);
	memcpy(testfuncsection_copy, func_section_start, sizeof_func_section);
	funcptr func_copy = (void *)((intptr_t)testfuncsection_copy + func_off);
	void **adj_var_ptr = (void **)((intptr_t)testfuncsection_copy + adj_var_off);

	*adj_var_ptr = data;

	return func_copy;
}

/* --- end of to-move code */

struct stub_func_adj_data {
	void (*print_missing_func_and_exit)(const char *sym_name);
	const char *orig_func_name;
};

COPYABLE_FUNC(symbol_not_linked_stub)
{
	struct stub_func_adj_data *adj_data = FUNC_ADJ_VAR(symbol_not_linked_stub);
	adj_data->print_missing_func_and_exit(adj_data->orig_func_name);
}

/* FIXME: figure out how to put this in dlfcn.h */
int bionic_dladdr(const void *addr, Dl_info *info);

void print_backtrace()
{
	unw_context_t context;
	unw_cursor_t cursor;
	unw_getcontext(&context);
	unw_init_local(&cursor, &context);

	/* print a simple backtrace; obviously gdb will do better */
	printf("simple backtrace:\n");

	/* unwind info is in ELF sections, so we need to make sure libunwind knows about the elf files loaded by our linker */
	unw_set_iterate_phdr_function(unw_local_addr_space, &bionic_dl_iterate_phdr);

	do {
		unw_word_t offset, pc;
		char sym[4096];
		if (unw_get_reg(&cursor, UNW_REG_IP, &pc))
			printf("ERROR: cannot read program counter\n");

		printf("0x%lx: ", pc);

		if (unw_get_proc_name(&cursor, sym, sizeof(sym), &offset) == 0) {
			printf("(%s+0x%lx) via unw_get_proc_name\n", sym, offset);
		} else {
			Dl_info info = {0};
			bionic_dladdr((void *)pc, &info);
			size_t rel_pc = (void *)pc - info.dli_fbase;

			if(info.dli_fname) {
				printf("[0x%zx]", rel_pc);
				if (info.dli_sname)
					printf(" (%s+0x%zx)", info.dli_sname, (size_t)pc - (size_t)info.dli_saddr);
				printf(" in %s\n", info.dli_fname);
			} else {
				printf("-- no symbol name found\n");
			}
		}
	} while (unw_step(&cursor) > 0);

	printf("--- end of backtrace; if you can reproduce this, you should use gdb to get a better one\n");
}

/* Without this wrapper, the loader can find the weak backtrace of libunwind, which crashes in the code of app libraries. */
int bionic_backtrace(void **frames, int size)
{
	unw_context_t context;
	unw_cursor_t cursor;
	int count = 0;

	unw_set_iterate_phdr_function(unw_local_addr_space, &bionic_dl_iterate_phdr);
	if (unw_getcontext(&context) || unw_init_local(&cursor, &context))
		return 0;
	while (count < size && unw_step(&cursor) > 0) {
		unw_word_t pc;
		if (unw_get_reg(&cursor, UNW_REG_IP, &pc) || !pc)
			break;
		frames[count++] = (void *)(uintptr_t)pc;
	}
	return count;
}

void print_missing_func_and_exit(const char *sym_name)
{
	printf("ABORTING: LINKER_DIE_AT_RUNTIME was set, and someone called a function which we weren't able to link (symbol name: >%s<)\n", sym_name);

	print_backtrace();
	printf("NOTE: if unwinding through the stub failed, you can use `LINKER_DIE_AT_RUNTIME=backtrace` which doesn't use self-modifying code\n");
	exit(1);
}

void backtrace_stub_func()
{
	printf("ABORTING: LINKER_DIE_AT_RUNTIME=backtrace was set, and someone called a function which we weren't able to link.\nL"
	       "NOTE: use LINKER_DIE_AT_RUNTIME= (without backtrace) to get the symbol name\n");
	print_backtrace();

	exit(1);
}

static ElfW(Addr) prepare_stub_func(const char* sym_name) {
	struct stub_func_adj_data *data = malloc(sizeof(struct stub_func_adj_data));
	data->print_missing_func_and_exit = &print_missing_func_and_exit;
	data->orig_func_name = sym_name;
	return (intptr_t)make_copy_of_function(symbol_not_linked_stub, data);
}

#ifdef USE_RELA
#define REL_TYPE ElfW(Rela)
#else
#define REL_TYPE ElfW(Rel)
#endif


static inline ElfW(Addr) get_addend(REL_TYPE *rel) {
#if defined(USE_RELA)
	return rel->r_addend;
#else
	return 0;
#endif
}

static bool die_because_of_missing_symbols = false;

enum symbol_result {
	SYMBOL_FOUND,
	SYMBOL_UNDEFINED_WEAK,
	SYMBOL_MISSING,
	SYMBOL_IFUNC,
};

void *apkenv_lookup_wrapper(void *handle, const char *name)
{
	char wrapper_name[1024] = "bionic_";
	size_t size = strlen(name) + 1;
	if (size > sizeof(wrapper_name) - 7)
		return NULL;
	memcpy(wrapper_name + 7, name, size);
	return dlsym(handle, wrapper_name);
}

static enum symbol_result apkenv_resolve_symbol(soinfo *si, const ElfW(Sym) *ref, ElfW(Addr) *addr)
{
	const char *name = si->strtab + ref->st_name;
	const bool defined = ref->st_shndx != SHN_UNDEF;
	const ElfW(Sym) *s = NULL;
	soinfo *owner = si;

	if (!defined && (*addr = (uintptr_t)apkenv_lookup_wrapper(RTLD_DEFAULT, name))) {
		LINKER_DEBUG_PRINTF("%s hooked symbol bionic_%s to %p\n", si->name, name, (void *)*addr);
		return SYMBOL_FOUND;
	}

	if (ELF_ST_BIND(ref->st_info) != STB_LOCAL)
		s = apkenv_lookup_in_scope(si, ref - si->symtab, &owner);
	if (!s && defined)
		s = ref;

	if (s) {
		*addr = owner->base + s->st_value;
		LINKER_DEBUG_PRINTF("%s symbol (from %s) %s to %p\n", si->name, owner->name, name, (void *)*addr);
		return ELF_ST_TYPE(s->st_info) == STT_GNU_IFUNC ? SYMBOL_IFUNC : SYMBOL_FOUND;
	}

	if ((*addr = (uintptr_t)dlsym(RTLD_DEFAULT, name))) {
		if (strstr(name, "pthread_"))
			apkenv_notice("symbol may need to be wrapped: %s\n", name);
	} else if (!strncmp(name, "gl", 2)) {
		*addr = (uintptr_t)eglGetProcAddress(name);
	} else if (!strcmp(name, "sigsetjmp")) {
		// we can't wrap this, so we need to substitute it for the correct function here
		// __sigsetjmp is the glibc version, but the musl version is just sigsetjmp so it should be resolved properly by dslsym
		// and not get here
#ifdef __GLIBC__
		*addr = (uintptr_t)&__sigsetjmp;
#else
		apkenv_notice("sigsetjmp special handling shouldn't be needed on musl\n");
		exit(1);
#endif
	} else if (ELF_ST_TYPE(ref->st_info) == STT_FUNC && ELF_ST_BIND(ref->st_info) != STB_WEAK) {
		// if this special env is set, link in a stub which only fails when it's actually called
		const char *die_at_runtime = getenv("LINKER_DIE_AT_RUNTIME");
		if (die_at_runtime && !strcmp(die_at_runtime, "backtrace")) {
			*addr = (uintptr_t)&backtrace_stub_func;
			apkenv_notice("%s hooked symbol %s to backtrace_stub_func (LINKER_DIE_AT_RUNTIME=backtrace)\n", si->name, name);
		} else if (die_at_runtime) {
			*addr = prepare_stub_func(name);
			apkenv_notice("%s hooked symbol %s to symbol_not_linked_stub (LINKER_DIE_AT_RUNTIME)\n", si->name, name);
		}
	}

	if (*addr) {
		LINKER_DEBUG_PRINTF("%s hooked symbol %s to %p\n", si->name, name, (void *)*addr);
		return SYMBOL_FOUND;
	}

	if (ELF_ST_BIND(ref->st_info) == STB_WEAK)
		return SYMBOL_UNDEFINED_WEAK;

	DL_ERR("cannot locate symbol \"%s\" referenced by \"%s\"...", name, si->fullpath);
	return SYMBOL_MISSING;
}

static const soinfo *apkenv_tls_library(size_t module)
{
	const soinfo *si = apkenv_solist;
	while (si->tls_module_id != module)
		si = si->next;
	return si;
}

/* The offset is relative to the thread-local block of the library that defines the symbol. */
static bool apkenv_resolve_tls(soinfo *si, size_t sym, struct tls_index *index)
{
	const ElfW(Sym) *ref = &si->symtab[sym];
	const ElfW(Sym) *s = ref;
	soinfo *owner = si;

	*index = (struct tls_index){ 0 };
	if (sym != 0 && ELF_ST_BIND(ref->st_info) != STB_LOCAL) {
		const char *name = si->strtab + ref->st_name;
		if (!(s = apkenv_lookup_in_scope(si, sym, &owner))) {
			if (ELF_ST_BIND(ref->st_info) == STB_WEAK)
				return true;
			DL_ERR("cannot locate thread-local symbol \"%s\" referenced by \"%s\"", name, si->name);
			return false;
		}
	}

	if (owner->tls_module_id == 0 || (sym != 0 && ELF_ST_TYPE(s->st_info) != STT_TLS)) {
		DL_ERR("bad thread-local relocation in \"%s\" against \"%s\"", si->name, owner->name);
		return false;
	}

	index->module = owner->tls_module_id;
	index->offset = sym != 0 ? s->st_value : 0;
	return true;
}

/* A resolver must not run before the code of all the new libraries is complete and executable. */
struct ifunc_reloc {
	ElfW(Addr) *place;
	ElfW(Addr) resolver;
	ElfW(Addr) addend;
};

static struct ifunc_reloc *apkenv_ifunc_relocs;
static size_t apkenv_ifunc_reloc_count;

static void apkenv_add_ifunc_reloc(ElfW(Addr) place, ElfW(Addr) resolver, ElfW(Addr) addend)
{
	if (apkenv_ifunc_reloc_count % 16 == 0) {
		apkenv_ifunc_relocs = realloc(apkenv_ifunc_relocs, (apkenv_ifunc_reloc_count + 16) * sizeof(*apkenv_ifunc_relocs));
		if (!apkenv_ifunc_relocs)
			abort();
	}
	apkenv_ifunc_relocs[apkenv_ifunc_reloc_count++] = (struct ifunc_reloc){ (ElfW(Addr) *)place, resolver, addend };
}

static bool apkenv_apply_ifunc_relocs(bool apply)
{
	struct ifunc_reloc *relocs = apkenv_ifunc_relocs;
	size_t count = apkenv_ifunc_reloc_count;

	apkenv_ifunc_relocs = NULL;
	apkenv_ifunc_reloc_count = 0;
	for (size_t i = 0; apply && i < count; i++)
		*relocs[i].place = apkenv_call_ifunc_resolver(relocs[i].resolver) + relocs[i].addend;
	free(relocs);
	return true;
}

static int apkenv_reloc_library(soinfo *si, REL_TYPE *rel, size_t count)
{
	// the static linker groups the relocations of a symbol, so the last result covers almost every repeated import
	ElfW(Addr) resolved_sym = 0;
	ElfW(Addr) resolved_addr = 0;
	enum symbol_result resolved = SYMBOL_FOUND;
	// large libraries refer to tens of thousands of their own symbols, and a search is slow
	const bool own_symbols_first = si->symbolic || apkenv_scope->items[0] == si;

	for (size_t idx = 0; idx < count; ++idx, ++rel) {

		uint32_t type = ELF_R_TYPE(rel->r_info);
		ElfW(Addr) sym = ELF_R_SYM(rel->r_info);

		ElfW(Addr) reloc = (ElfW(Addr))(rel->r_offset + si->base);
		ElfW(Addr) sym_addr = 0;
		const char *sym_name = NULL;

		DEBUG("Processing '%s' relocation at index %zd", si->name, idx);

		if (type == R_GENERIC_NONE) {
			continue;
		}

		struct tls_index tls_index = { 0 };
		intptr_t static_offset;
		bool is_tls = type == R_GENERIC_TLS_DTPMOD || type == R_GENERIC_TLS_DTPREL || type == R_GENERIC_TLS_TPREL;
#if defined(__aarch64__)
		is_tls |= type == R_AARCH64_TLSDESC;
#endif

		if (is_tls) {
			if (!apkenv_resolve_tls(si, sym, &tls_index))
				return -1;
		} else if (sym != 0) {
			sym_name = (const char *)(si->strtab + si->symtab[sym].st_name);

			if (sym != resolved_sym) {
				const ElfW(Sym) *s = &si->symtab[sym];
				resolved_sym = sym;
				if (own_symbols_first && s->st_shndx != SHN_UNDEF && ELF_ST_TYPE(s->st_info) != STT_GNU_IFUNC) {
					resolved = SYMBOL_FOUND;
					resolved_addr = si->base + s->st_value;
				} else {
					resolved = apkenv_resolve_symbol(si, s, &resolved_addr);
				}
			}

			if (resolved == SYMBOL_MISSING) {
				if (!getenv("LINKER_PRINT_MISSING_SYMBOLS_AND_DIE"))
					return -1;
				ERROR("%s\n", apkenv_linker_get_error());
				die_because_of_missing_symbols = true;
				continue;
			}

			sym_addr = resolved_addr;
			if (resolved == SYMBOL_UNDEFINED_WEAK) {
				/* IHI0044C AAELF 4.5.1.1:
					 Libraries are not searched to resolve weak references.
					 It is not an error for a weak reference to remain unsatisfied.
					 During linking, the value of an undefined weak reference is:
					 - Zero if the relocation type is absolute
					 - The address of the place if the relocation is pc-relative
					 - The address of nominal base address if the relocation
					 type is base-relative.
				 */
				switch (type) {
				case R_GENERIC_JUMP_SLOT:
				case R_GENERIC_GLOB_DAT:
				case R_GENERIC_RELATIVE:
				//case R_GENERIC_IRELATIVE:
#if defined(__aarch64__)
				case R_AARCH64_ABS64:
				case R_AARCH64_ABS32:
				case R_AARCH64_ABS16:
#elif defined(__x86_64__)
				case R_X86_64_32:
				case R_X86_64_64:
#elif defined(__arm__)
				case R_ARM_ABS32:
#elif defined(__i386__)
				case R_386_32:
					/*
					 * The sym_addr was initialized to be zero above, or the relocation
					 * code below does not care about value of sym_addr.
					 * No need to do anything.
					 */
#endif
					break;
#if defined(__x86_64__)
				case R_X86_64_PC32:
					sym_addr = reloc;
					break;
#endif

#if defined(__i386__)
				case R_386_PC32:
					sym_addr = reloc;
					break;
#endif

				default:
					DL_ERR("unknown weak reloc type %d @ %p (%zu) | (%s in %s)", type, rel, idx, sym_name, si->name);
					return -1;
				}
			}
			COUNT_RELOC(RELOC_SYMBOL);

			if (resolved == SYMBOL_IFUNC) {
#if defined(USE_RELA)
				ElfW(Addr) addend = rel->r_addend;
#else
				ElfW(Addr) addend = type == R_GENERIC_ABSOLUTE ? *(ElfW(Addr) *)reloc : 0;
#endif
				if (type != R_GENERIC_JUMP_SLOT && type != R_GENERIC_GLOB_DAT && type != R_GENERIC_ABSOLUTE) {
					DL_ERR("unknown reloc type %d against the ifunc \"%s\" in \"%s\"", type, sym_name, si->fullpath);
					return -1;
				}
				apkenv_add_ifunc_reloc(reloc, sym_addr, addend);
				continue;
			}
		}

		switch (type) {
		case R_GENERIC_JUMP_SLOT:
			COUNT_RELOC(RELOC_ABSOLUTE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "RELO JMP_SLOT %p <- %p %s\n", (void *)reloc,
				   (void *)(sym_addr + get_addend(rel)), sym_name);
			*((ElfW(Addr) *)reloc) = sym_addr + get_addend(rel);
			break;
		case R_GENERIC_GLOB_DAT:
			COUNT_RELOC(RELOC_ABSOLUTE);
			MARK(rel->r_offset);

			TRACE_TYPE(RELO, "RELO GLOB_DAT %p <- %p %s\n", (void *)reloc,
				   (void *)(sym_addr + get_addend(rel)), sym_name);
			*((ElfW(Addr) *)reloc) = sym_addr + get_addend(rel);
			break;
		case R_GENERIC_RELATIVE:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			if (sym) {
				DL_ERR("odd RELATIVE form...");
				return -1;
			}
			TRACE_TYPE(RELO, "RELO RELATIVE %p <- +%p\n", (void *)reloc,
				   (void *)si->base);
#if defined(USE_RELA)
			*((ElfW(Addr) *)reloc) = si->base + get_addend(rel);
#else
			*((ElfW(Addr) *)reloc) += si->base;
#endif
			break;
		case R_GENERIC_IRELATIVE:
#if defined(USE_RELA)
			apkenv_add_ifunc_reloc(reloc, si->base + rel->r_addend, 0);
#else
			apkenv_add_ifunc_reloc(reloc, si->base + *(ElfW(Addr) *)reloc, 0);
#endif
			break;
		case R_GENERIC_TLS_DTPMOD:
			*((ElfW(Addr) *)reloc) = tls_index.module;
			break;
		case R_GENERIC_TLS_TPREL:
			if (__tls_static_offset(tls_index.module, &static_offset)) {
#if defined(USE_RELA)
				*((ElfW(Addr) *)reloc) = static_offset + tls_index.offset + get_addend(rel);
#else
				*((ElfW(Addr) *)reloc) += static_offset + tls_index.offset;
#endif
				break;
			}
			if (tls_index.module) {
				DL_ERR("TLS symbol \"%s\" in dlopened \"%s\" referenced from \"%s\" using IE access model",
				       si->strtab + si->symtab[sym].st_name, apkenv_tls_library(tls_index.module)->fullpath, si->fullpath);
				/* A program expects static TLS, which only the host program can give: only this variable is unusable. */
				if (!si->is_program)
					return -1;
				apkenv_notice("bionic linker: %s\n", apkenv_linker_get_error());
				break;
			}
#if defined(USE_RELA)
			*((ElfW(Addr) *)reloc) = get_addend(rel);
#endif
			break;
		case R_GENERIC_TLS_DTPREL:
#if defined(USE_RELA)
			*((ElfW(Addr) *)reloc) = tls_index.offset + get_addend(rel);
#else
			*((ElfW(Addr) *)reloc) += tls_index.offset;
#endif
			break;
#if defined(__aarch64__)
		case R_AARCH64_ABS64:
		case R_AARCH64_ABS32:
		case R_AARCH64_ABS16:
		case R_AARCH64_PREL64:
		case R_AARCH64_PREL32:
		case R_AARCH64_PREL16: {
			bool is_relative = type == R_AARCH64_PREL64 || type == R_AARCH64_PREL32 || type == R_AARCH64_PREL16;
			int bits = type == R_AARCH64_ABS64 || type == R_AARCH64_PREL64 ? 64 : type == R_AARCH64_ABS32 || type == R_AARCH64_PREL32 ? 32 : 16;
			int64_t value = sym_addr + get_addend(rel) - (is_relative ? reloc : 0);
			COUNT_RELOC(is_relative ? RELOC_RELATIVE : RELOC_ABSOLUTE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "RELO %s%d %p <- %p %s\n", is_relative ? "PREL" : "ABS", bits, (void *)reloc, (void *)value, sym_name);
			// the ABI accepts signed and unsigned values
			if (bits < 64 && (value < -(INT64_C(1) << (bits - 1)) || value >= INT64_C(1) << bits)) {
				DL_ERR("the value %p of a %d-bit relocation in %s is out of range", (void *)value, bits, si->name);
				return -1;
			}
			memcpy((void *)reloc, &value, bits / 8);
			break;
		}
		case R_AARCH64_COPY:
			/*
			 * ET_EXEC is not supported so this should not happen.
			 *
			 * http://infocenter.arm.com/help/topic/com.arm.doc.ihi0044d/IHI0044D_aaelf.pdf
			 *
			 * Section 4.7.1.10 "Dynamic relocations"
			 * R_AARCH64_COPY may only appear in executable objects where e_type is
			 * set to ET_EXEC.
			 */
			DL_ERR("%s R_AARCH64_COPY relocations are not supported", si->name);
			return -1;
		case R_AARCH64_TLSDESC:
			TRACE_TYPE(RELO, "RELO TLSDESC *** %p <- %p - %p\n",
				   (void *)reloc, (void *)(get_addend(rel)), (void *)rel->r_offset);

			struct tls_index_list *new = malloc(sizeof(*new));
			new->next = si->tls_index_list;
			new->index = tls_index;
			new->index.offset += get_addend(rel);
			si->tls_index_list = new;

			struct aarch64_tls_descriptor *tlsdesc = (void *)reloc;
			tlsdesc->resolver_func = tlsdesc_resolver_dynamic;
			tlsdesc->index = &new->index;

			break;
#elif defined(__x86_64__)
		case R_X86_64_32:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "RELO R_X86_64_32 %016zx <- +%p %s\n", (void *)(reloc),
				   (void *)(sym_addr), sym_name);
			*((ElfW(Addr) *)reloc) = sym_addr + get_addend(rel);
			break;
		case R_X86_64_64:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "RELO R_X86_64_64 %p <- +%p %s\n", (void *)(reloc),
				   (void *)(sym_addr), sym_name);
			*((ElfW(Addr) *)reloc) = sym_addr + get_addend(rel);
			break;
		case R_X86_64_PC32:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "RELO R_X86_64_PC32 %p <- +%p (%p - %p) %s\n",
				   (void *)(reloc), (void *)(sym_addr - reloc),
				   (void *)(sym_addr), (void *)(reloc), sym_name);
			*((ElfW(Addr) *)reloc) = sym_addr + get_addend(rel) - reloc;
			break;
#endif
#if defined(__arm__)
		case R_ARM_ABS32:
			COUNT_RELOC(RELOC_ABSOLUTE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "%5d RELO ABS %p <- %p %s\n", apkenv_pid,
				   (void *)reloc, (void *)sym_addr, sym_name);
			*((ElfW(Addr) *)reloc) += sym_addr;
			break;
		case R_ARM_REL32:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "%5d RELO REL32 %p <- %p - %p %s\n", apkenv_pid,
				   (void *)reloc, (void *)sym_addr, (void *)rel->r_offset, sym_name);
			*((ElfW(Addr) *)reloc) += sym_addr - reloc;
			break;
		case R_ARM_COPY:
			/* only valid in ET_EXEC objects, which are not supported */
			DL_ERR("%s R_ARM_COPY relocations are not supported", si->name);
			return -1;
		case R_ARM_NONE:
			break;
#endif
#if defined(__i386__)
		case R_386_32:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);

			TRACE_TYPE(RELO, "%5d RELO R_386_32 %p <- +%p %s\n", apkenv_pid,
				   (void *)reloc, (void *)sym_addr, sym_name);
			*((ElfW(Addr) *)reloc) += (uint32_t)sym_addr;
			break;

		case R_386_PC32:
			COUNT_RELOC(RELOC_RELATIVE);
			MARK(rel->r_offset);
			TRACE_TYPE(RELO, "%5d RELO R_386_PC32 %016lx <- "
					 "+%p (%p - %p) %s\n",
				   apkenv_pid, (void *)reloc,
				   (void *)(sym_addr - reloc), (void *)sym_addr, (void *)reloc, sym_name);
			*((ElfW(Addr) *)reloc) += (uint32_t)(sym_addr - reloc);
			break;
#endif
		default:
			DL_ERR("unknown reloc type %d @ %p (%zu)", type, rel, idx);
			if(getenv("LINKER_IGNORE_UNKNOWN_RELOCS")) {
				*((ElfW(Addr) *)reloc) = 0xBAADBAAD;
				break;
			}
			return -1;
		}
	}
	return 0;
}

void apkenv_apply_relr_reloc(soinfo *si, ElfW(Addr) offset) {
	ElfW(Addr) address = offset + si->base;
	*((ElfW(Addr)*)address) += si->base;
}

static bool apkenv_relocate_relr(soinfo *si) {
	ElfW(Relr)* begin = si->relr_;
	ElfW(Relr)* end = si->relr_ + si->relr_count_;

	const size_t wordsize = sizeof(ElfW(Addr));

	ElfW(Addr) base = 0;
	for (ElfW(Relr)* current = begin; current < end; ++current) {
		ElfW(Relr) entry = *current;
		ElfW(Addr) offset;
		if ((entry&1) == 0) {
			// Even entry: encodes the offset for next relocation.
			offset = (ElfW(Addr))entry;
			apkenv_apply_relr_reloc(si, offset);
			// Set base offset for subsequent bitmap entries.
			base = offset + wordsize;
			continue;
		}
		// Odd entry: encodes bitmap for relocations starting at base.
		offset = base;
		while (entry != 0) {
			entry >>= 1;
			if ((entry&1) != 0) {
				apkenv_apply_relr_reloc(si, offset);
			}
			offset += wordsize;
		}
		// Advance base offset by 63 words for 64-bit platforms,
		// or 31 words for 32-bit platforms.
		base += (8*wordsize - 1) * wordsize;
	}
	return true;
}

#if defined(USE_RELA)
	typedef ElfW(Rela) rel_t;
#else
	typedef ElfW(Rel) rel_t;
#endif

static inline bool apkenv_apply_packed_relocs(soinfo *si, const uint8_t* packed_relocs, const size_t packed_relocs_size) {
	const uint8_t *current = packed_relocs;
	const uint8_t *end = packed_relocs + packed_relocs_size;
	const size_t num_relocs = sleb128_decoder_pop_front(&current, end);

	rel_t reloc = {
		.r_offset = sleb128_decoder_pop_front(&current, end),
	};
	rel_t batch[128];
	size_t batch_count = 0;

	for (size_t idx = 0; idx < num_relocs; ) {
		const size_t group_size = sleb128_decoder_pop_front(&current, end);
		const size_t group_flags = sleb128_decoder_pop_front(&current, end);

		size_t group_r_offset_delta = 0;

		if (group_flags & RELOCATION_GROUPED_BY_OFFSET_DELTA_FLAG) {
			group_r_offset_delta = sleb128_decoder_pop_front(&current, end);
		}
		if (group_flags & RELOCATION_GROUPED_BY_INFO_FLAG) {
			reloc.r_info = sleb128_decoder_pop_front(&current, end);
		}

#if defined(USE_RELA)
		const size_t group_flags_reloc = group_flags & (RELOCATION_GROUP_HAS_ADDEND_FLAG |
		                                                RELOCATION_GROUPED_BY_ADDEND_FLAG);
		if (group_flags_reloc == RELOCATION_GROUP_HAS_ADDEND_FLAG) {
			// Each relocation has an addend. This is the default situation with lld's current encoder.
		} else if (group_flags_reloc == (RELOCATION_GROUP_HAS_ADDEND_FLAG |
		                                 RELOCATION_GROUPED_BY_ADDEND_FLAG)) {
			reloc.r_addend += sleb128_decoder_pop_front(&current, end);
		} else {
			reloc.r_addend = 0;
		}
#else
		if (unlikely(group_flags & RELOCATION_GROUP_HAS_ADDEND_FLAG)) {
			// This platform does not support rela, and yet we have it encoded in android_rel section.
			DL_ERR("unexpected r_addend in android.rel section");
			return false;
		}
#endif

		for (size_t i = 0; i < group_size; ++i) {
			if (group_flags & RELOCATION_GROUPED_BY_OFFSET_DELTA_FLAG) {
				reloc.r_offset += group_r_offset_delta;
			} else {
				reloc.r_offset += sleb128_decoder_pop_front(&current, end);
			}
			if ((group_flags & RELOCATION_GROUPED_BY_INFO_FLAG) == 0) {
				reloc.r_info = sleb128_decoder_pop_front(&current, end);
			}
#if defined(USE_RELA)
			if (group_flags_reloc == RELOCATION_GROUP_HAS_ADDEND_FLAG) {
				reloc.r_addend += sleb128_decoder_pop_front(&current, end);
			}
#endif
			batch[batch_count++] = reloc;
			if (batch_count == sizeof(batch) / sizeof(batch[0])) {
				if (unlikely(apkenv_reloc_library(si, batch, batch_count)))
					return false;
				batch_count = 0;
			}
		}

		idx += group_size;
	}

	return apkenv_reloc_library(si, batch, batch_count) == 0;
}

static bool apkenv_relocate_android_relocs(soinfo *si) {
	// check signature
	if (si->android_relocs_size_ > 3 &&
	    si->android_relocs_[0] == 'A' &&
	    si->android_relocs_[1] == 'P' &&
	    si->android_relocs_[2] == 'S' &&
	    si->android_relocs_[3] == '2') {
		const uint8_t* packed_relocs = si->android_relocs_ + 4;
		const size_t packed_relocs_size = si->android_relocs_size_ - 4;

		return apkenv_apply_packed_relocs(si, packed_relocs, packed_relocs_size);
	} else {
		DL_ERR("bad android relocation header.");
		return false;
	}
}


/* Please read the "Initialization and Termination functions" functions.
 * of the linker design note in bionic/linker/README.TXT to understand
 * what the following code is doing.
 *
 * The important things to remember are:
 *
 *   DT_PREINIT_ARRAY must be called first for executables, and should
 *   not appear in shared libraries.
 *
 *   DT_INIT should be called before DT_INIT_ARRAY if both are present
 *
 *   DT_FINI should be called after DT_FINI_ARRAY if both are present
 *
 *   DT_FINI_ARRAY must be parsed in reverse order.
 */

static char *no_arguments[] = { NULL };
static int program_argc;
static char **program_argv = no_arguments;

#ifdef __GLIBC__
/* musl calls a constructor without arguments. */
__attribute__((constructor)) static void save_arguments(int argc, char **argv, char **envp)
{
	(void)envp;
	program_argc = argc;
	program_argv = argv;
}
#endif

/* A launcher of Android programs gives its constructors the arguments of the Android program. */
void apkenv_set_program_arguments(int argc, char **argv)
{
	program_argc = argc;
	program_argv = argv;
}

/* A destructor ignores the arguments. */
static void apkenv_call_array(intptr_t *function, int count, int reverse)
{
	for (int i = 0; i < count; i++) {
		intptr_t address = function[reverse ? count - 1 - i : i];
		if (address == 0 || address == -1)
			continue;
		TRACE("[ %5d Calling %s @ 0x%016lx ]\n", apkenv_pid, reverse ? "dtor" : "ctor", address);
		((constructor_t)address)(program_argc, program_argv, environ);
	}
}

void apkenv_call_constructors_recursive(soinfo *si)
{
	if (si->constructors_called)
		return;

	// Set this before actually calling the constructors, otherwise it doesn't
	// protect against recursive constructor calls. One simple example of
	// constructor recursion is the libc debug malloc, which is implemented in
	// libc_malloc_debug_leak.so:
	// 1. The program depends on libc, so libc's constructor is called here.
	// 2. The libc constructor calls dlopen() to load libc_malloc_debug_leak.so.
	// 3. dlopen() calls apkenv_call_constructors_recursive() with the newly created
	//    soinfo for libc_malloc_debug_leak.so.
	// 4. The debug so depends on libc, so apkenv_call_constructors_recursive() is
	//    called again with the libc soinfo. If it doesn't trigger the early-
	//    out above, the libc constructor will be called again (recursively!).
	si->constructors_called = 1;

	if (si->is_program)
		apkenv_call_array(si->preinit_array, si->preinit_array_count, 0);

	for (size_t i = 0; i < si->children.count; i++)
		apkenv_call_constructors_recursive(si->children.items[i]);

	if (si->init_func) {
		TRACE("[ %5d Calling init_func @ 0x%016lx for '%s' ]\n", apkenv_pid,
		      (intptr_t)si->init_func, si->name);
		si->init_func(program_argc, program_argv, environ);
		TRACE("[ %5d Done calling init_func for '%s' ]\n", apkenv_pid, si->name);
	}

	if (si->init_array) {
		TRACE("[ %5d Calling init_array @ 0x%016lx [%lu] for '%s' ]\n", apkenv_pid,
		      (intptr_t)si->init_array, si->init_array_count, si->name);
		apkenv_call_array(si->init_array, si->init_array_count, 0);
		TRACE("[ %5d Done calling init_array for '%s' ]\n", apkenv_pid, si->name);
	}
}

static void apkenv_call_destructors(soinfo *si)
{
	if (!si->constructors_called)
		return;

	if (si->fini_array) {
		TRACE("[ %5d Calling fini_array @ 0x%016lx [%lu] for '%s' ]\n", apkenv_pid,
		      (intptr_t)si->fini_array, si->fini_array_count, si->name);
		apkenv_call_array(si->fini_array, si->fini_array_count, 1);
		TRACE("[ %5d Done calling fini_array for '%s' ]\n", apkenv_pid, si->name);
	}

	if (si->fini_func) {
		TRACE("[ %5d Calling fini_func @ 0x%016lx for '%s' ]\n", apkenv_pid,
		      (intptr_t)si->fini_func, si->name);
		si->fini_func();
		TRACE("[ %5d Done calling fini_func for '%s' ]\n", apkenv_pid, si->name);
	}
}

static bool apkenv_read_dynamic(soinfo *si)
{
	ElfW(Phdr) *phdr = si->phdr;
	int phnum = si->phnum;
	bool has_text_relocations = false, is_executable = false;
	size_t soname = 0, runpath = 0;

	INFO("[ %5d linking %s ]\n", apkenv_pid, si->name);
	DEBUG("%5d si->base = 0x%016lx si->flags = 0x%08x\n", apkenv_pid,
	      si->base, si->flags);

	for (; phnum > 0; --phnum, ++phdr) {
		is_executable |= phdr->p_type == PT_INTERP;
		if (phdr->p_type == PT_TLS) {
			if (phdr->p_filesz > phdr->p_memsz || !powerof2(phdr->p_align)) {
				DL_ERR("%s has an invalid PT_TLS segment", si->name);
				goto fail;
			}
			si->tls_module_id = __tls_register_module((void *)(si->base + phdr->p_vaddr), phdr->p_filesz, phdr->p_memsz, phdr->p_align,
								  is_executable, is_executable || apkenv_is_loading_program);
			if (si->tls_module_id == 0) {
				DL_ERR("too many libraries with thread-local storage when loading %s", si->name);
				goto fail;
			}
		}
	}

	if (si->dynamic == (ElfW(Dyn) *)-1) {
		DL_ERR("missing PT_DYNAMIC in \"%s\"", si->fullpath);
		goto fail;
	}

	DEBUG("%5d dynamic = %p\n", apkenv_pid, si->dynamic);

	/* extract useful information from dynamic section */
	for (ElfW(Dyn) *d = si->dynamic; d->d_tag != DT_NULL; d++) {
		DEBUG("%5d d = %p, d->d_tag = 0x%016lx d->d_un.d_val = 0x%016lx\n", apkenv_pid, d, d->d_tag, d->d_un.d_val);
		switch (d->d_tag) {
		case DT_HASH:
			if (si->nbucket != 0) {
				// in case of --hash-style=both, we prefer gnu
				break;
			}

			si->nbucket = ((uint32_t *)(si->base + d->d_un.d_ptr))[0];
			si->nchain = ((uint32_t *)(si->base + d->d_un.d_ptr))[1];
			si->bucket = (uint32_t *)(si->base + d->d_un.d_ptr + 8);
			si->chain = (uint32_t *)(si->base + d->d_un.d_ptr + 8 + si->nbucket * 4);
			break;
		case DT_GNU_HASH:
			if (si->nbucket != 0) {
				// in case of --hash-style=both, we prefer gnu
				si->nchain = 0;
			}

			si->nbucket = ((uint32_t *)(si->base + d->d_un.d_ptr))[0];
			// skip symndx
			si->gnu_maskwords = ((uint32_t *)(si->base + d->d_un.d_ptr))[2];
			si->gnu_shift2 = ((uint32_t *)(si->base + d->d_un.d_ptr))[3];

			si->gnu_bloom_filter = (ElfW(Addr) *)(si->base + d->d_un.d_ptr + 16);
			si->bucket = (uint32_t *)(si->gnu_bloom_filter + si->gnu_maskwords);
			// amend chain for symndx = header[1]
			si->chain = si->bucket + si->nbucket - ((uint32_t *)(si->base + d->d_un.d_ptr))[1];

			if (!powerof2(si->gnu_maskwords)) {
				DL_ERR("invalid maskwords for gnu_hash = 0x%x, in \"%s\" expecting power to two", si->gnu_maskwords, si->name);
				goto fail;
			}
			si->gnu_maskwords--;

			si->flags |= FLAG_GNU_HASH;
			break;
		case DT_STRTAB:
			si->strtab = (const char *)(si->base + d->d_un.d_ptr);
			break;
		case DT_SYMTAB:
			si->symtab = (ElfW(Sym) *)(si->base + d->d_un.d_ptr);
			break;
#if !defined(__LP64__)
		case DT_PLTREL:
			if (d->d_un.d_val != DT_REL) {
				DL_ERR("DT_RELA not supported");
				goto fail;
			}
			break;
#endif
		case DT_JMPREL:
#if defined(USE_RELA)
			si->plt_rela = (ElfW(Rela) *)(si->base + d->d_un.d_ptr);
#else
			si->plt_rel = (ElfW(Rel) *)(si->base + d->d_un.d_ptr);
#endif
			break;
		case DT_PLTRELSZ:
#if defined(USE_RELA)
			si->plt_rela_count = d->d_un.d_val / sizeof(ElfW(Rela));
#else
			si->plt_rel_count = d->d_un.d_val / sizeof(ElfW(Rel));
#endif
			break;
		case DT_PLTGOT:
			/* Save this in case we decide to do lazy binding. We don't yet. */
			si->plt_got = (ElfW(Addr) **)(si->base + d->d_un.d_ptr);
			break;
		case DT_DEBUG:
			// Set the DT_DEBUG entry to the addres of _r_debug for GDB
			d->d_un.d_val = (uintptr_t)_r_debug_ptr;
			break;
#if defined(USE_RELA)
		case DT_RELA:
			si->rela = (ElfW(Rela) *)(si->base + d->d_un.d_ptr);
			break;
		case DT_RELASZ:
			si->rela_count = d->d_un.d_val / sizeof(ElfW(Rela));
			break;
		case DT_REL:
			DL_ERR("unsupported DT_REL in \"%s\"", si->name);
			goto fail;
		case DT_RELSZ:
			DL_ERR("unsupported DT_RELSZ in \"%s\"", si->name);
			goto fail;
		case DT_ANDROID_RELA:
			si->android_relocs_ = (uint8_t *)(si->base + d->d_un.d_ptr);
			break;
		case DT_ANDROID_RELASZ:
			si->android_relocs_size_ = d->d_un.d_val;
			break;
		case DT_ANDROID_REL:
			DL_ERR("unsupported DT_ANDROID_REL in \"%s\"", si->name);
			goto fail;
		case DT_ANDROID_RELSZ:
			DL_ERR("unsupported DT_ANDROID_RELSZ in \"%s\"", si->name);
			goto fail;
#else
		case DT_REL:
			si->rel = (ElfW(Rel) *)(si->base + d->d_un.d_ptr);
			break;
		case DT_RELSZ:
			si->rel_count = d->d_un.d_val / sizeof(ElfW(Rel));
			break;
		case DT_RELA:
			DL_ERR("unsupported DT_RELA in \"%s\"", si->name);
			goto fail;

		case DT_ANDROID_REL:
			si->android_relocs_ = (uint8_t *)(si->base + d->d_un.d_ptr);
			break;
		case DT_ANDROID_RELSZ:
			si->android_relocs_size_ = d->d_un.d_val;
			break;
		case DT_ANDROID_RELA:
			DL_ERR("unsupported DT_ANDROID_RELA in \"%s\"", si->name);
			goto fail;
		case DT_ANDROID_RELASZ:
			DL_ERR("unsupported DT_ANDROID_RELASZ in \"%s\"", si->name);
			goto fail;
#endif
		case DT_RELR:
		case DT_ANDROID_RELR:
			si->relr_ = (ElfW(Relr) *)(si->base + d->d_un.d_ptr);
			break;
		case DT_RELRSZ:
		case DT_ANDROID_RELRSZ:
			si->relr_count_ = d->d_un.d_val / sizeof(ElfW(Relr));
			break;
		case DT_INIT:
			si->init_func = (constructor_t)(si->base + d->d_un.d_ptr);
			DEBUG("%5d %s constructors (init func) found at %p\n",
			      apkenv_pid, si->name, si->init_func);
			break;
		case DT_FINI:
			si->fini_func = (void (*)(void))(si->base + d->d_un.d_ptr);
			DEBUG("%5d %s destructors (fini func) found at %p\n",
			      apkenv_pid, si->name, si->fini_func);
			break;
		case DT_INIT_ARRAY:
			si->init_array = (intptr_t *)(si->base + d->d_un.d_ptr);
			DEBUG("%5d %s constructors (init_array) found at %p\n",
			      apkenv_pid, si->name, si->init_array);
			break;
		case DT_INIT_ARRAYSZ:
			si->init_array_count = ((size_t)d->d_un.d_val) / sizeof(ElfW(Addr));
			break;
		case DT_PREINIT_ARRAY:
			si->preinit_array = (intptr_t *)(si->base + d->d_un.d_ptr);
			break;
		case DT_PREINIT_ARRAYSZ:
			si->preinit_array_count = ((size_t)d->d_un.d_val) / sizeof(ElfW(Addr));
			break;
		case DT_FINI_ARRAY:
			si->fini_array = (intptr_t *)(si->base + d->d_un.d_ptr);
			DEBUG("%5d %s destructors (fini_array) found at %p\n",
			      apkenv_pid, si->name, si->fini_array);
			break;
		case DT_FINI_ARRAYSZ:
			si->fini_array_count = ((size_t)d->d_un.d_val) / sizeof(ElfW(Addr));
			break;
		case DT_SONAME:
			soname = d->d_un.d_val;
			break;
		case DT_RUNPATH:
			runpath = d->d_un.d_val;
			break;
		case DT_SYMBOLIC:
			si->symbolic = true;
			break;
		case DT_FLAGS:
			si->symbolic |= (d->d_un.d_val & DF_SYMBOLIC) != 0;
			has_text_relocations |= (d->d_un.d_val & DF_TEXTREL) != 0;
			break;
		case DT_FLAGS_1:
			if (d->d_un.d_val & DF_1_NODELETE)
				si->rtld_flags |= RTLD_NODELETE;
			/* An executable is always a member of the global group. */
			if (d->d_un.d_val & (DF_1_GLOBAL | DF_1_PIE)) {
				si->rtld_flags |= RTLD_GLOBAL;
				si->in_global_group = true;
			}
			si->is_program = (d->d_un.d_val & DF_1_PIE) != 0;
			break;
		case DT_TEXTREL:
			has_text_relocations = true;
			break;
		case DT_VERSYM:
			si->versym = (const ElfW(Versym) *)(si->base + d->d_un.d_ptr);
			break;
		case DT_VERDEF:
			si->verdef = (const char *)(si->base + d->d_un.d_ptr);
			break;
		case DT_VERDEFNUM:
			si->verdef_count = d->d_un.d_val;
			break;
		case DT_VERNEED:
			si->verneed = (const char *)(si->base + d->d_un.d_ptr);
			break;
		case DT_VERNEEDNUM:
			si->verneed_count = d->d_un.d_val;
			break;
		}
	}

	DEBUG("%5d si->base = 0x%016lx, si->strtab = %p, si->symtab = %p\n",
	      apkenv_pid, si->base, si->strtab, si->symtab);

	if (si->nbucket == 0) {
		DL_ERR("empty/missing DT_HASH/DT_GNU_HASH in \"%s\" (new hash type from the future?)", si->fullpath);
		goto fail;
	}
	if (!si->strtab || !si->symtab) {
		DL_ERR("empty/missing %s in \"%s\"", si->strtab ? "DT_SYMTAB" : "DT_STRTAB", si->fullpath);
		goto fail;
	}
	if (has_text_relocations && (sizeof(void *) == 8 || apkenv_target_sdk_version >= 23)) {
		DL_ERR("\"%s\" has text relocations (https://android.googlesource.com/platform/bionic/+/master/"
		       "android-changes-for-ndk-developers.md#Text-Relocations-Enforced-for-API-level-23)", si->fullpath);
		goto fail;
	}

	if (is_executable && si->is_program && !apkenv_executable) {
		apkenv_executable = si;
		for (ElfW(Dyn) *d = si->dynamic; d->d_tag != DT_NULL; d++) {
			if (d->d_tag == DT_DEBUG)
				d->d_un.d_val = (uintptr_t)&apkenv_guest_debug;
		}
	}
	if (soname)
		si->soname = si->strtab + soname;
	if (runpath)
		si->runpath = si->strtab + runpath;
	return true;

fail:
	ERROR("failed to read %s: %s\n", si->name, apkenv_linker_get_error());
	return false;
}

static bool apkenv_relocate(soinfo *si)
{
	if (si->android_relocs_) {
		DEBUG("[ %5d relocating %s android_relocs]\n", apkenv_pid, si->name);
		if (!apkenv_relocate_android_relocs(si))
			goto fail;
	}

#if defined(USE_RELA)
	if (si->plt_rela != NULL) {
		DEBUG("[ %5d relocating %s plt ]\n", apkenv_pid, si->name);
		if (apkenv_reloc_library(si, si->plt_rela, si->plt_rela_count))
			goto fail;
	}

	if (si->rela != NULL) {
		DEBUG("[ %5d relocating %s ]\n", apkenv_pid, si->name);
		if (apkenv_reloc_library(si, si->rela, si->rela_count))
			goto fail;
	}
#else
	if (si->plt_rel) {
		DEBUG("[ %5d relocating %s plt ]\n", apkenv_pid, si->name);
		if (apkenv_reloc_library(si, si->plt_rel, si->plt_rel_count))
			goto fail;
	}
	if (si->rel) {
		DEBUG("[ %5d relocating %s ]\n", apkenv_pid, si->name);
		if (apkenv_reloc_library(si, si->rel, si->rel_count))
			goto fail;
	}
#endif

	if (si->relr_) {
		DEBUG("[ %5d relocating %s relr ]\n", apkenv_pid, si->name);
		if (!apkenv_relocate_relr(si))
			goto fail;
	}

	if(unlikely(die_because_of_missing_symbols)) {
		DL_ERR("couldn't find symbol(s) during relocation; LINKER_PRINT_MISSING_SYMBOLS_AND_DIE was set, so all missing symbols should be in the log");
		goto fail;
	}

	return true;

fail:
	ERROR("failed to link %s: %s\n", si->name, apkenv_linker_get_error());
	return false;
}

static bool apkenv_protect_relro(const soinfo *si)
{
	if (si->gnu_relro_start == 0 || si->gnu_relro_len == 0)
		return true;

	ElfW(Addr) start = (si->gnu_relro_start & ~PAGE_MASK);
	size_t len = (si->gnu_relro_start - start) + si->gnu_relro_len;
	if (mprotect((void *)(intptr_t)start, len, PROT_READ) < 0) {
		DL_ERR("can't enable GNU RELRO protection for \"%s\": %s", si->fullpath, strerror(errno));
		return false;
	}
	return true;
}

void dl_parse_library_path(const char *path, char *delim)
{
	size_t len;
	char *apkenv_ldpaths_bufp = apkenv_ldpaths_buf;
	int i = 0;

	len = apkenv_strlcpy(apkenv_ldpaths_buf, path, sizeof(apkenv_ldpaths_buf));

	while (i < LDPATH_MAX && (apkenv_ldpaths[i] = strsep(&apkenv_ldpaths_bufp, delim))) {
		if (*apkenv_ldpaths[i] != '\0')
			++i;
	}

	/* Forget the last path if we had to truncate; this occurs if the 2nd to
	 * last char isn't '\0' (i.e. not originally a delim). */
	if (i > 0 && len >= sizeof(apkenv_ldpaths_buf) &&
	    apkenv_ldpaths_buf[sizeof(apkenv_ldpaths_buf) - 2] != '\0') {
		apkenv_ldpaths[i - 1] = NULL;
	} else {
		apkenv_ldpaths[i] = NULL;
	}
}

void bionic_android_get_LD_LIBRARY_PATH(char *buffer, size_t size)
{
	size_t length = 0;

	if (size)
		*buffer = 0;
	apkenv_lock();
	for (const char **path = apkenv_ldpaths; *path && length < size; path++)
		length += snprintf(buffer + length, size - length, "%s%s", length ? ":" : "", *path);
	apkenv_unlock();
}

/* The path of the application stays at the end, because the shim finds the libraries of the application only there. */
void bionic_android_update_LD_LIBRARY_PATH(const char *ld_library_path)
{
	static char *initial;
	char path[LDPATH_BUFSIZE];
	size_t length = 0;

	apkenv_lock();
	if (!initial) {
		path[0] = 0;
		for (const char **directory = apkenv_ldpaths; *directory; directory++)
			length += format_buffer(path + length, sizeof(path) - length, ":%s", *directory);
		if (!(initial = strdup(path)))
			abort();
	}
	if (ld_library_path && format_buffer(path, sizeof(path), "%s%s", ld_library_path, initial) < (int)sizeof(path))
		dl_parse_library_path(path, ":");
	apkenv_unlock();
}
