#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include "libc-malloc.h"

/* Nothing here can allocate memory, because malloc_disable() stops the allocator before these functions run. */

typedef void (*block_callback)(uintptr_t base, size_t size, void *arg);

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define WORD sizeof(size_t)
#define ALIGNMENT (2 * WORD)
#define PREVIOUS_IN_USE 1
#define MAPPED 2
#define FLAGS ((size_t)7)

// glibc aligns each heap of a thread arena to this size
#define HEAP_SIZE ((uintptr_t)(sizeof(void *) == 8 ? 64 : 1) << 20)

struct chunk {
	size_t previous_size;
	size_t head;
};

struct heap {
	uintptr_t arena;
	uintptr_t previous;
	size_t size;
	size_t writable_size;
};

struct region {
	uintptr_t start, end; // the memory that belongs to the allocator
	uintptr_t first;      // the first chunk
	bool is_mapped;       // the region has only one block
};

static const struct chunk *chunk_at(uintptr_t address)
{
	return (const struct chunk *)address;
}

static size_t size_at(uintptr_t address)
{
	return chunk_at(address)->head & ~FLAGS;
}

// A heap that is not the last one of its arena ends with two small chunks, and the second one has the size 0.
static bool is_fence(uintptr_t chunk, uintptr_t end)
{
	return end - chunk <= 4 * WORD && size_at(chunk) <= 2 * WORD;
}

static bool is_chain(uintptr_t chunk, uintptr_t end)
{
	while (end - chunk >= 2 * WORD && !is_fence(chunk, end)) {
		size_t size = size_at(chunk);
		if (size < 4 * WORD || size % ALIGNMENT || size > end - chunk || chunk_at(chunk)->head & MAPPED)
			return false;
		chunk += size;
		if (chunk == end)
			return true;
		if (end - chunk < 2 * WORD)
			return false;
		if (!(chunk_at(chunk)->head & PREVIOUS_IN_USE) && chunk_at(chunk)->previous_size != size)
			return false;
	}
	return end - chunk >= 2 * WORD;
}

static uintptr_t find_chain(uintptr_t start, uintptr_t limit, uintptr_t end)
{
	for (uintptr_t chunk = start; chunk < limit && end - chunk >= 4 * WORD; chunk += ALIGNMENT) {
		// the first chunk has no predecessor, and its flag says that the predecessor is in use
		if (chunk_at(chunk)->head & PREVIOUS_IN_USE && is_chain(chunk, end))
			return chunk;
	}
	return 0;
}

static bool find_heap(uintptr_t start, uintptr_t end, size_t page, struct region *region)
{
	const struct heap *heap = (const struct heap *)start;
	if (start % HEAP_SIZE || !heap->size || heap->size % page || heap->writable_size % page || heap->size > heap->writable_size ||
	    heap->writable_size > HEAP_SIZE || heap->size > end - start)
		return false;
	uintptr_t offset = heap->arena % HEAP_SIZE;
	if (offset < sizeof(*heap) || offset > 8 * WORD || heap->arena % WORD)
		return false;
	uintptr_t heap_end = start + heap->size, first = 0;
	if (heap->arena - offset != start) {
		first = find_chain(start + sizeof(*heap), start + 8 * WORD, heap_end);
	} else {
		// The arena ends with its current and its greatest size, and the first chunk follows.
		for (uintptr_t at = heap->arena; !first && at < start + page; at += WORD) {
			const size_t *sizes = (const size_t *)at;
			if (sizes[0] >= heap->size && !(sizes[0] % page) && sizes[1] >= sizes[0] && !(sizes[1] % page)) {
				uintptr_t chunk = (at + 2 * WORD + ALIGNMENT - 1) & -ALIGNMENT;
				first = find_chain(chunk, chunk + 1, heap_end);
			}
		}
	}
	*region = (struct region){ start, heap_end, first, false };
	return first;
}

// The first word of a block with its own mapping is the distance to the start of the mapping.
static bool is_mapped(uintptr_t start, uintptr_t chunk, uintptr_t end, size_t page, struct region *region)
{
	if (end - chunk < 4 * WORD || chunk_at(chunk)->previous_size != chunk - start || (chunk_at(chunk)->head & FLAGS) != MAPPED)
		return false;
	size_t size = size_at(chunk), total = chunk - start + size;
	// glibc 2.44 does not count the header
	if (total % page)
		total += 2 * WORD;
	if (size < 4 * WORD || size > end - chunk || total % page || total > end - start)
		return false;
	*region = (struct region){ start, start + total, chunk, true };
	return true;
}

