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
| 124 | u32 | Physical block of the extent tree root, or zero |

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
The first 12 logical blocks can also use direct slots. Additional runs
starting at block 12 or later can use a two-level radix tree. The original
indirect maps remain readable and provide a fallback if a leaf is full or
a new tree would require too much free space. These maps may coexist in one
file. Each logical block and each physical block has at most one owner.

The root is a 4096-byte array of 1024 little-endian u32 block numbers.
Slot i covers logical blocks [2048*i, 2048*(i+1)). Zero means no leaf.
Each leaf starts with a u32 record count (1 to 511) and a reserved zero
u32. Sorted records occupy eight bytes each.

| Record offset | Type | Meaning |
| --- | --- | --- |
| 0 | u16 | Logical block relative to the leaf base |
| 2 | u16 | Length in blocks, greater than zero |
| 4 | u32 | First physical data block |

Unused leaf bytes are zero. Runs cannot overlap, cross a leaf boundary or
extend beyond the last block containing file data. The tree preserves the
existing maximum file size. The journal commits the tree, bitmap and inode
changes together after data writes.

An unmapped block reads as zero. Extending a file or writing zeros into a
hole allocates no data blocks. Truncation clears any retained partial tail
before freeing blocks. The allocation reported by `st_blocks` is measured
in 512-byte sectors and includes indirect tables, tree roots and leaves.

`SEEK_DATA` and `SEEK_HOLE` use block allocation, so a mapped block full
of zeros is data. Both return ENXIO for a starting offset at or beyond
EOF. From inside the file, EOF is the implicit final hole. Seeking past
the last data run with `SEEK_DATA` returns ENXIO.

## Range operations

ABI 41 adds `fallocate` on writable regular files on journaled volumes.
Mode zero reserves all intersecting blocks, preserves existing bytes and
extends EOF if necessary. `posix_fallocate` uses that mode. KEEP_SIZE
reserves zeroed blocks even beyond EOF without extending the file.
Reservations use direct and indirect pointers. They count toward
`st_blocks` and become visible to sparse seeks only within EOF.

PUNCH_HOLE requires KEEP_SIZE. Complete blocks are released and partial
edges are zeroed. The file size and descriptor position stay unchanged.
A split can require new tree blocks or another leaf entry. Each range
operation must fit in one 64-slot journal transaction, including checksum
pages. Insufficient space or journal capacity returns ENOSPC and discards
the staged changes. Smaller ranges can be submitted separately.

The base system command accepts binary K, M and G suffixes.

```sh
fallocate -l 4M example.bin
fallocate -k -o 4M -l 1M example.bin
fallocate -p -o 1M -l 2M example.bin
```

## Directory lookup

Each mount caches up to eight in-memory name indexes for multi-block
directories. A hash hit is checked against the exact name in the directory
block. A namespace change invalidates affected indexes, including a moved
directory whose parent changes. Each index holds up to 6144 names. Larger
directories and allocation failures use a linear scan. The index is built
on demand and does not change the directory format on disk.

## Moves

Within a journaled volume, `rename` updates both parents, any replacement
and a moved directory's `..` in a single transaction. A directory cannot
replace a nonempty directory or move below itself. Mount points and their
ancestors are busy. The kernel updates affected working directory paths.
The `mv` command uses one rename per source and returns an error across
mounts. It does not copy and delete files.

## Compatibility

The superblock version remains 3. Older v3 images with zeroed reserved
fields are valid. Kernels predating tree support reject nonzero root pointers. Older kernels and
offline tools may reject the image. Upgrade the kernel and filesystem tools
together and keep a backup before using the new driver. Versions 1 and 2
retain their original layouts and lack these features.

Run `make silliconfs-check fsck-check` for storage and validation tests.
Run `make musl-check` for the guest syscall and libc tests.
