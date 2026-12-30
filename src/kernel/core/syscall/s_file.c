#include <string.h>
#include "syscall_internal.h"
#include "abi/stat.h"
#include "kernel/drm.h"
#include "abi/exec.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/pmm.h"
#include "kernel/text.h"
#include "abi/dirent.h"

#include "kernel/mount.h"
#include "kernel/block.h"
#include "kernel/process.h"
#include "kernel/vfs.h"
#include "kernel/vmm.h"


static int
stat_to_user(const struct fd_metadata *metadata, uint64_t destination)
{
	struct os_stat value = {0};
	struct address_space *space = vmm_active_address_space();

	if (metadata->size > INT64_MAX)
		return -EOVERFLOW;
	value.st_ino = metadata->inode;
	value.st_blocks = metadata->blocks;
	value.st_blksize = metadata->blksize;
	value.st_nlink = metadata->nlink;
	value.st_atime_sec = metadata->atime / 1000000000ULL;
	value.st_atime_nsec = metadata->atime % 1000000000ULL;
	value.st_mtime_sec = metadata->mtime / 1000000000ULL;
	value.st_mtime_nsec = metadata->mtime % 1000000000ULL;
	value.st_ctime_sec = metadata->ctime / 1000000000ULL;
	value.st_ctime_nsec = metadata->ctime % 1000000000ULL;
	value.st_birthtime_sec = metadata->birthtime / 1000000000ULL;
	value.st_birthtime_nsec = metadata->birthtime % 1000000000ULL;

	value.st_size = (int64_t)metadata->size;
	value.st_mode = metadata->mode & 07777U;
	value.st_uid = metadata->uid;
	value.st_gid = metadata->gid;
	if (metadata->type == VNODE_REGULAR)
		value.st_mode |= OS_S_IFREG;
	else if (metadata->type == VNODE_DIRECTORY)
		value.st_mode |= OS_S_IFDIR;
	else if (metadata->type == VNODE_SYMLINK)
		value.st_mode |= OS_S_IFLNK;
	else if (metadata->type == VNODE_SOCKET)
		value.st_mode |= OS_S_IFSOCK;
	else if (metadata->type == VNODE_DEVICE)
		value.st_mode |= OS_S_IFCHR;
	else
		return -EOPNOTSUPP;
	if (!vmm_validate_user_write(space, destination, sizeof(value)) ||
	    !vmm_copy_to_user(space, destination, &value, sizeof(value)))
		return -EFAULT;
	return 0;
}

