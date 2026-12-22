#include <limits.h>
#include <stdbool.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <asm/prctl.h>
#endif

#include "linker.h"
#include "linker_tls.h"

struct tls_module {
	size_t generation; // 0 for a free slot
	const void *template_base;
	size_t template_size;
	size_t size;
	size_t align;
	intptr_t static_offset; // from the thread pointer, or 0 for a dynamic module
};

/* The layout of Android 12. A new array has the double size, and the old one lives until the thread ends. */
struct dtv {
	size_t count;
	struct dtv *next;
	size_t generation;
	void *modules[];
};

struct allocated_dtv {
	size_t destructor_rounds;
	struct dtv dtv;
};

#define DTV_HEADER_WORDS (sizeof(struct dtv) / sizeof(void *))

static struct dtv empty_dtv;

static pthread_rwlock_t modules_lock = PTHREAD_RWLOCK_INITIALIZER;
static struct tls_module modules[SO_MAX + 2];
static size_t module_count;
static size_t last_generation;

static struct {
	intptr_t start;
	char *area_template;
	size_t size;
	intptr_t used; // the distance between the thread pointer and the free part
} static_area;

#if defined(__x86_64__) || defined(__i386__)
#define TLS_BELOW_THREAD_POINTER 1
#else
#define TLS_BELOW_THREAD_POINTER 0
#endif

#if HAS_OWN_THREAD_POINTER
bool __tls_has_own_thread_pointer;
#endif

static inline void *thread_pointer(void)
{
#if HAS_OWN_THREAD_POINTER
	if (__tls_has_own_thread_pointer) {
		void *pointer;
#if defined(__arm__)
		__asm__("mrc p15, 0, %0, c13, c0, 2" : "=r"(pointer));
#else
		__asm__("mov %%gs:0, %0" : "=r"(pointer));
#endif
		return pointer;
	}
#endif
	return __builtin_thread_pointer();
}

// another thread can hold the lock during a fork
static void reset_modules_lock(void)
{
	modules_lock = (pthread_rwlock_t)PTHREAD_RWLOCK_INITIALIZER;
}

__attribute__((constructor)) static void register_fork_handler(void)
{
	pthread_atfork(NULL, NULL, reset_modules_lock);
}

static pthread_key_t dtv_key;
static pthread_once_t dtv_key_once = PTHREAD_ONCE_INIT;

static void free_dtv(void *ptr);

static void create_dtv_key(void)
{
	if (pthread_key_create(&dtv_key, free_dtv)) {
		fprintf(stderr, "bionic linker: no pthread key is available for thread-local storage\n");
		abort();
	}
}

#if defined(__x86_64__) && defined(__GLIBC__)
/* Android has a pointer to the generation in this slot, and the slot is an unused field of the thread structure of glibc. */
#define DTV_SLOT "%%fs:64"

static inline struct dtv *get_dtv(void)
{
	char *generation;
	__asm__("mov " DTV_SLOT ", %0" : "=r"(generation));
	// the slot of a new thread is empty
	return generation ? (struct dtv *)(generation - offsetof(struct dtv, generation)) : NULL;
}

static void set_dtv_slot(struct dtv *dtv)
{
	__asm__ volatile("mov %0, " DTV_SLOT : : "r"(&dtv->generation));
#if HAS_OWN_THREAD_POINTER
	if (__tls_has_own_thread_pointer)
		((void **)thread_pointer())[8] = &dtv->generation;
#endif
}

__attribute__((constructor)) static void initialize_dtv_slot(void)
{
	set_dtv_slot(&empty_dtv);
}
#else
static inline struct dtv *get_dtv(void)
{
	pthread_once(&dtv_key_once, create_dtv_key);
	return pthread_getspecific(dtv_key);
}

static void set_dtv_slot(struct dtv *dtv)
{
#if HAS_OWN_THREAD_POINTER
	if (__tls_has_own_thread_pointer)
		*(void **)thread_pointer() = &dtv->generation;
#endif
}
#endif

static void set_dtv(struct dtv *dtv)
{
	pthread_once(&dtv_key_once, create_dtv_key);
	if (pthread_setspecific(dtv_key, dtv)) {
		fprintf(stderr, "bionic linker: cannot allocate thread-local storage\n");
		abort();
	}
	set_dtv_slot(dtv);
}

static void free_block(void *block)
{
	const uintptr_t start = (uintptr_t)thread_pointer() + static_area.start;
	if ((uintptr_t)block - start >= static_area.size)
		free(block);
}

