#include "sfs_internal.h"

int
sfs_truncate(struct vnode *vnode, uint64_t size)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *filesystem = node->filesystem;
	struct sfs_inode inode;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	int error = sfs_read_inode(filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	if ((inode.mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return -EISDIR;
	if (size > SILLICONFS_MAX_FILE_SIZE)
		return -EOVERFLOW;
	if (size < inode.size) {
		uint32_t keep_blocks = (uint32_t)(size / SILLICONFS_BLOCK_SIZE +
		    (size % SILLICONFS_BLOCK_SIZE != 0));

		if (size % SILLICONFS_BLOCK_SIZE != 0) {
			uint32_t physical;
			error = sfs_map_block(filesystem, node->inode_number, &inode,
			    (uint32_t)(size / SILLICONFS_BLOCK_SIZE), false, &physical);
			if (error != 0)
				return error;
			if (physical != 0) {
				error = sfs_read_block(filesystem, physical, block);
				if (error != 0)
					return error;
				memset(block + size % SILLICONFS_BLOCK_SIZE, 0,
				    SILLICONFS_BLOCK_SIZE -
				    (size_t)(size % SILLICONFS_BLOCK_SIZE));
				error = sfs_write_block(filesystem, physical, block);
				if (error != 0)
					return error;
			}
		}
		for (uint32_t i = keep_blocks; i < SFS_DIRECT; i++) {
			if (inode.direct[i] != 0) {
				error = sfs_free_block(filesystem, inode.direct[i]);
				if (error != 0)
					return error;
				inode.direct[i] = 0;
			}
		}
		if (inode.indirect != 0) {
			bool any = false;

			error = sfs_read_block(filesystem, inode.indirect, table);
			if (error != 0)
				return error;
			for (uint32_t i = 0; i < SFS_INDIRECT_COUNT; i++) {
				uint32_t logical = SFS_DIRECT + i;
				uint32_t physical = get_le32(table + i * 4);

				if (physical != 0 && logical >= keep_blocks) {
					error = sfs_free_block(filesystem, physical);
					if (error != 0)
						return error;
					put_le32(table + i * 4, 0);
				} else if (physical != 0) {
					any = true;
				}
			}
			if (any) {
				error = sfs_write_block(filesystem, inode.indirect, table);
				if (error != 0)
					return error;
			} else {
				error = sfs_free_block(filesystem, inode.indirect);
				if (error != 0)
					return error;
				inode.indirect = 0;
			}
		}
		if (inode.double_indirect != 0) {
			bool any_level = false;

			error = sfs_read_block(filesystem, inode.double_indirect, block);
			if (error != 0)
				return error;
			for (uint32_t level = 0; level < SFS_INDIRECT_COUNT;
			    level++) {
				uint32_t table_number =
				    get_le32(block + level * 4);
				bool any = false;

				if (table_number == 0)
					continue;
				error = sfs_read_block(filesystem, table_number, table);
				if (error != 0)
					return error;
				for (uint32_t i = 0; i < SFS_INDIRECT_COUNT;
				    i++) {
					uint32_t logical = SFS_DOUBLE_START +
					    level * SFS_INDIRECT_COUNT + i;
					uint32_t physical =
					    get_le32(table + i * 4);

					if (physical != 0 &&
					    logical >= keep_blocks) {
						error = sfs_free_block(filesystem,
						    physical);
						if (error != 0)
							return error;
						put_le32(table + i * 4, 0);
					} else if (physical != 0) {
						any = true;
					}
				}
				if (any) {
					error = sfs_write_block(filesystem,
					    table_number, table);
					if (error != 0)
						return error;
					any_level = true;
				} else {
					error = sfs_free_block(filesystem,
					    table_number);
					if (error != 0)
						return error;
					put_le32(block + level * 4, 0);
				}
			}
			if (any_level) {
				error = sfs_write_block(filesystem,
				    inode.double_indirect, block);
				if (error != 0)
					return error;
			} else {
				error = sfs_free_block(filesystem,
				    inode.double_indirect);
				if (error != 0)
					return error;
				inode.double_indirect = 0;
			}
		}
	}
	inode.size = size;
	error = sfs_write_inode(filesystem, node->inode_number, &inode);
	if (error == 0)
		sfs_sync_vnode(node, &inode);
	return error;
}
