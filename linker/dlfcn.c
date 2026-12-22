/*
 * Copyright (C) 2007 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *	  http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include <dlfcn.h>
#include <gelf.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#include "config.h"
#include "linker.h"

#include "../wrapper/wrapper.h"
#include "linker_debug.h"

#include "dlfcn.h"

/* This file hijacks the symbols stubbed out in libdl.so. */

static __thread char dl_err_buf[512];
static __thread const char *dl_err_str;

#ifndef PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
/* Assume musl */
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP {{PTHREAD_MUTEX_RECURSIVE}}
#endif

static pthread_mutex_t apkenv_dl_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

void apkenv_lock(void)
{
	pthread_mutex_lock(&apkenv_dl_lock);
}

void apkenv_unlock(void)
{
	pthread_mutex_unlock(&apkenv_dl_lock);
}

static void __attribute__((format(printf, 1, 2))) set_dlerror(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(dl_err_buf, sizeof(dl_err_buf), fmt, ap);
	va_end(ap);
	dl_err_str = dl_err_buf;
}

#ifndef __LP64__
/* 32-bit bionic has 0 for RTLD_NOW and 2 for RTLD_GLOBAL. Host code, such as ART, uses the host values. */
static int host_flags(int flags, const soinfo *caller)
{
	if (!caller)
		return flags;
	return (flags & ~2) | (flags & 2 ? RTLD_GLOBAL : 0) | (flags & RTLD_LAZY ? 0 : RTLD_NOW);
}
#else
#define host_flags(flags, caller) (flags)
#endif

/* An old application can use the handle as a pointer. Android gives other applications an odd value. */
static void *to_handle(soinfo *si)
{
	const bool is_old = apkenv_target_sdk_version && apkenv_target_sdk_version < 24;
	return is_old ? (void *)si : (void *)((uintptr_t)si | 1);
}

static void *from_handle(void *handle)
{
	void *si = (void *)((uintptr_t)handle & ~(uintptr_t)1);
	return do_we_have_this_handle(si) || apkenv_is_stale_handle(si) ? si : handle;
}

/* Code in anonymous memory has no library. */
static struct android_namespace_t *namespace_of(const void *caller)
{
	const soinfo *si = apkenv_find_containing_library(caller);
	Dl_info info;
	if (si)
		return si->primary_namespace;
	return dladdr(caller, &info) ? &apkenv_default_namespace : apkenv_anonymous_namespace;
}

static void *open_library(const char *filename, int flags, const struct android_dlextinfo *info, const void *caller)
{
	const uint64_t ext_flags = info ? info->flags : 0;
	void *handle = NULL;

	if (flags & ~(RTLD_NOW | RTLD_LAZY | RTLD_LOCAL | RTLD_GLOBAL | RTLD_NODELETE | RTLD_NOLOAD)) {
		set_dlerror("dlopen failed: invalid flags to dlopen: %x", flags);
		return NULL;
	}
	if (ext_flags & ~(uint64_t)ANDROID_DLEXT_VALID_FLAG_BITS) {
		set_dlerror("dlopen failed: invalid extended flags to android_dlopen_ext: 0x%llx", (unsigned long long)ext_flags);
		return NULL;
	}
	if ((ext_flags & (ANDROID_DLEXT_USE_LIBRARY_FD | ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET)) == ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET) {
		set_dlerror("dlopen failed: invalid extended flag combination (ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET without "
			    "ANDROID_DLEXT_USE_LIBRARY_FD): 0x%llx", (unsigned long long)ext_flags);
		return NULL;
	}
	if ((ext_flags & ANDROID_DLEXT_USE_NAMESPACE) && !info->library_namespace) {
		set_dlerror("dlopen failed: ANDROID_DLEXT_USE_NAMESPACE is set but extinfo->library_namespace is null");
		return NULL;
	}
	if (!filename)
		return dlopen(NULL, RTLD_NOW);

	apkenv_lock();
	soinfo *needed_by = apkenv_find_containing_library(caller);
	struct android_namespace_t *ns = ext_flags & ANDROID_DLEXT_USE_NAMESPACE ? info->library_namespace : namespace_of(caller);
	soinfo *si = apkenv_load(filename, host_flags(flags, needed_by), needed_by, ns, info, &handle);
	if (si) {
		apkenv_call_constructors_recursive(si);
		/* A program that opens its own file gets the handle of the main program. */
		handle = si->is_program && si == needed_by ? dlopen(NULL, RTLD_NOW) : to_handle(si);
	} else if (!handle) {
		set_dlerror("dlopen failed: %s", apkenv_linker_get_error());
	}
	apkenv_unlock();
	return handle;
}