static void free_dtv(void *ptr)
{
	struct dtv *dtv = ptr;
	struct allocated_dtv *allocated = (struct allocated_dtv *)((char *)dtv - offsetof(struct allocated_dtv, dtv));

	// the destructors of other keys can still use thread-local variables, so keep them until the last round
	if (++allocated->destructor_rounds < PTHREAD_DESTRUCTOR_ITERATIONS && !pthread_setspecific(dtv_key, dtv))
		return;

	set_dtv_slot(&empty_dtv);
	for (size_t i = 0; i < dtv->count; i++)
		free_block(dtv->modules[i]);
	while (dtv && dtv != &empty_dtv) {
		struct dtv *next = dtv->next;
		free((char *)dtv - offsetof(struct allocated_dtv, dtv));
		dtv = next;
	}
}

void __tls_set_static_area(intptr_t start, char *area_template, size_t size)
{
	static_area.start = start;
	static_area.area_template = area_template;
	static_area.size = size;
}

#if HAS_OWN_THREAD_POINTER
/* Android code reads the thread pointer from this block, and the code of the host keeps the register of the host. */
#if defined(__arm__)
struct own_block {
	size_t destructor_rounds;
	void *before[15]; // Android has slots at negative offsets
	void *slots[2];
	char area[];
};

#define OWN_AREA_OFFSET (2 * sizeof(void *))

_Static_assert(offsetof(struct own_block, slots) == 64, "the thread pointer must have the alignment of a program");

#define AREA_BEFORE_BLOCK 0

static void set_thread_pointer(struct own_block *block)
{
	__asm__ volatile("mcr p15, 0, %0, c13, c0, 2" : : "r"(block->slots));
}

static void set_slots(struct own_block *block)
{
	memcpy(block->area, static_area.area_template, static_area.size);
	block->slots[0] = &empty_dtv.generation;
}
#else
struct own_block {
	void *slots[12];
	size_t destructor_rounds;
};

#define OWN_AREA_OFFSET (-(intptr_t)size)
#define AREA_BEFORE_BLOCK static_area.size

static void set_thread_pointer(struct own_block *block)
{
	syscall(SYS_arch_prctl, ARCH_SET_GS, block);
}

static void set_slots(struct own_block *block)
{
	memcpy((char *)block - static_area.size, static_area.area_template, static_area.size);
	block->slots[0] = block;
	__asm__("mov %%fs:0x28, %0" : "=r"(block->slots[5])); // the stack guard
	block->slots[8] = &empty_dtv.generation;
}
#endif

static pthread_key_t own_block_key;
static struct own_block *first_block;

static void free_own_block(void *value)
{
	struct own_block *block = value;
	if (++block->destructor_rounds < PTHREAD_DESTRUCTOR_ITERATIONS && !pthread_setspecific(own_block_key, block))
		return;
	set_thread_pointer(first_block);
	free((char *)block - AREA_BEFORE_BLOCK);
}

bool __tls_use_own_thread_pointer(const void *area, size_t size)
{
	char *copy = malloc(size);
	// this key must have a higher number than the key of the DTV, because the destructor of the DTV uses the block
	pthread_once(&dtv_key_once, create_dtv_key);
	if (!copy || pthread_key_create(&own_block_key, free_own_block))
		return false;
	memcpy(copy, area, size);
	__tls_set_static_area(OWN_AREA_OFFSET, copy, size);
	__tls_has_own_thread_pointer = true;
	return true;
}

void *__tls_allocate_block(void)
{
	char *memory;
	if (posix_memalign((void **)&memory, 64, sizeof(struct own_block) + static_area.size))
		return NULL;
	struct own_block *block = (struct own_block *)(memory + AREA_BEFORE_BLOCK);
	memset(block, 0, sizeof(*block));
	set_slots(block);
	return block;
}

void __tls_use_block(void *value, void *thread)
{
	struct own_block *block = value;
	block->slots[1] = thread;
	set_thread_pointer(block);
	if (first_block)
		pthread_setspecific(own_block_key, block);
	else
		first_block = block;
}

void __tls_free_block(void *block)
{
	if (block)
		free((char *)block - AREA_BEFORE_BLOCK);
}

#if defined(__arm__)
/* Changes each "mrc p15, 0, rX, c13, c0, 3" to "mrc p15, 0, rX, c13, c0, 2" in ARM and Thumb code. */
void __tls_change_thread_register(void *start, void *end)
{
	for (uint16_t *code = start; code + 1 < (uint16_t *)end; code++) {
		uint16_t *low = code[0] == 0xee1d ? &code[1] : code[1] == 0xee1d ? &code[0] : NULL;
		if (low && (*low & 0x0fff) == 0x0f70)
			*low ^= 0x0020;
	}
}
#else
/* An instruction before the access loads the offset of a variable: "mov name@gottpoff(%rip), %reg" or "mov $name@tpoff, %reg". */
static bool loads_offset(const uint8_t *start, const uint8_t *access, uint8_t reg)
{
	for (const uint8_t *code = access - 7; code >= start && code >= access - 24; code--) {
		if (code[0] == 0x48 && ((code[1] == 0x8b && code[2] == (0x05 | reg << 3)) || (code[1] == 0xc7 && code[2] == (0xc0 | reg))))
			return true;
	}
	return false;
}