static struct interrupt_frame *
syscall_getdents(struct interrupt_frame *frame)
{
	uint64_t records[OS_GETDENTS_MAX / sizeof(uint64_t)];
	char *output = (char *)records;
	struct fd_table *table = current_fd_table();
	uint64_t descriptor = frame->rdi;
	uint64_t cursor;
	uint64_t lock_flags;
	size_t capacity;
	size_t written = 0;
	int result;

	struct fd_object *object = fd_object_acquire(table, descriptor);
	if (object == NULL) {
		syscall_error(frame, EBADF);
		return frame;
	}
	if (frame->rdx == 0 || frame->rdx > OS_GETDENTS_MAX) {
		syscall_error(frame, EINVAL);
		fd_object_put(object);
		return frame;
	}
	capacity = (size_t)frame->rdx;
	if (!vmm_validate_user_write(vmm_active_address_space(), frame->rsi,
	    capacity)) {
		syscall_error(frame, EFAULT);
		fd_object_put(object);
		return frame;
	}
	if (object->operations->readdir == NULL) {
		syscall_error(frame, ENOTDIR);
		fd_object_put(object);
		return frame;
	}
	// keep iteration and publication on one open description. advance the
	// shared cursor only after its complete output has reached userspace
	lock_flags = spinlock_lock_irqsave(&object->offset_lock);
	cursor = __atomic_load_n(&object->offset, __ATOMIC_RELAXED);

	while (written < capacity) {
		struct vfs_dirent entry;
		struct os_dirent_record *record;
		uint64_t before = cursor;
		uint64_t after;
		size_t name_length = 0;
		size_t record_length;
		size_t index;
		uint8_t type;

		result = object->operations->readdir(object->context, cursor, &entry);
		if (result < 0) {
			if (written == 0)
				syscall_error(frame, errno_from_kernel(result));
			break;
		}
		if (result == 0)
			break;
		after = before + 1U;
		while (name_length < sizeof(entry.name) &&
		    entry.name[name_length] != '\0')
			name_length++;
		if (before == UINT64_MAX || after > INT64_MAX ||
		    entry.inode == 0 || name_length == 0 ||
		    name_length == sizeof(entry.name)) {
			if (written == 0)
				syscall_error(frame, EIO);
			break;
		}
		if (entry.type == VNODE_DIRECTORY)
			type = OS_DT_DIR;
		else if (entry.type == VNODE_REGULAR)
			type = OS_DT_REG;
		else if (entry.type == VNODE_SYMLINK)
			type = OS_DT_LNK;
		else if (entry.type == VNODE_SOCKET)
			type = OS_DT_SOCK;
		else if (entry.type == VNODE_DEVICE)
			type = OS_DT_CHR;
		else {
			if (written == 0)
				syscall_error(frame, EIO);
			break;
		}
		record_length = (offsetof(struct os_dirent_record, name) +
		    name_length + 1U + OS_DIRENT_ALIGNMENT - 1U) &
		    ~(size_t)(OS_DIRENT_ALIGNMENT - 1U);
		if (record_length > UINT16_MAX || record_length > capacity - written) {
			if (written == 0)
				syscall_error(frame, EINVAL);
			break;
		}
		for (index = 0; index < record_length; index++)
			output[written + index] = 0;
		record = (struct os_dirent_record *)(void *)(output + written);
		record->inode = entry.inode;
		record->offset = (int64_t)after;
		record->record_length = (uint16_t)record_length;
		record->type = type;
		for (index = 0; index <= name_length; index++)
			record->name[index] = entry.name[index];
		written += record_length;
		cursor = after;
	}
	if (written != 0 && !vmm_copy_to_user(vmm_active_address_space(),
	    frame->rsi, output, written)) {
		// leave the shared position unchanged on a copy fault
		syscall_error(frame, EFAULT);
		goto done;
	}
	__atomic_store_n(&object->offset, cursor, __ATOMIC_RELAXED);
	if ((frame->rflags & 1U) == 0)
		frame->rax = written;
done:
	spinlock_unlock_irqrestore(&object->offset_lock, lock_flags);
	fd_object_put(object);
	return frame;
}

// explicit offset reads leave the open description's seek position alone.
// all VFS I/O runs before taking any address space or cache lock
static int
load_text(struct fd_object *file, uint64_t inode,
    const struct os_library_text *segment, uint64_t *frames, uint8_t *buffer)
{
	uint64_t address = segment->address;
	uint64_t offset = segment->offset;
	uint64_t left = segment->size;
	while (left) {
		size_t start = address % PMM_PAGE_SIZE;
		size_t amount = PMM_PAGE_SIZE - start;
		size_t done = 0;
		if (amount > left)
			amount = left;
		for (size_t i = 0; i < start; i++)
			buffer[i] = 0;
		for (size_t i = start + amount; i < PMM_PAGE_SIZE; i++)
			buffer[i] = 0;
		while (done < amount) {
			size_t n = 0;
			int error = file->operations->read(file->context, offset + done,
			    buffer + start + done, amount - done, &n);
			if (error)
				return error;
			if (!n || n > amount - done)
				return -EIO;
			done += n;
		}
		if (!text_page_acquire(inode, offset, buffer, &frames[address / PMM_PAGE_SIZE]))
			return -ENOMEM;
		address += amount;
		offset += amount;
		left -= amount;
	}
	return 0;
}