static bool find_mapped(uintptr_t start, uintptr_t end, size_t page, struct region *region)
{
	// memalign() moves the block to the first or the second aligned address, and an old header can stay at the start.
	for (size_t alignment = ALIGNMENT; alignment < end - start; alignment *= 2) {
		uintptr_t block = (start + 2 * WORD + alignment - 1) & -alignment;
		for (int i = 0; i < 2; i++, block += alignment) {
			if (block > start + 2 * WORD && block < end && is_mapped(start, block - 2 * WORD, end, page, region))
				return true;
		}
	}
	return is_mapped(start, start, end, page, region);
}

struct map {
	uintptr_t start, end;
	bool is_anonymous;
	const char *rest; // the permissions and all that follows
	size_t name;      // the offset of the name in "rest"
	uintptr_t readable_end;
};

// glibc 2.42 makes guard pages with madvise(), and the memory map shows these pages as readable.
static uintptr_t find_unreadable(uintptr_t from, uintptr_t end, size_t page)
{
	enum { PAGES = 256 };
	struct iovec pages[PAGES];
	char bytes[PAGES];
	while (from < end) {
		int count = 0;
		for (; count < PAGES && from + count * page < end; count++)
			pages[count] = (struct iovec){ (void *)(from + count * page), 1 };
		ssize_t done = syscall(SYS_process_vm_readv, getpid(), &(struct iovec){ bytes, sizeof(bytes) }, 1L, pages, (long)count, 0L);
		if (done < 0 && errno != EFAULT)
			return end;
		from += done > 0 ? done * page : 0;
		if (done < count)
			return from;
	}
	return end;
}

static bool find_region(struct map *map, uintptr_t from, struct region *region)
{
	size_t page = getpagesize();
	uintptr_t brk_end = (uintptr_t)sbrk(0);
	if (map->is_anonymous && from < brk_end && brk_end <= map->end) {
		// the same mapping can start with the variables of the program
		uintptr_t first = find_chain(from, brk_end, brk_end);
		*region = (struct region){ first & -page, brk_end, first, false };
		if (first)
			return true;
		from = brk_end;
	}
	for (; map->is_anonymous && from < map->end; from += page) {
		if (from >= map->readable_end) {
			map->readable_end = find_unreadable(from, map->end, page);
			if (from == map->readable_end)
				continue;
		}
		if (find_heap(from, map->readable_end, page, region) || find_mapped(from, map->readable_end, page, region))
			return true;
	}
	return false;
}

static size_t cache_key;

void prepare_iteration(void)
{
	// A thread cache does not mark its free blocks for the next chunk, but since glibc 2.29 their second word has a key.
	volatile size_t *block = malloc(2 * WORD);
	if (block) {
		volatile uintptr_t address = (uintptr_t)block;
		block[1] = 0;
		free((void *)block);
		cache_key = ((volatile size_t *)address)[1];
	}
	// this also gives the blocks of the fast bins back
	malloc_trim(0);
}

static void report_blocks(const struct region *region, uintptr_t base, uintptr_t end, block_callback callback, void *arg)
{
	uintptr_t chunk = region->first;
	if (region->is_mapped) {
		uintptr_t block = chunk + 2 * WORD;
		if (block >= base && block < end)
			callback(block, malloc_usable_size((void *)block), arg);
		return;
	}
	while (region->end - chunk >= 2 * WORD && !is_fence(chunk, region->end)) {
		size_t size = size_at(chunk);
		uintptr_t next = chunk + size, block = chunk + 2 * WORD;
		// the last chunk is the free memory of the arena
		if (size < 4 * WORD || size > region->end - chunk || next == region->end || block >= end)
			return;
		if (block >= base && chunk_at(next)->head & PREVIOUS_IN_USE && !(cache_key && ((size_t *)block)[1] == cache_key))
			callback(block, size - WORD, arg);
		chunk = next;
	}
}