/* Changes the prefix FS to GS in the instructions that compilers use for the thread pointer and the variables of an executable.
 * The stack guard has the same value in both blocks, and BoringSSL calculates a checksum of code that reads it. */
void __tls_change_thread_register(void *start, void *end)
{
	static const uint8_t opcodes[] = { 0x03, 0x2b, 0x33, 0x39, 0x3b, 0x83, 0x89, 0x8b, 0xc7 };
	for (uint8_t *code = start; code + 9 <= (uint8_t *)end; code++) {
		if (*code != 0x64)
			continue;
		const uint8_t *opcode = (code[1] & 0xf0) == 0x40 ? &code[2] : &code[1];
		if (!memchr(opcodes, *opcode, sizeof(opcodes)))
			continue;
		const uint8_t mode = opcode[1] & 0xc7;
		int32_t offset;
		memcpy(&offset, &opcode[3], sizeof(offset));
		const bool is_constant = mode == 4 && opcode[2] == 0x25 && offset >= static_area.start && offset < (int)offsetof(struct own_block, destructor_rounds) && offset != 0x28;
		const bool is_access = mode < 4 && (*opcode == 0x83 || *opcode == 0x89 || *opcode == 0x8b);
		if (is_constant || (is_access && loads_offset(start, code, mode)))
			*code = 0x65;
	}
}
#endif
#endif

/* The static linker fixes the place of an executable: next to the thread pointer, or after the two words of the ABI. */
static intptr_t allocate_static(size_t size, size_t align, bool is_executable)
{
	const intptr_t mask = -(intptr_t)align;
	const intptr_t used = is_executable ? (TLS_BELOW_THREAD_POINTER ? 0 : 2 * sizeof(void *)) : static_area.used;
	const intptr_t offset = TLS_BELOW_THREAD_POINTER ? -((used + (intptr_t)(size + align) - 1) & mask) : (used + (intptr_t)align - 1) & mask;

	if (offset < static_area.start || offset + (intptr_t)size > static_area.start + (intptr_t)static_area.size)
		return 0;
	static_area.used = TLS_BELOW_THREAD_POINTER ? -offset : offset + (intptr_t)size;
	return offset;
}

bool __tls_static_offset(size_t id, intptr_t *offset)
{
	*offset = id ? modules[id - 1].static_offset : 0;
	return *offset != 0;
}

void __tls_initialize_static_module(size_t id)
{
	intptr_t offset;
	if (!__tls_static_offset(id, &offset))
		return;
	const struct tls_module *module = &modules[id - 1];
	char *targets[] = { static_area.area_template + offset - static_area.start, (char *)thread_pointer() + offset };
	for (size_t i = 0; i < 2; i++) {
		memcpy(targets[i], module->template_base, module->template_size);
		memset(targets[i] + module->template_size, 0, module->size - module->template_size);
	}
}

/* A signal handler can also use a thread-local variable. pthread_sigmask of glibc opens signal 32, so use the system call. */
static void lock_modules(int (*lock)(pthread_rwlock_t *), uint64_t *old)
{
	const uint64_t all = ~UINT64_C(0);
	syscall(SYS_rt_sigprocmask, SIG_BLOCK, &all, old, sizeof(all));
	lock(&modules_lock);
}

static void unlock_modules(const uint64_t *old)
{
	pthread_rwlock_unlock(&modules_lock);
	syscall(SYS_rt_sigprocmask, SIG_SETMASK, old, NULL, sizeof(*old));
}

/* The caller holds the linker lock. */
size_t __tls_register_module(const void *template_base, size_t template_size, size_t size, size_t align, bool is_executable, bool is_static)
{
	/* The static linker writes module 1 into an executable, and module 2 belongs to the C library of Android. */
	for (size_t i = is_executable ? 0 : 2; i < sizeof(modules) / sizeof(*modules); i++) {
		struct tls_module *module = &modules[i];
		if (module->generation)
			continue;
		uint64_t old;
		lock_modules(pthread_rwlock_wrlock, &old);
		module->template_base = template_base;
		module->template_size = template_size;
		module->size = size;
		module->static_offset = is_static ? allocate_static(size, align ?: 1, is_executable) : 0;
		module->align = align < sizeof(void *) ? sizeof(void *) : align;
		if (module_count <= i)
			module_count = i + 1;
		module->generation = last_generation + 1;
		__atomic_store_n(&last_generation, module->generation, __ATOMIC_RELEASE);
		unlock_modules(&old);
		return i + 1;
	}

	return 0;
}