void *bionic_dlopen(const char *filename, int flag)
{
	return open_library(filename, flag, NULL, __builtin_return_address(0));
}

void *bionic_android_dlopen_ext(const char *filename, int flags, const struct android_dlextinfo *info)
{
	return open_library(filename, flags, info, __builtin_return_address(0));
}

struct android_namespace_t *bionic_android_create_namespace(const char *name, const char *ld_library_path, const char *default_library_path,
							    uint64_t type, const char *permitted_when_isolated_path, struct android_namespace_t *parent)
{
	apkenv_lock();
	struct android_namespace_t *ns = apkenv_create_namespace(name, ld_library_path, default_library_path, type, permitted_when_isolated_path,
								 parent ? parent : namespace_of(__builtin_return_address(0)));
	apkenv_unlock();
	return ns;
}

static bool check_namespace_result(const char *function, bool result)
{
	if (!result)
		set_dlerror("%s failed: %s", function, apkenv_linker_get_error());
	apkenv_unlock();
	return result;
}

bool bionic_android_link_namespaces(struct android_namespace_t *from, struct android_namespace_t *to, const char *shared_libs_sonames)
{
	apkenv_lock();
	return check_namespace_result("android_link_namespaces", apkenv_link_namespaces(from, to, shared_libs_sonames));
}

bool bionic___loader_android_link_namespaces_all_libs(struct android_namespace_t *from, struct android_namespace_t *to)
{
	apkenv_lock();
	return check_namespace_result("android_link_namespaces_all_libs", apkenv_link_namespaces_all(from, to));
}

bool bionic_android_init_anonymous_namespace(const char *shared_libs_sonames, const char *library_search_path)
{
	apkenv_lock();
	return check_namespace_result("android_init_anonymous_namespace", apkenv_init_anonymous_namespace(shared_libs_sonames, library_search_path));
}

/* Without an ld.config.txt, only the default namespace has a name. */
struct android_namespace_t *bionic_android_get_exported_namespace(const char *name)
{
	return name && !strcmp(name, "default") ? &apkenv_default_namespace : NULL;
}

/* The linker keeps no warning for the user interface. */
void bionic_android_dlwarning(void *obj, void (*callback)(void *obj, const char *message))
{
	callback(obj, NULL);
}

int bionic_android_get_application_target_sdk_version(void)
{
	return apkenv_target_sdk_version ? apkenv_target_sdk_version : 31;
}

void bionic_android_set_application_target_sdk_version(int version)
{
	apkenv_target_sdk_version = version;
}

const char *bionic_dlerror(void)
{
	const char *tmp = dl_err_str;
	dl_err_str = NULL;
	return (const char *)tmp;
}

static bool is_main_program(void *handle)
{
	static void *main_program;
	if (!main_program)
		main_program = dlopen(NULL, RTLD_NOW);
	return handle == main_program;
}

static void *find_symbol(void *handle, struct symbol_name *symbol, const void *caller)
{
	const char *name = symbol->name;
	soinfo *found;
	ElfW(Sym) *sym;
	void *addr;

	/* allow overriding stuff even when the app specifies a particular .so; TODO: we should probably not do this */
	if ((addr = apkenv_lookup_wrapper(RTLD_DEFAULT, name)))
		return wrapper_create(name, addr);

	const bool is_global = handle == RTLD_DEFAULT || handle == RTLD_NEXT || is_main_program(handle);
	if (is_global) {
		sym = apkenv_lookup(symbol, &found, apkenv_find_containing_library(caller), handle == RTLD_NEXT);
	} else if (do_we_have_this_handle(handle)) {
		found = (soinfo *)handle;
		sym = apkenv_lookup_in_library(&found, symbol);
	} else {
		// a host library that is open with RTLD_LOCAL has its wrappers outside the global scope
		if (!(addr = apkenv_lookup_wrapper(handle, name)))
			addr = dlsym(handle, name);
		return addr ? wrapper_create(name, addr) : NULL;
	}

	if (sym) {
		if (GELF_ST_TYPE(sym->st_info) == STT_TLS)
			return (void *)bionic___tls_get_addr(&(struct tls_index){ found->tls_module_id, sym->st_value });
		return wrapper_create(name, (void *)(uintptr_t)apkenv_symbol_address(found, sym));
	}

	/* the host libraries come after all the app libraries */
	if (is_global && (addr = dlsym(RTLD_DEFAULT, name)))
		return wrapper_create(name, addr);

	return NULL;
}

