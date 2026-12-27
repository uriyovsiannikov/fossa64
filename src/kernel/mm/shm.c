#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/copy.h"
#include "kernel/errno.h"
#include "kernel/fd.h"
#include "kernel/vfs.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/pmm.h"
#include "kernel/shm.h"
#include "kernel/vmm.h"



static void shm_file_put(void *context);

static _Noreturn void
shm_invariant_failure(const char *message)
{
	klog(message);
	kernel_halt();
}

static bool
object_size(size_t page_count, size_t *size)
{
	if (page_count == 0 || page_count >
	    (SIZE_MAX - sizeof(struct shm_object)) / sizeof(uint64_t))
		return false;
	*size = sizeof(struct shm_object) + page_count * sizeof(uint64_t);
	return true;
}

static bool
zero_physical_page(uint64_t physical_address)
{
	uint64_t hhdm_offset = vmm_hhdm_offset();
	uint64_t virtual_address;
	volatile uint8_t *page;
	size_t i;

	if ((physical_address & (SHM_PAGE_SIZE - 1)) != 0 ||
	    hhdm_offset > UINT64_MAX - physical_address)
		return false;
	virtual_address = hhdm_offset + physical_address;
	if (SHM_PAGE_SIZE - 1 > UINTPTR_MAX - (uintptr_t)virtual_address)
		return false;
	page = (volatile uint8_t *)(uintptr_t)virtual_address;
	for (i = 0; i < SHM_PAGE_SIZE; i++)
		page[i] = 0;
	return true;
}

bool
shm_object_create(size_t page_count, struct shm_object **object_out)
{
	struct shm_object *object;
	size_t allocation_size;
	size_t allocated = 0;

	if (object_out == NULL)
		return false;
	*object_out = NULL;
	if (!object_size(page_count, &allocation_size))
		return false;
	object = kheap_alloc(allocation_size);
	if (object == NULL)
		return false;
	object->references = 1;
	object->writable = true;
	object->file = NULL;
	object->page_count = page_count;
	while (allocated < page_count) {
		if (!pmm_alloc_page(&object->pages[allocated]))
			goto fail;
		if (!zero_physical_page(object->pages[allocated])) {
			if (!pmm_free_page(object->pages[allocated]))
				shm_invariant_failure(
				    "panic: failed to roll back shared page\n");
			goto fail;
		}
		allocated++;
	}
	*object_out = object;
	return true;

fail:
	while (allocated != 0) {
		allocated--;
		if (!pmm_free_page(object->pages[allocated]))
			shm_invariant_failure(
			    "OpenSillicon panic: failed to roll back shared pages\n");
	}
	if (!kheap_free(object))
		shm_invariant_failure(
		    "OpenSillicon panic: failed to release shared metadata\n");
	return false;
}

/* The caller must already own a reference (or borrow one from an owned
 * mapping). Atomic counts do not make acquisition from a stale pointer safe. */