/* The caller holds the linker lock. Each thread frees its block after the next change of the generation, or at its exit. */
void __tls_unregister_module(size_t id)
{
	if (!id)
		return;
	uint64_t old;
	lock_modules(pthread_rwlock_wrlock, &old);
	modules[id - 1].generation = 0;
	modules[id - 1].static_offset = 0;
	unlock_modules(&old);
}

void *__tls_find_block(size_t id)
{
	const size_t slot = id - 1;
	if (modules[slot].static_offset)
		return (char *)thread_pointer() + modules[slot].static_offset;
	const struct dtv *dtv = get_dtv();
	return dtv && slot < dtv->count && modules[slot].generation <= dtv->generation ? dtv->modules[slot] : NULL;
}

static struct dtv *update_dtv(struct dtv *old)
{
	const size_t generation = last_generation;
	const size_t count = module_count;
	struct dtv *dtv = old ? old : &empty_dtv;

	if (dtv->generation == generation)
		return dtv;
	if (count > dtv->count) {
		size_t words = DTV_HEADER_WORDS + count;
		words = (size_t)1 << (8 * sizeof(long) - __builtin_clzl(words - 1));
		struct allocated_dtv *allocated = calloc(1, offsetof(struct allocated_dtv, dtv) + words * sizeof(void *));
		if (!allocated)
			return NULL;
		memcpy(&allocated->dtv, dtv, sizeof(*dtv) + dtv->count * sizeof(dtv->modules[0]));
		allocated->dtv.count = words - DTV_HEADER_WORDS;
		allocated->dtv.next = dtv;
		dtv = &allocated->dtv;
	}
	for (size_t i = 0; i < dtv->count; i++) {
		const size_t module_generation = i < count ? modules[i].generation : 0;
		if (module_generation && modules[i].static_offset) {
			dtv->modules[i] = (char *)thread_pointer() + modules[i].static_offset;
		} else if (!module_generation || module_generation > dtv->generation) {
			free_block(dtv->modules[i]);
			dtv->modules[i] = NULL;
		}
	}
	dtv->generation = generation;
	set_dtv(dtv);
	return dtv;
}

__attribute__((noinline)) static uintptr_t get_address_slowly(const struct tls_index *idx)
{
	// module 0 is an undefined weak symbol, and its address is NULL
	if (idx->module == 0)
		return 0;

	uint64_t old;
	lock_modules(pthread_rwlock_rdlock, &old);
	const size_t slot = idx->module - 1;
	const struct tls_module *module = &modules[slot];
	struct dtv *dtv = update_dtv(get_dtv());
	if (dtv && !dtv->modules[slot]) {
		void *block = NULL;
		if (posix_memalign(&block, module->align, module->size)) {
			dtv = NULL;
		} else {
			memcpy(block, module->template_base, module->template_size);
			memset((char *)block + module->template_size, 0, module->size - module->template_size);
			dtv->modules[slot] = block;
		}
	}
	if (!dtv) {
		// the compiler never checks the address of a thread-local variable
		fprintf(stderr, "bionic linker: cannot allocate thread-local storage\n");
		abort();
	}
	unlock_modules(&old);
	return (uintptr_t)dtv->modules[slot] + idx->offset;
}

/* this is called by the .so with the module id that we've put in during relocation */
#if defined(__i386__)
/* 32 bit x86 uses a different symbol name and calling convention, because
 * GNU decided that passing the parameter in a register is preferable and didn't
 * want the name to conflict with the de-facto standard by Sun (which always uses
 * native calling convention)
 *
 * glibc technically provides both, but bionic only supports the GNU version */
__attribute__((regparm(1)))
#endif
uintptr_t bionic___tls_get_addr(struct tls_index *idx)
{
	const struct dtv *dtv = get_dtv();
	const size_t slot = idx->module - 1;

	if (__builtin_expect(dtv && dtv->generation == __atomic_load_n(&last_generation, __ATOMIC_ACQUIRE) && slot < dtv->count, 1)) {
		void *block = dtv->modules[slot];
		if (__builtin_expect(block != NULL, 1))
			return (uintptr_t)block + idx->offset;
	}
	return get_address_slowly(idx);
}