static void *lookup_symbol(void *handle, const char *name, const char *version, const void *caller)
{
	struct symbol_name symbol = { .name = name, .version = version };
#ifndef __LP64__
	// 32-bit bionic has other values for these handles.
	if (handle == (void *)0xffffffff) {
		handle = RTLD_DEFAULT;
	} else if (handle == (void *)0xfffffffe) {
		handle = RTLD_NEXT;
	} else if (!handle) {
		set_dlerror("dlsym failed: library handle is null");
		return NULL;
	}
#endif

	if (!name) {
		set_dlerror("dlsym failed: symbol name is null");
		return NULL;
	}
	if (version)
		symbol.version_hash = apkenv_sysvhash_of(version);

	apkenv_lock();
	handle = from_handle(handle);
	const bool stale = apkenv_is_stale_handle(handle);
	void *addr = stale ? NULL : find_symbol(handle, &symbol, caller);
	apkenv_unlock();

	if (stale)
		set_dlerror("dlsym failed: invalid handle: %p", handle);
	else if (!addr && version)
		set_dlerror("undefined symbol: %s, version %s", name, version);
	else if (!addr)
		set_dlerror("undefined symbol: %s", name);
	return addr;
}

void *bionic_dlsym(void *handle, const char *symbol)
{
	return lookup_symbol(handle, symbol, NULL, __builtin_return_address(0));
}

void *bionic_dlvsym(void *handle, const char *symbol, const char *version)
{
	return lookup_symbol(handle, symbol, version, __builtin_return_address(0));
}

int bionic_dladdr(const void *addr, Dl_info *info)
{
	int ret = 0;

	pthread_mutex_lock(&apkenv_dl_lock);

	/* Determine if this address can be found in any library currently mapped */
	soinfo *si = apkenv_find_containing_library(addr);

	if (si) {
		memset(info, 0, sizeof(*info));

		info->dli_fname = si->fullpath;
		info->dli_fbase = (void *)(uintptr_t)si->base;

		/* Determine if any symbol in the library contains the specified address */
		ElfW(Sym) *sym = apkenv_find_containing_symbol(addr, si);

		if (sym != NULL) {
			info->dli_sname = si->strtab + sym->st_name;
			info->dli_saddr = (void *)(uintptr_t)(si->base + sym->st_value);
		}

		ret = 1;
	}

	pthread_mutex_unlock(&apkenv_dl_lock);

	/* don't use else because this shouldn't be inside the critical zone */
	if (!si) {
		ret = dladdr(addr, info);
		/* A program knows a function of the shim by its Android name. */
		if (ret && info->dli_sname && !strncmp(info->dli_sname, "bionic_", strlen("bionic_")))
			info->dli_sname += strlen("bionic_");
	}

	return ret;
}

/* Android has a table with one entry for each 256 KiB, and the libraries read only its size. */
size_t bionic___cfi_shadow_size(void)
{
	return __atomic_load_n(&apkenv_has_cfi_library, __ATOMIC_RELAXED) ? (size_t)1 << (sizeof(void *) == 8 ? 31 : 15) : 0;
}

static void check_cfi(uint64_t type, void *pointer, void *data, const void *caller)
{
	cfi_check_t check = NULL;
	Dl_info info;

	if (!__atomic_load_n(&apkenv_has_cfi_library, __ATOMIC_RELAXED))
		return;
	apkenv_lock();
	const soinfo *si = apkenv_find_library_at(pointer);
	bool known = si != NULL;
	if (si)
		check = si->cfi_check;
	if (!known && !(known = dladdr(pointer, &info) != 0) && (si = apkenv_find_containing_library(caller)))
		check = si->cfi_check;
	apkenv_unlock();

	/* The check of the caller refuses an address that is not in a library. */
	if (check)
		check(type, pointer, data);
	else if (!known)
		__builtin_trap();
}

