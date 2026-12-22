#ifndef LINKER_TLS_H
#define LINKER_TLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct tls_index
{
	size_t module;
	size_t offset;
};

#ifdef __aarch64__
struct aarch64_tls_descriptor
{
	uintptr_t (*resolver_func)(struct aarch64_tls_descriptor *);
	struct tls_index *index;
};

uintptr_t tlsdesc_resolver_dynamic(struct aarch64_tls_descriptor *desc);
#endif

#if defined(__i386__)
uintptr_t __attribute__((regparm(1))) bionic____tls_get_addr(struct tls_index *idx);
#define bionic___tls_get_addr bionic____tls_get_addr
#else
uintptr_t bionic___tls_get_addr(struct tls_index *idx);
#endif

/* Returns the module id, or 0 if there are too many modules. */
size_t __tls_register_module(const void *template_base, size_t template_size, size_t size, size_t align, bool is_executable, bool is_static);
void __tls_unregister_module(size_t id);
/* Returns NULL if the calling thread has not used the module. */
void *__tls_find_block(size_t id);

/* Memory of the host program at a constant distance from the thread pointer. The host copies the template into each new thread. */
void __tls_set_static_area(intptr_t start, char *area_template, size_t size);
/* Returns false if the module does not use the static area. */
bool __tls_static_offset(size_t id, intptr_t *offset);
/* Copies the relocated image of a static module into the template and the calling thread. */
void __tls_initialize_static_module(size_t id);

#if defined(__GLIBC__) && (defined(__arm__) || defined(__x86_64__))
#define HAS_OWN_THREAD_POINTER 1
/* Gives the Android code its own thread pointer in a register that glibc does not use: TPIDRURW on ARM and GS on x86-64. The
 * program must call this function before it loads Android code, and each thread needs a block. The area starts two words after
 * the thread pointer on ARM and ends at the thread pointer on x86-64. */
bool __tls_use_own_thread_pointer(const void *area, size_t size);
void *__tls_allocate_block(void);
/* The block ends with the calling thread. */
void __tls_use_block(void *block, void *thread);
extern bool __tls_has_own_thread_pointer;
void __tls_free_block(void *block);
void __tls_change_thread_register(void *start, void *end);
#endif

#endif
