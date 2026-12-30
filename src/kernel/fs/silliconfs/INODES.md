# SilliconFS v3 inode layout

The journaled format uses previously reserved bytes in each 128-byte inode.
All offsets are in bytes and all integers are little-endian.

| Offset | Type | Meaning |
| --- | --- | --- |
| 12 | u32 | Additional names for a linked regular file |
| 80 | u64 | Last access time |
| 88 | u64 | Last data modification time |
| 96 | u64 | Last inode change time |
| 104 | u64 | Creation time |
| 112 | u32 | First logical block of the inline extent |
| 116 | u32 | First physical block of the inline extent |
| 120 | u32 | Number of contiguous blocks |
| 124 | 4 bytes | Reserved, must be zero |

Times count nanoseconds since the Unix epoch. Zero means unknown, including
files populated without a clock. Successful nonempty regular file reads
advance access time when it is at or before modification or change time,
or at least a day old.

A linked regular file has one name plus the stored count. An unlinked open
file has zero names and remains readable until its last reference is dropped.
Mount validation counts directory entries and rejects inconsistent counts.
Hard links are limited to regular files on the same volume.

A symbolic link has mode type 0120000 and directory entry type 5. Its first
direct block stores 1 to 255 target bytes followed by zero padding. The size
excludes padding. Embedded NUL bytes are invalid. The target may be missing.
Relative targets start at the containing directory. VFS follows up to 40
links during a walk.

## Sparse files and allocation

A regular file can have one inline extent. All three fields are zero when
absent. Sequential writes grow the extent while the next block is free.
The original direct and indirect maps handle other runs and fragmented
writes. Their entries must be zero throughout the extent's logical range.
Validation checks logical overlap, EOF, physical bounds and unique ownership.

An unmapped block reads as zero. Extending a file or writing zeros into a
hole allocates no data blocks. Truncation clears any retained partial tail
before freeing blocks. The allocation reported by `st_blocks` is measured
in 512-byte sectors and includes indirect tables.

## Moves

Within a journaled volume, `rename` updates both parents, any replacement
and a moved directory's `..` in a single transaction. A directory cannot
replace a nonempty directory or move below itself. Mount points and their
ancestors are busy. The kernel updates affected working directory paths.
The `mv` command uses one rename per source and returns an error across
mounts. It does not copy and delete files.

## Compatibility

The superblock version remains 3. Older v3 images with zeroed reserved
fields are valid. Once an extent, timestamp or link is written, older kernels and
offline tools may reject the image. Upgrade the kernel and filesystem tools
together and keep a backup before using the new driver. Versions 1 and 2
retain their original layouts and lack these features.

Run `make silliconfs-check fsck-check` for storage and validation tests.
Run `make musl-check` for the guest syscall and libc tests.