void bionic___cfi_slowpath(uint64_t type, void *pointer)
{
	check_cfi(type, pointer, NULL, __builtin_return_address(0));
}

void bionic___cfi_slowpath_diag(uint64_t type, void *pointer, void *data)
{
	check_cfi(type, pointer, data, __builtin_return_address(0));
}

int bionic_dlclose(void *handle)
{
	apkenv_lock();
	handle = from_handle(handle);
	const bool ours = do_we_have_this_handle(handle);
	const bool stale = apkenv_is_stale_handle(handle);
	if (ours)
		apkenv_unload((soinfo *)handle);
	apkenv_unlock();
	if (!ours && (stale || !handle || dlclose(handle))) {
		set_dlerror("dlclose failed: invalid handle: %p", handle);
		return -1;
	}
	return 0;
}

#ifdef __GLIBC__
/* libc++ has its own implementation for a libc without this function, such as musl. */
extern void *__dso_handle;
int __cxa_thread_atexit_impl(void (*func)(void *), void *arg, void *dso);

struct thread_destructor {
	void (*func)(void *);
	void *arg;
	soinfo *si;
};

static void run_thread_destructor(void *data)
{
	struct thread_destructor destructor = *(struct thread_destructor *)data;
	free(data);
	destructor.func(destructor.arg);
	apkenv_lock();
	apkenv_unload(destructor.si);
	apkenv_unlock();
}

/* A library with pending destructors stays loaded after dlclose. */
int bionic___cxa_thread_atexit_impl(void (*func)(void *), void *arg, void *dso)
{
	apkenv_lock();
	soinfo *si = apkenv_find_containing_library(dso);
	if (si)
		si->group_root->refcount++;
	apkenv_unlock();
	if (!si)
		return __cxa_thread_atexit_impl(func, arg, dso);

	struct thread_destructor *destructor = malloc(sizeof(*destructor));
	if (!destructor)
		abort();
	*destructor = (struct thread_destructor){ func, arg, si };
	return __cxa_thread_atexit_impl(run_thread_destructor, destructor, &__dso_handle);
}
#endif

#if defined(__arm__)
//					 0000000 00011111 111112 22222222 2333333 333344444444445555555
//					 0123456 78901234 567890 12345678 9012345 678901234567890123456
#define ANDROID_LIBDL_STRTAB \
	"dlopen\0dlclose\0dlsym\0dlerror\0dladdr\0dl_unwind_find_exidx\0"

_Unwind_Ptr bionic_dl_unwind_find_exidx(_Unwind_Ptr pc, int *pcount);

#elif defined(__aarch64__) || defined(__i386__) || defined(__mips__) || defined(__x86_64__)
//					 0000000 00011111 111112 22222222 2333333 3333444444444455
//					 0123456 78901234 567890 12345678 9012345 6789012345678901
#define ANDROID_LIBDL_STRTAB \
	"dlopen\0dlclose\0dlsym\0dlerror\0dladdr\0dl_iterate_phdr\0"
int bionic_dl_iterate_phdr(int (*cb)(struct dl_phdr_info *info, size_t size, void *data), void *data);

#else
#error Unsupported architecture. Only ARM and x86 are presently supported.
#endif

static ElfW(Sym) apkenv_libdl_symtab[7];

/* Fake out a hash table with a single bucket.
 * A search of the hash table will look through
 * apkenv_libdl_symtab starting with index [1], then
 * use apkenv_libdl_chains to find the next index to
 * look at.  apkenv_libdl_chains should be set up to
 * walk through every element in apkenv_libdl_symtab,
 * and then end with 0 (sentinel value).
 *
 * I.e., apkenv_libdl_chains should look like
 * { 0, 2, 3, ... N, 0 } where N is the number
 * of actual symbols, or nelems(apkenv_libdl_symtab)-1
 * (since the first element of apkenv_libdl_symtab is not
 * a real symbol).
 *
 * (see _elf_lookup())
 *
 * Note that adding any new symbols here requires
 * stubbing them out in libdl.
 */