static int
map_library(struct fd_object *file, uint64_t span, uint64_t user_segments,
    uint64_t count, uint64_t *base)
{
	struct os_library_text segments[OS_LIBRARY_MAX_TEXT];
	struct address_space *space = vmm_active_address_space();
	struct fd_metadata meta;
	const uint64_t pages = span / PMM_PAGE_SIZE;
	uint64_t end = 0;
	int error;

	if (!file || !file->operations->read || !file->operations->stat)
		return -EBADF;
	if (!span || span > OS_LIBRARY_MAX_SPAN || span % PMM_PAGE_SIZE ||
	    !count || count > OS_LIBRARY_MAX_TEXT)
		return -EINVAL;
	if (!vmm_copy_from_user(space, segments, user_segments, count * sizeof(*segments)))
		return -EFAULT;
	error = file->operations->stat(file->context, &meta);
	if (error)
		return error;
	if (meta.type != VNODE_REGULAR || !file->operations->seek)
		return -EINVAL;
	for (size_t i = 0; i < count; i++) {
		const struct os_library_text *t = &segments[i];
		if (!t->size || t->address < end || t->address >= span ||
		    t->size > span - t->address || t->offset >= meta.size ||
		    t->size > meta.size - t->offset ||
		    t->offset % PMM_PAGE_SIZE != t->address % PMM_PAGE_SIZE)
			return -EINVAL;
		end = (t->address + t->size + PMM_PAGE_SIZE - 1) & ~(PMM_PAGE_SIZE - 1);
	}

	uint64_t *frames = kheap_alloc(pages * sizeof(*frames));
	if (!frames)
		return -ENOMEM;
	uint8_t *buffer = kheap_alloc(PMM_PAGE_SIZE);
	if (!buffer) {
		(void)kheap_free(frames);
		return -ENOMEM;
	}
	for (size_t i = 0; i < pages; i++)
		frames[i] = 0;
	for (size_t i = 0; i < count && !error; i++)
		error = load_text(file, meta.inode, &segments[i], frames, buffer);
	(void)kheap_free(buffer);
	if (!error)
		error = vmm_map_library(space, span, frames, base);
	if (error) {
		for (size_t i = 0; i < pages; i++)
			if (frames[i] && !text_page_release(frames[i]))
				kernel_halt();
	}
	(void)kheap_free(frames);
	return error;
}

// Read a bounded chunk from a regular file without disturbing the shared
// open description. Callers can loop on short reads just as with read(2).
static int
read_positioned(struct fd_object *file, uint64_t dest, uint64_t length,
    uint64_t offset, size_t *done)
{
	struct fd_metadata meta;
	struct address_space *space = vmm_active_address_space();
	uint8_t page[PMM_PAGE_SIZE];

	if (!file || !file->operations->read ||
	    (__atomic_load_n(&file->status_flags, __ATOMIC_RELAXED) & OS_O_ACCMODE) == OS_O_WRONLY)
		return -EBADF;
	if (!file->operations->stat || !file->operations->seek)
		return -ESPIPE;
	if (offset > INT64_MAX || length > INT64_MAX)
		return -EINVAL;
	int error = file->operations->stat(file->context, &meta);
	if (error)
		return error;
	if (meta.type != VNODE_REGULAR)
		return meta.type == VNODE_DIRECTORY ? -EISDIR : -ESPIPE;
	if (offset >= meta.size || !length)
		return 0;
	if (length > meta.size - offset)
		length = meta.size - offset;
	if (length > 65536)
		length = 65536;
	if (!vmm_validate_user_write(space, dest, length))
		return -EFAULT;
	while (*done < length) {
		size_t n = 0, chunk = length - *done;
		if (chunk > sizeof(page))
			chunk = sizeof(page);
		error = file->operations->read(file->context, offset + *done,
		    page, chunk, &n);
		if (error || !n)
			return error;
		if (n > chunk)
			return -EIO;
		if (!vmm_copy_to_user(space, dest + *done, page, n))
			return -EFAULT;
		*done += n;
		if (n < chunk)
			break;
	}
	return 0;
}

static int
at_directory(int64_t fd, const char *path, uint32_t uid, uint32_t gid,
	struct vnode **directory)
{
	*directory = NULL;
	if (*path == '/')
		return 0;
	if (fd == OS_AT_FDCWD) {
		char cwd[VFS_PATH_MAX];
		int error = process_getcwd(cwd, sizeof(cwd));
		return error < 0 ? error : vfs_lookup_as(cwd, uid, gid, directory);
	}
	struct fd_object *object = fd_object_acquire(current_fd_table(), fd);
	int error = fd_object_lookup_at_as(object, ".", uid, gid, directory);
	fd_object_put(object);
	return error;
}