static bool parse_map(char *line, struct map *map)
{
	unsigned long start, end, inode;
	int rest = 0, name = 0;
	char access[5];
	if (sscanf(line, "%lx-%lx %n%4s %*x %*x:%*x %lu %n", &start, &end, &rest, access, &inode, &name) < 4 || !name)
		return false;
	bool is_anonymous = !inode && !strcmp(access, "rw-p") && (!line[name] || !strcmp(line + name, "[heap]"));
	*map = (struct map){ start, end, is_anonymous, line + rest, name - rest, start };
	return true;
}

static bool read_maps(int fd, bool (*function)(struct map *, void *), void *arg)
{
	char buffer[8192], text[128];
	size_t used = 0;
	ssize_t count;
	struct map last = { 0 };
	while ((count = TEMP_FAILURE_RETRY(read(fd, buffer + used, sizeof(buffer) - 1 - used))) > 0) {
		char *line = buffer, *end;
		used += count;
		buffer[used] = 0;
		for (; (end = strchr(line, '\n')); line = end + 1) {
			struct map map;
			*end = 0;
			if (!parse_map(line, &map))
				return false;
			// QEMU divides a mapping into many lines
			if (last.end == map.start && last.is_anonymous && map.is_anonymous) {
				last.end = map.end;
				continue;
			}
			if (last.end && !function(&last, arg))
				return false;
			last = map;
			if (map.is_anonymous) {
				snprintf(text, sizeof(text), "%s", map.rest);
				last.rest = text;
			} else if (!function(&last, arg)) {
				return false;
			} else {
				last.end = 0;
			}
		}
		used -= line - buffer;
		memmove(buffer, line, used);
	}
	return !count && (!last.end || function(&last, arg));
}

struct iteration {
	uintptr_t base, end;
	block_callback callback;
	void *arg;
};

static bool iterate_map(struct map *map, void *arg)
{
	const struct iteration *iteration = arg;
	struct region region;
	if (map->start >= iteration->end || map->end <= iteration->base)
		return true;
	for (uintptr_t from = map->start; from < map->end && find_region(map, from, &region); from = region.end)
		report_blocks(&region, iteration->base, iteration->end, iteration->callback, iteration->arg);
	return true;
}

int bionic_malloc_iterate(uintptr_t base, size_t size, block_callback callback, void *arg)
{
	struct iteration iteration = { base, size > UINTPTR_MAX - base ? UINTPTR_MAX : base + size, callback, arg };
	int saved = errno;
	int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	bool done = read_maps(fd, iterate_map, &iteration);
	close(fd);
	if (done)
		errno = saved;
	return done ? 0 : -1;
}

static bool write_map(int fd, const struct map *map, uintptr_t start, uintptr_t end, const char *name)
{
	char range[64];
	if (start == end)
		return true;
	int length = snprintf(range, sizeof(range), "%08lx-%08lx ", (unsigned long)start, (unsigned long)end);
	size_t rest = name ? map->name : strlen(map->rest);
	return write(fd, range, length) == length && write(fd, map->rest, rest) == (ssize_t)rest &&
	       (!name || write(fd, name, strlen(name)) == (ssize_t)strlen(name)) && write(fd, "\n", 1) == 1;
}

static bool copy_map(struct map *map, void *arg)
{
	int fd = *(int *)arg;
	struct region region;
	uintptr_t from = map->start;
	for (; from < map->end && find_region(map, from, &region); from = region.end) {
		if (!write_map(fd, map, from, region.start, NULL) || !write_map(fd, map, region.start, region.end, "[anon:libc_malloc]"))
			return false;
	}
	return write_map(fd, map, from, map->end, NULL);
}

int name_heap_in_maps(int maps, int flags)
{
	int copy = syscall(SYS_memfd_create, "maps", flags & O_CLOEXEC ? 1 : 0);
	if (copy >= 0 && read_maps(maps, copy_map, &copy)) {
		close(maps);
		maps = copy;
	} else if (copy >= 0) {
		close(copy);
	}
	lseek(maps, 0, SEEK_SET);
	return maps;
}
#else
void prepare_iteration(void)
{
}

int bionic_malloc_iterate(uintptr_t base, size_t size, block_callback callback, void *arg)
{
	return -1;
}

int name_heap_in_maps(int maps, int flags)
{
	return maps;
}
#endif
