#include "sfs_internal.h"

// Only mutate a fully validated image.
// A surviving directory entry means the unlink never committed.
int
sfs_recover_orphans(struct silliconfs *fs)
{
	for (uint64_t i = 2; i <= fs->super.inode_count; i++) {
		uint32_t number = (uint32_t)i;
		int error;
		if (fs->inode_unlinked[number] == 0)
			continue;
		if (fs->inode_unlinked[number] == SFS_CLEAR_RECORD) {
			struct sfs_inode empty = { 0 };
			error = sfs_write_inode(fs, number, &empty);
		} else if (fs->inode_unlinked[number] == SFS_RECLAIM) {
			error = sfs_release_inode_storage(fs, number);
		} else {
			struct sfs_inode inode;
			error = sfs_read_inode(fs, number, &inode);
			if (error == 0) {
				inode.flags = 0;
				error = sfs_write_inode(fs, number, &inode);
			}
		}
		error = sfs_log_finish(fs, error);
		if (error != 0)
			return error;
		fs->inode_unlinked[number] = 0;
	}
	return 0;
}