static int
lookup_at(int64_t fd, const char *path, uint32_t uid, uint32_t gid,
	bool follow, struct vnode **node)
{
	struct vnode *directory;
	int error = at_directory(fd, path, uid, gid, &directory);
	if (!error)
		error = vfs_walk_as(directory, path, uid, gid, follow, node);
	vnode_put(directory);
	return error;
}

static int
link_call(struct interrupt_frame *frame, uint64_t number)
{
	struct os_credentials cred;
	if (!process_current_credentials(&cred))
		return -ESRCH;
	uint32_t uid = cred.effective_uid, gid = cred.effective_gid;
	char first[VFS_PATH_MAX], second[VFS_PATH_MAX];
	bool symbolic = number == SYSCALL_SYMLINKAT;
	int error = copy_user_string(symbolic ? frame->rdi : frame->rsi,
	    first, sizeof(first));
	if (error)
		return error;
	struct vnode *source = NULL, *directory = NULL;
	if (number == SYSCALL_READLINKAT) {
		if (!frame->r10)
			return -EINVAL;
		error = lookup_at(frame->rdi, first, uid, gid, false, &source);
		if (error)
			return error;
		error = source->type == VNODE_SYMLINK && source->operations->readlink ?
		    source->operations->readlink(source, second) : -EINVAL;
		vnode_put(source);
		if (error)
			return error;
		size_t length = strlen(second);
		if (length > frame->r10)
			length = frame->r10;
		struct address_space *space = vmm_active_address_space();
		if (!vmm_validate_user_write(space, frame->rdx, length) ||
		    !vmm_copy_to_user(space, frame->rdx, second, length))
			return -EFAULT;
		return (int)length;
	}
	error = copy_user_string(symbolic ? frame->rdx : frame->r10,
	    second, sizeof(second));
	if (error)
		return error;
	if (!symbolic) {
		if (frame->r8 & ~(uint64_t)OS_AT_SYMLINK_FOLLOW)
			return -EINVAL;
		error = lookup_at(frame->rdi, first, uid, gid,
		    (frame->r8 & OS_AT_SYMLINK_FOLLOW) != 0, &source);
		if (error)
			return error;
	}
	error = at_directory(symbolic ? frame->rsi : frame->rdx, second, uid, gid,
	    &directory);
	if (!error)
		error = vfs_link_as(directory, second, source, symbolic ? first : NULL,
		    uid, gid);
	vnode_put(directory);
	vnode_put(source);
	return error;
}