static unsigned apkenv_libdl_buckets[1] = {1};
static unsigned apkenv_libdl_chains[7] = {0, 2, 3, 4, 5, 6, 0};

soinfo apkenv_libdl_info = {
    .name = "libdl.so",
    .soname = "libdl.so",
    .flags = FLAG_LINKED,
    .rtld_flags = RTLD_GLOBAL | RTLD_NODELETE,
    .group_root = &apkenv_libdl_info,
    .primary_namespace = &apkenv_default_namespace,

    .strtab = ANDROID_LIBDL_STRTAB,
    .symtab = apkenv_libdl_symtab,

    .nbucket = 1,
    .nchain = 7,
    .bucket = apkenv_libdl_buckets,
    .chain = apkenv_libdl_chains,
};

struct override_map lib_override_map;

__attribute__((constructor)) void construct(void)
{
	const ElfW(Sym) symtab[sizeof(apkenv_libdl_symtab) / sizeof(apkenv_libdl_symtab[0])] = {
		// total length of apkenv_libdl_info.strtab, including trailing 0
		// This is actually the the STH_UNDEF entry. Technically, it's
		// supposed to have st_name == 0, but instead, it points to an index
		// in the strtab with a \0 to make iterating through the symtab easier.
		{
		  .st_name = sizeof(ANDROID_LIBDL_STRTAB) - 1,
		}, {
		  .st_name = 0,   // starting index of the name in apkenv_libdl_info.strtab
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dlopen,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		}, {
		  .st_name = 7,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dlclose,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		}, {
		  .st_name = 15,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dlsym,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		}, {
		  .st_name = 21,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dlerror,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		}, {
		  .st_name = 29,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dladdr,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		},
#if defined(__arm__)
		{
		  .st_name = 36,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dl_unwind_find_exidx,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		},
#elif defined(__aarch64__) || defined(__i386__) || defined(__mips__) || defined(__x86_64__)
		{
		  .st_name = 36,
		  .st_value = (ElfW(Addr))(uintptr_t)bionic_dl_iterate_phdr,
		  .st_info = STB_GLOBAL << 4,
		  .st_shndx = 1,
		},
#endif
	};
	memcpy(apkenv_libdl_symtab, symtab, sizeof(symtab));

	apkenv_debug_verbosity = getenv("LINKER_VERBOSE") != NULL;

	// the config files contain overrides like libc.so -> libc_bio.so.0
	const char *xdg_data_dirs = getenv("XDG_DATA_DIRS") ?: "/usr/local/share:/usr/share";
	char *cfg_path = malloc(strlen(xdg_data_dirs) + sizeof("/bionic_translation/cfg.d"));
	while (*xdg_data_dirs) {
		size_t len = strcspn(xdg_data_dirs, ":");
		memcpy(cfg_path, xdg_data_dirs, len);
		memcpy(cfg_path + len, "/bionic_translation/cfg.d", sizeof("/bionic_translation/cfg.d"));
		read_cfg_dir(&lib_override_map, cfg_path);
		xdg_data_dirs += len;
		xdg_data_dirs += strspn(xdg_data_dirs, ":");
	}
	free(cfg_path);
	read_cfg_dir(&lib_override_map, "/etc/bionic_translation/cfg.d");


	// since it seems to not be particularly trivial to figure out which
	// libs we should link ourselves and which libs we should leave to glibc,
	// we make the following design decision:
	// libs linked against bionic are precisely the libs found here
	const char *bionic_ld_library_path = getenv("BIONIC_LD_LIBRARY_PATH");

	// XXX SECURITY NOTE: There would normally be an suid check done here to make
	// extra sure we're not (as a linker) compromising the security guarantees
	// of suid executables.
	// However, since nobody sane should ever load this shim linker from an suid process,
	// we don't currently do said check
	if (bionic_ld_library_path) {
		dl_parse_library_path(bionic_ld_library_path, ":");
	} // it might make sense to not specify the env, for example translation layer code calls dl_parse_library_path directly with the app's lib dir
}