bool
shm_object_retain(struct shm_object *object)
{
	if (object == NULL)
		return false;
	uint64_t references = __atomic_load_n(&object->references, __ATOMIC_RELAXED);
	do {
		if (references == 0 || references == UINT64_MAX)
			return false;
	} while (!__atomic_compare_exchange_n(&object->references, &references,
	    references + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
	return true;
}

bool
shm_object_release(struct shm_object *object)
{
	size_t i;

	if (object == NULL)
		return false;
	uint64_t references = __atomic_load_n(&object->references, __ATOMIC_RELAXED);
	do {
		if (references == 0)
			return false;
	} while (!__atomic_compare_exchange_n(&object->references, &references,
	    references - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	if (references != 1)
		return true;
	if (object->file != NULL) {
		shm_file_put(object->file);
		return kheap_free(object);
	}
	for (i = 0; i < object->page_count; i++) {
		if (!pmm_free_page(object->pages[i]))
			shm_invariant_failure(
			    "OpenSillicon panic: failed to release shared page\n");
	}
	if (!kheap_free(object))
		shm_invariant_failure(
		    "OpenSillicon panic: failed to release shared metadata\n");
	return true;
}

static bool
mapping_range_valid(uint64_t base, const struct shm_object *object,
	uint64_t *end)
{
	uint64_t bytes;

	if (base == 0 || object == NULL ||
	    __atomic_load_n(&object->references, __ATOMIC_RELAXED) == 0 ||
	    (base & (SHM_PAGE_SIZE - 1)) != 0 ||
	    object->page_count > UINT64_MAX / SHM_PAGE_SIZE)
		return false;
	bytes = (uint64_t)object->page_count * SHM_PAGE_SIZE;
	if (bytes == 0 || base > UINT64_MAX - bytes)
		return false;
	*end = base + bytes;
	return true;
}

static bool
mapping_base_available(const struct shm_mapping_set *set, uint64_t base,
	uint64_t end)
{
	const struct shm_mapping *mapping;

	for (mapping = set->head; mapping != NULL; mapping = mapping->next) {
		uint64_t other_end;

		if (!mapping_range_valid(mapping->base, mapping->object, &other_end) ||
		    (base < other_end && mapping->base < end))
			return false;
	}
	return true;
}

static struct shm_mapping *
mapping_allocate(struct shm_mapping_set *set, uint64_t base,
	struct shm_object *object)
{
	struct shm_mapping *mapping;
	uint64_t end;

	if (set == NULL || !mapping_range_valid(base, object, &end) ||
	    !mapping_base_available(set, base, end))
		return NULL;
	mapping = kheap_alloc(sizeof(*mapping));
	if (mapping == NULL)
		return NULL;
	mapping->base = base;
	mapping->object = object;
	mapping->next = NULL;
	return mapping;
}

static void
mapping_publish(struct shm_mapping_set *set, struct shm_mapping *mapping)
{
	mapping->next = set->head;
	set->head = mapping;
}

void
shm_mapping_set_init(struct shm_mapping_set *set)
{
	if (set != NULL)
		set->head = NULL;
}

bool
shm_mapping_attach_owned(struct shm_mapping_set *set, uint64_t base,
	struct shm_object *object)
{
	struct shm_mapping *mapping = mapping_allocate(set, base, object);

	if (mapping == NULL)
		return false;
	/* Success transfers the caller's existing object reference to this node. */
	mapping_publish(set, mapping);
	return true;
}

static void
unmap_mapping(const struct shm_mapping *mapping,
	shm_unmap_page_callback unmap_page, void *context,
	size_t page_count)
{
	size_t i = page_count;

	while (i != 0) {
		uint64_t address;
		uint64_t physical;

		i--;
		address = mapping->base + (uint64_t)i * SHM_PAGE_SIZE;
		if (!unmap_page(context, address, &physical) ||
		    physical != mapping->object->pages[i])
			shm_invariant_failure(
			    "OpenSillicon panic: shared mapping rollback failed\n");
	}
}

bool
shm_mapping_detach(struct shm_mapping_set *set, uint64_t base,
	shm_unmap_page_callback unmap_page, void *context)
{
	struct shm_mapping **link;
	struct shm_mapping *mapping;

	if (set == NULL || unmap_page == NULL)
		return false;
	link = &set->head;
	while (*link != NULL && (*link)->base != base)
		link = &(*link)->next;
	if (*link == NULL)
		return false;
	mapping = *link;
	unmap_mapping(mapping, unmap_page, context,
	    mapping->object->page_count);
	*link = mapping->next;
	if (!shm_object_release(mapping->object) || !kheap_free(mapping))
		shm_invariant_failure(
		    "OpenSillicon panic: failed to detach shared mapping\n");
	return true;
}

void
shm_mapping_set_destroy(struct shm_mapping_set *set)
{
	struct shm_mapping *mapping;

	if (set == NULL)
		return;
	/* The caller removes page-table mappings before dropping these references. */
	mapping = set->head;
	set->head = NULL;
	while (mapping != NULL) {
		struct shm_mapping *next = mapping->next;

		if (!shm_object_release(mapping->object) || !kheap_free(mapping))
			shm_invariant_failure(
			    "OpenSillicon panic: failed to destroy shared mapping\n");
		mapping = next;
	}
}

static void
rollback_clone(struct shm_mapping_set *destination,
	shm_unmap_page_callback unmap_page, void *context)
{
	struct shm_mapping *mapping;

	for (mapping = destination->head; mapping != NULL;
	    mapping = mapping->next)
		unmap_mapping(mapping, unmap_page, context,
		    mapping->object->page_count);
	shm_mapping_set_destroy(destination);
}

bool
shm_mapping_set_clone(const struct shm_mapping_set *source,
	struct shm_mapping_set *destination,
	shm_map_page_callback map_page,
	shm_unmap_page_callback unmap_page, void *context)
{
	const struct shm_mapping *source_mapping;
	struct shm_mapping **tail;

	if (source == NULL || destination == NULL || source == destination ||
	    destination->head != NULL || map_page == NULL || unmap_page == NULL)
		return false;
	tail = &destination->head;
	for (source_mapping = source->head; source_mapping != NULL;
	    source_mapping = source_mapping->next) {
		struct shm_mapping *child_mapping;
		size_t installed = 0;
		size_t i;

		child_mapping = mapping_allocate(destination,
		    source_mapping->base, source_mapping->object);
		if (child_mapping == NULL)
			goto fail;
		if (!shm_object_retain(source_mapping->object)) {
			if (!kheap_free(child_mapping))
				shm_invariant_failure(
				    "OpenSillicon panic: failed to release shared mapping\n");
			goto fail;
		}
		for (i = 0; i < source_mapping->object->page_count; i++) {
			uint64_t address = source_mapping->base +
			    (uint64_t)i * SHM_PAGE_SIZE;

			if (!map_page(context, address,
			    source_mapping->object->pages[i], source_mapping->object->writable))
				break;
			installed++;
		}
		if (installed != source_mapping->object->page_count) {
			unmap_mapping(child_mapping, unmap_page, context, installed);
			if (!shm_object_release(source_mapping->object) ||
			    !kheap_free(child_mapping))
				shm_invariant_failure(
				    "OpenSillicon panic: failed to roll back shared clone\n");
			goto fail;
		}
		*tail = child_mapping;
		tail = &child_mapping->next;
	}
	return true;

fail:
	rollback_clone(destination, unmap_page, context);
	return false;
}

/* Anonymous POSIX shared memory. The file owns the frames and each view
 * takes a snapshot of their addresses, so growth cannot invalidate PTEs.
 * Descriptor operations run on the BSP. Final view drops can run on APs. */
struct shm_file {
	uint64_t references;
	struct fd_metadata stat;
	uint64_t *pages;
};

static size_t
page_count_for(uint64_t size)
{
	return (size + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
}

static void
shm_file_put(void *context)
{
	struct shm_file *file = context;
	if (__atomic_sub_fetch(&file->references, 1, __ATOMIC_ACQ_REL))
		return;
	for (size_t i = 0; i < page_count_for(file->stat.size); i++)
		if (!pmm_free_page(file->pages[i]))
			shm_invariant_failure("shm: cannot release file page\n");
	if (file->pages)
		kheap_free(file->pages);
	kheap_free(file);
}

static int
shm_file_stat(void *context, struct fd_metadata *stat)
{
	struct shm_file *file = context;
	*stat = file->stat;
	return 0;
}

static int
shm_file_io(struct shm_file *file, uint64_t offset, void *buffer, size_t length,
	size_t *done, bool write)
{
	*done = 0;
	while (length && offset < file->stat.size) {
		size_t index = offset / SHM_PAGE_SIZE;
		size_t within = offset % SHM_PAGE_SIZE;
		size_t n = SHM_PAGE_SIZE - within;
		if (n > length)
			n = length;
		if (n > file->stat.size - offset)
			n = file->stat.size - offset;
		void *ptr = (void *)(uintptr_t)(vmm_hhdm_offset() + file->pages[index] + within);
		void *data = (uint8_t *)buffer + *done;
		x86_copy_ram(write ? ptr : data, write ? data : ptr, n);
		*done += n;
		offset += n;
		length -= n;
	}
	return write && length && !*done ? -ENOSPC : 0;
}

static int
shm_file_read(void *ctx, uint64_t offset, void *buf, size_t len, size_t *done)
{
	return shm_file_io(ctx, offset, buf, len, done, false);
}

static int
shm_file_write(void *ctx, uint64_t offset, const void *buf, size_t len, size_t *done)
{
	return shm_file_io(ctx, offset, (void *)buf, len, done, true);
}

static const struct fd_operations shm_ops = {
	.stat = shm_file_stat, .read = shm_file_read, .write = shm_file_write,
	.close = shm_file_put
};

int
shm_file_open(struct fd_table *table, uint32_t uid, uint32_t gid)
{
	struct shm_file *file = kheap_alloc(sizeof(*file));
	if (!file)
		return -ENOMEM;
	*file = (struct shm_file){
		.references = 1,
		.stat = { .type = VNODE_REGULAR, .mode = 0600, .uid = uid, .gid = gid,
		    .inode = vfs_allocate_inode() }
	};
	struct fd_object *fd = fd_object_create(&shm_ops, file);
	if (!fd) {
		shm_file_put(file);
		return -ENOMEM;
	}
	fd->status_flags = OS_O_RDWR;
	int result = fd_install_flags(table, fd, OS_FD_CLOEXEC);
	if (result < 0)
		fd_object_put(fd);
	return result;
}

int
shm_file_resize(struct fd_object *fd, uint64_t size)
{
	if (!fd || fd->operations != &shm_ops)
		return fd ? -EOPNOTSUPP : -EBADF;
	if (size > 64ULL * 1024 * 1024)
		return -EINVAL;
	struct shm_file *file = fd->context;
	uint64_t old = file->stat.size;
	if (size == old)
		return 0;
	/* There is no SIGBUS fault path for invalidating existing mappings. */
	if (size < old && __atomic_load_n(&file->references, __ATOMIC_ACQUIRE) != 1)
		return -EBUSY;
	size_t before = page_count_for(old), after = page_count_for(size);
	if (after > before) {
		uint64_t *pages = kheap_alloc(after * sizeof(*pages));
		if (!pages)
			return -ENOMEM;
		for (size_t i = 0; i < before; i++)
			pages[i] = file->pages[i];
		size_t i = before;
		while (i < after) {
			if (!pmm_alloc_page(&pages[i]))
				break;
			if (!zero_physical_page(pages[i])) {
				pmm_free_page(pages[i]);
				break;
			}
			i++;
		}
		if (i != after) {
			while (i > before)
				pmm_free_page(pages[--i]);
			kheap_free(pages);
			return -ENOMEM;
		}
		if (file->pages)
			kheap_free(file->pages);
		file->pages = pages;
	}
	for (size_t i = after; i < before; i++)
		if (!pmm_free_page(file->pages[i]))
			shm_invariant_failure("shm: cannot truncate file\n");
	/* Bytes past EOF in a previously mapped last page may have been written. */
	uint64_t start = size < old ? size : old;
	if (start % SHM_PAGE_SIZE) {
		uint8_t *page = (uint8_t *)(uintptr_t)(vmm_hhdm_offset() +
		    file->pages[start / SHM_PAGE_SIZE]);
		for (size_t i = start % SHM_PAGE_SIZE; i < SHM_PAGE_SIZE; i++)
			page[i] = 0;
	}
	file->stat.size = size;
	return 0;
}

int
shm_file_view(struct fd_object *fd, uint64_t size, uint64_t protection,
	uint64_t offset, struct shm_object **out)
{
	if (!fd || fd->operations != &shm_ops)
		return fd ? -ENODEV : -EBADF;
	struct shm_file *file = fd->context;
	if (!size || offset % SHM_PAGE_SIZE || offset >= file->stat.size ||
	    size > file->stat.size - offset)
		return -EINVAL;
	if (!protection || (protection & ~(uint64_t)(VMM_PROT_READ | VMM_PROT_WRITE)))
		return -EACCES;
	size_t count = page_count_for(size), bytes;
	if (!object_size(count, &bytes))
		return -EINVAL;
	struct shm_object *view = kheap_alloc(bytes);
	if (!view)
		return -ENOMEM;
	view->references = 1;
	view->writable = (protection & VMM_PROT_WRITE) != 0;
	view->page_count = count;
	view->file = file;
	__atomic_add_fetch(&file->references, 1, __ATOMIC_RELAXED);
	for (size_t i = 0; i < count; i++)
		view->pages[i] = file->pages[offset / SHM_PAGE_SIZE + i];
	*out = view;
	return 0;
}