struct interrupt_frame *
syscall_file_bsp(struct interrupt_frame *frame)
{
	uint64_t number = frame->rax;
	struct fd_table *table;

	switch (number) {
	case SYSCALL_LINKAT:
	case SYSCALL_SYMLINKAT:
	case SYSCALL_READLINKAT: {
		int result = link_call(frame, number);
		if (result < 0)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = (uint64_t)result;
		break;
	}
	case SYSCALL_FALLOCATE: {
		struct fd_object *file = fd_object_acquire(current_fd_table(), frame->rdi);
		int result = vfs_fallocate(file, frame->rsi, frame->rdx, frame->r10);
		fd_object_put(file);
		if (result)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = 0;
		break;
	}
	case SYSCALL_SHM_OPEN_ANON: {
		struct os_credentials cred;
		int result = process_current_credentials(&cred) ?
		    shm_file_open(current_fd_table(), cred.effective_uid, cred.effective_gid) : -EACCES;
		if (result < 0)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = (uint64_t)result;
		break;
	}
	case SYSCALL_SHM_TRUNCATE:
	case SYSCALL_SHM_MAP: {
		struct fd_object *file = fd_object_acquire(current_fd_table(), frame->rdi);
		struct shm_object *view = NULL;
		uint64_t base = 0;
		int error;
		if (frame->rax == SYSCALL_SHM_TRUNCATE) {
			error = shm_file_resize(file, frame->rsi);
			if (error == -EOPNOTSUPP)
				error = vfs_ftruncate(file, frame->rsi);
		} else if (drm_card_is_object(file))
			error = drm_card_view(file, frame->rsi, frame->rdx, frame->r10, &view);
		else
			error = shm_file_view(file, frame->rsi, frame->rdx, frame->r10, &view);
		fd_object_put(file);
		if (view) {
			error = vmm_shm_install(vmm_active_address_space(), view, &base);
			if (error)
				shm_object_release(view);
		}
		if (error)
			syscall_error(frame, errno_from_kernel(error));
		else
			frame->rax = base;
		break;
	}
	case SYSCALL_PREAD: {
		struct fd_object *file = fd_object_acquire(current_fd_table(), frame->rdi);
		size_t done = 0;
		int error = read_positioned(file, frame->rsi, frame->rdx, frame->r10, &done);
		fd_object_put(file);
		if (error && !done)
			syscall_error(frame, errno_from_kernel(error));
		else
			frame->rax = done;
		break;
	}
	case SYSCALL_MAP_LIBRARY: {
		struct fd_object *file = fd_object_acquire(current_fd_table(), frame->rdi);
		uint64_t base = 0;
		int error = map_library(file, frame->rsi, frame->rdx, frame->r10, &base);
		fd_object_put(file);
		if (error)
			syscall_error(frame, errno_from_kernel(error));
		else
			frame->rax = base;
		break;
	}
	case SYSCALL_FLOCK:
		{
			struct fd_object *object = fd_object_acquire(
			    current_fd_table(), frame->rdi);
			uint64_t operation = frame->rsi;
			uint64_t mode = operation & ~((uint64_t)OS_LOCK_NB);
			uint64_t allowed = OS_LOCK_SH | OS_LOCK_EX | OS_LOCK_NB | OS_LOCK_UN;
			int result;
			if (object == NULL) {
				syscall_error(frame, EBADF);
				break;
			}
			if ((operation & ~allowed) != 0 ||
			    (mode != OS_LOCK_SH && mode != OS_LOCK_EX && mode != OS_LOCK_UN)) {
				syscall_error(frame, EINVAL);
				fd_object_put(object);
				break;
			}
			result = object->operations->flock ?
			    object->operations->flock(object->context, (uint32_t)operation) :
			    -EOPNOTSUPP;
			if (result == -EAGAIN && !(operation & OS_LOCK_NB)) {
				fd_object_put(object);
				return process_block_on_channel(frame,
				    fd_readiness_wait_channel());
			}
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
			fd_object_put(object);
		}
		break;

	case SYSCALL_MOUNT:
	case SYSCALL_UNMOUNT: {
		struct os_credentials credentials;
		char source[VFS_PATH_MAX], target[VFS_PATH_MAX];
		if (!process_current_credentials(&credentials) ||
		    credentials.effective_uid != 0) {
			syscall_error(frame, 1);
			break;
		}
		int result;
		if (number == SYSCALL_MOUNT) {
			result = frame->rdx ? -EINVAL
					    : copy_user_string(frame->rdi,
						  source, sizeof(source));
			if (!result)
				result = copy_user_string(
				    frame->rsi, target, sizeof(target));
			if (!result)
				result = process_resolve_path(
				    source, source, sizeof(source));
			if (!result)
				result = process_resolve_path(
				    target, target, sizeof(target));
			if (!result)
				result = filesystem_mount(source, target);
		} else {
			result = frame->rsi ? -EINVAL
					    : copy_user_string(frame->rdi,
						  target, sizeof(target));
			if (!result)
				result = process_resolve_path(
				    target, target, sizeof(target));
			if (!result)
				result = filesystem_unmount(target);
		}
		if (result)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = 0;
	} break;
	case SYSCALL_FSYNC: {
		struct fd_object *object =
		    fd_object_acquire(current_fd_table(), frame->rdi);
		int result = !object ? -EBADF
		    : !object->operations->sync
		    ? -EINVAL
		    : object->operations->sync(object->context);
		if (result)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = 0;
		fd_object_put(object);
	} break;
	case SYSCALL_SYNC: {
		int result = vfs_sync_all();
		int flush_error = block_flush_all();
		if (!result)
			result = flush_error;
		if (result)
			syscall_error(frame, errno_from_kernel(result));
		else
			frame->rax = 0;
	} break;
	case SYSCALL_CHMOD:
		{
			char path[VFS_PATH_MAX], canonical[VFS_PATH_MAX];
			struct os_credentials credentials;
			int result;
			if (frame->rsi > UINT32_MAX) {
				syscall_error(frame, EINVAL);
				break;
			}
			result = copy_user_string(frame->rdi, path, sizeof(path));
			if (result == 0)
				result = process_resolve_path(path, canonical,
				    sizeof(canonical));
			if (result == 0 && !process_current_credentials(&credentials))
				result = -ESRCH;
			if (result == 0)
				result = vfs_chmod_as(canonical, (uint32_t)frame->rsi,
				    credentials.effective_uid, credentials.effective_gid);
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
		}
		break;
	case SYSCALL_MKDIR:
		{
			char path[VFS_PATH_MAX], canonical[VFS_PATH_MAX];
			struct os_credentials credentials;
			struct vnode *created = NULL;
			int result;
			if (frame->rsi > 07777U) {
				syscall_error(frame, EINVAL);
				break;
			}
			result = copy_user_string(frame->rdi, path, sizeof(path));
			if (result == 0)
				result = process_resolve_path(path, canonical,
				    sizeof(canonical));
			if (result == 0 && !process_current_credentials(&credentials))
				result = -ESRCH;
			if (result == 0)
				result = vfs_create_path_as(canonical, VNODE_DIRECTORY,
				    (uint32_t)frame->rsi & ~process_get_umask(),
				    credentials.effective_uid,
				    credentials.effective_gid, &created);
			if (created != NULL)
				vnode_put(created);
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
		}
		break;
	case SYSCALL_RENAME: {
  char old_path[VFS_PATH_MAX], new_path[VFS_PATH_MAX];
  char old_full[VFS_PATH_MAX], new_full[VFS_PATH_MAX];
  int result=copy_user_string(frame->rdi,old_path,sizeof(old_path));
  if(result==0) result=copy_user_string(frame->rsi,new_path,sizeof(new_path));
  if(result==0 && (!old_path[0] || !new_path[0])) result=-ENOENT;
  if(result==0 && (vfs_path_has_dot_basename(old_path) ||
      vfs_path_has_dot_basename(new_path))) result=-EINVAL;
  if(result==0) result=process_resolve_path(old_path,old_full,sizeof(old_full));
  if(result==0) result=process_resolve_path(new_path,new_full,sizeof(new_full));
  if(result==0) result=process_rename(old_full,new_full);
  if(result!=0) syscall_error(frame,errno_from_kernel(result));
  else frame->rax=0;
  break;
 }
	case SYSCALL_UNLINK:
		{
			char path[VFS_PATH_MAX], canonical[VFS_PATH_MAX];
			struct os_credentials credentials;
			int result;
			if (frame->rsi > 1U) {
				syscall_error(frame, EINVAL);
				break;
			}
			result = copy_user_string(frame->rdi, path, sizeof(path));
			if (result == 0 && vfs_path_has_dot_basename(path))
				result = frame->rsi != 0 ? -EINVAL : -EISDIR;
			if (result == 0) result = process_resolve_path(path, canonical,
			    sizeof(canonical));
			if (result == 0 && !process_current_credentials(&credentials))
				result = -ESRCH;
			if (result == 0) result = vfs_remove_path_as(canonical,
			    frame->rsi != 0, credentials.effective_uid,
			    credentials.effective_gid);
			if (result != 0) syscall_error(frame, errno_from_kernel(result));
			else frame->rax = 0;
		}
		break;
	case SYSCALL_FCHMOD:
		{
			struct os_credentials credentials;
			struct fd_metadata metadata;
			struct fd_object *object;
			int result;
			if (frame->rsi > UINT32_MAX) {
				syscall_error(frame, EINVAL);
				break;
			}
			object = fd_object_acquire(current_fd_table(),
			    frame->rdi);
			result = object == NULL ? -EBADF :
			    fd_object_stat(object, &metadata);
			if (result == 0 && !process_current_credentials(&credentials))
				result = -ESRCH;
			if (result == 0) {
				if (credentials.effective_uid != 0 &&
				    credentials.effective_uid != metadata.uid)
					result = -13;
				else if ((uint32_t)frame->rsi & 02000U &&
				    credentials.effective_uid != 0 &&
				    credentials.effective_gid != metadata.gid)
					result = -13;
				else
					result = fd_object_chmod(object,
					    (uint32_t)frame->rsi);
			}
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
			fd_object_put(object);
		}
		break;
	case SYSCALL_CHOWN:
	case SYSCALL_FCHOWN:
		{
			struct os_credentials credentials;
			struct fd_object *object = NULL;
			int result;
			if (frame->rsi > UINT32_MAX || frame->rdx > UINT32_MAX) {
				syscall_error(frame, EINVAL);
				break;
			}
			if (!process_current_credentials(&credentials)) {
				syscall_error(frame, ESRCH);
				break;
			}
			if (credentials.effective_uid != 0) {
				syscall_error(frame, 1U);
				break;
			}
			if (number == SYSCALL_FCHOWN) {
				object = fd_object_acquire(current_fd_table(), frame->rdi);
				result = fd_object_chown(object, (uint32_t)frame->rsi,
				    (uint32_t)frame->rdx);
			} else {
				char path[VFS_PATH_MAX], canonical[VFS_PATH_MAX];
				result = copy_user_string(frame->rdi, path,
				    sizeof(path));
				if (result == 0)
					result = process_resolve_path(path, canonical,
					    sizeof(canonical));
				if (result == 0)
					result = vfs_chown_as(canonical,
					    (uint32_t)frame->rsi, (uint32_t)frame->rdx,
					    credentials.effective_uid,
					    credentials.effective_gid);
			}
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
			fd_object_put(object);
		}
		break;
	case SYSCALL_CHDIR:
		{
			char path[VFS_PATH_MAX];
			int result = copy_user_string(frame->rdi, path, sizeof(path));
			if (result == 0)
				result = process_chdir(path);
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
		}
		break;
	case SYSCALL_GETCWD:
		{
			char path[VFS_PATH_MAX];
			int length;
			if (frame->rsi == 0) {
				syscall_error(frame, EINVAL);
				break;
			}
			length = process_getcwd(path, frame->rsi > sizeof(path) ?
			    sizeof(path) : (size_t)frame->rsi);
			if (length < 0) {
				syscall_error(frame, (uint64_t)-length);
				break;
			}
			if (!vmm_copy_to_user(vmm_active_address_space(), frame->rdi,
			    path, (size_t)length)) {
				syscall_error(frame, EFAULT);
				break;
			}
			frame->rax = 0;
		}
		break;
	case SYSCALL_OPENAT:
		{
			char path[VFS_PATH_MAX];
			char canonical[VFS_PATH_MAX];
			struct fd_object *file;
			struct os_credentials credentials;
			uint64_t flags = frame->rdx;
			uint64_t mode = frame->r10;
			int result = copy_user_string(frame->rsi, path, sizeof(path));

			if (result != 0) {
				syscall_error(frame, (uint64_t)(-result));
				break;
			}
			if ((int64_t)frame->rdi != OS_AT_FDCWD && path[0] != '/')
				result = 0;
			else result = process_resolve_path(path, canonical, sizeof(canonical));
			if (result != 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			if (flags > UINT32_MAX || mode > UINT32_MAX) {
				syscall_error(frame, EINVAL);
				break;
			}
			if (!process_current_credentials(&credentials)) {
				syscall_error(frame, ESRCH);
				break;
			}
			// the process owns its FD table throughout this syscall. check
			// capacity before VFS can create or truncate the requested file
			table = current_fd_table();
			result = fd_find_free_descriptor(table);
			if (result < 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			if ((int64_t)frame->rdi != OS_AT_FDCWD && path[0] != '/') {
				struct vnode *directory = NULL;
				struct fd_object *directory_object = fd_object_acquire(table,
				    frame->rdi);
				result = fd_object_lookup_at_as(directory_object, ".",
				    credentials.effective_uid, credentials.effective_gid,
				    &directory);
				fd_object_put(directory_object);
				if (!result) {
					result = vfs_open_from_as(directory,path,(uint32_t)flags,
					    (uint32_t)mode & ~process_get_umask(),credentials.effective_uid,
					    credentials.effective_gid,&file);
					vnode_put(directory);
				}
			} else result = vfs_open_as(canonical,(uint32_t)flags,
			    (uint32_t)mode & ~process_get_umask(),credentials.effective_uid,
			    credentials.effective_gid,&file);
			if (result != 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			result = fd_install(table, file);
			if (result < 0) {
				fd_object_put(file);
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			if (flags & OS_O_CLOEXEC)
				(void)fd_set_descriptor_flags(table, result, OS_FD_CLOEXEC);
			frame->rax = (uint64_t)result;
		}
		break;
	case SYSCALL_FSTAT:
		{
			struct fd_metadata metadata;
			struct fd_object *object = fd_object_acquire(
			    current_fd_table(), frame->rdi);
			int result = fd_object_stat(object, &metadata);

			if (result == 0)
				result = stat_to_user(&metadata, frame->rsi);
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
			fd_object_put(object);
		}
		break;
	case SYSCALL_ACCESS:
	case SYSCALL_FACCESSAT:
	case SYSCALL_FSTATAT:
		{
			char path[VFS_PATH_MAX];
			struct vnode *node = NULL;
			struct fd_metadata metadata;
			struct os_credentials credentials;
			bool legacy = number == SYSCALL_ACCESS;
			bool check = number != SYSCALL_FSTATAT;
			int64_t directory_fd = legacy ? OS_AT_FDCWD : (int64_t)frame->rdi;
			uint64_t flags = legacy ? 0 : frame->r10;
			uint64_t mode = legacy ? frame->rsi : frame->rdx;
			uint64_t allowed = OS_AT_SYMLINK_NOFOLLOW;
			int result;

			if (check)
				allowed |= OS_AT_EACCESS;
			if ((flags & ~allowed) || (check && mode > 7U)) {
				syscall_error(frame, EINVAL);
				break;
			}
			result = copy_user_string(legacy ? frame->rdi : frame->rsi,
			    path, sizeof(path));
			if (result != 0) {
				syscall_error(frame, (uint64_t)(-result));
				break;
			}
			if (!process_current_credentials(&credentials)) {
				syscall_error(frame, ESRCH);
				break;
			}
			bool effective = !check || (flags & OS_AT_EACCESS);
			uint32_t uid = effective ? credentials.effective_uid : credentials.real_uid;
			uint32_t gid = effective ? credentials.effective_gid : credentials.real_gid;
			result = lookup_at(directory_fd, path, uid, gid,
			    !(flags & OS_AT_SYMLINK_NOFOLLOW), &node);
			if (result != 0) {
				syscall_error(frame, errno_from_kernel(result));
				break;
			}
			if (check) {
				unsigned requested = ((mode & 4U) ? VFS_ACCESS_READ : 0U) |
				    ((mode & 2U) ? VFS_ACCESS_WRITE : 0U) |
				    ((mode & 1U) ? VFS_ACCESS_EXEC : 0U);
				if (vfs_access(node, uid, gid, requested))
					frame->rax = 0;
				else
					syscall_error(frame, EACCES);
				vnode_put(node);
				break;
			}
			result = vfs_stat_node(node, &metadata);
			vnode_put(node);
			if (!result)
				result = stat_to_user(&metadata, frame->rdx);
			if (result != 0)
				syscall_error(frame, errno_from_kernel(result));
			else
				frame->rax = 0;
		}
		break;
	case SYSCALL_GETDENTS:
		return syscall_getdents(frame);
	default:
		syscall_error(frame, ENOSYS);
		break;
	}
	return frame;
}
