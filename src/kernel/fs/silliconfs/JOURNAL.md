# SilliconFS v3 metadata journal

The kernel and offline checker accept versions 1, 2 and 3. Only version 3
has a journal. Mount does not upgrade a volume. Both formatters now create
v3 by default. The Python packer accepts `--version 2` for older kernels.

## Layout

All integers are little endian. Blocks are 4096 bytes. The superblock at
block zero stores version 3 at byte 8 and the journal length (65 blocks,
u32) at byte 68. The journal follows the inode table and any metadata
checksum pages. The first data block follows the journal. Both bitmaps
and the inode table retain their v2 layout. The block bitmap reserves
the checksum pages and journal.

## Mirrored superblock

New checksummed v3 images set the u32 at offset 20 to 1 and reserve the
last 4096-byte block for an identical copy of block zero. The volume size
includes that block. The allocator, journal and discard path exclude it.
Both copies have the same CRC32 at offset 72. A zero flag preserves the
older layout and all previously usable blocks. Mount never adds a mirror
to an existing volume.

Mount accepts a single valid copy and reports a degraded volume. If the
primary is invalid, the final block must explicitly declare a mirror and
match the device size. Conflicting valid mirrored layouts are rejected.
After successful validation, offline `fsck_silliconfs -y` restores the
damaged copy from its peer, flushes it and verifies the result. Earlier
drivers reject the new flag. Upgrade the kernel and offline tools together.

## Metadata CRC32

New v3 volumes set the u32 at superblock offset 16 to 1. Zero retains
the original v3 layout. Earlier kernels reject the new flag. Mounting an
existing volume leaves its format unchanged. The Python packer accepts
`--no-checksums` to produce the original v3 layout.

The checksum area contains ceil(total_blocks / 1023) pages. Physical block
b uses entry b % 1023 in page b / 1023. Each entry is a little-endian
CRC32 of the entire metadata block. The last u32 in each page is the CRC32
of its preceding 4092 bytes. CRC32 uses the same polynomial and initial
and final values as the superblock checksum.

Checks cover the bitmaps, inode table, directory records, symlink targets,
indirect tables and extent nodes. Regular file data and free blocks have
no checksum requirement. Their entries may be stale. The superblock,
checksum pages and journal use their own checks. Metadata and checksum
updates commit together. Mount checks metadata through the journal overlay.
Offline fsck also verifies pages containing no live metadata. A mismatch
stops repair because the correct contents cannot be inferred from CRC32.

The runtime uses slicing-by-eight with the same reflected IEEE CRC32
polynomial. Seven extra lookup tables occupy 7 KiB per loaded copy of
the implementation. The first caller builds them once. Concurrent calls
can use the byte loop until the tables are ready.

## Journal header

The first journal block is the commit record. An all-zero block means
there is no pending transaction. The next 64 blocks hold full block images.
Only the first N images belong to the pending transaction.

| Byte offset | Meaning |
| --- | --- |
| 0 | Eight ASCII bytes `SFS3REDO` |
| 8 | Number N of block images, u32, 1 through 64 |
| 12 | CRC32 of the entire commit block with this field zeroed |
| 16 | N distinct home block numbers, u32 each |
| 272 | One u32 CRC32 per consecutive pair of images in slot order |

The checksum of an odd final image covers that image alone. Unused bytes
in the commit block must be zero. The record fits within the first
512-byte sector. Home blocks cannot point at block zero or into the log.

## Sequential reads

On v3 the kernel block adapter accepts aligned multi-block requests. A
large file read batches up to eight 4 KiB blocks within its requested
range. When the next read begins at the previous end, the same window
can extend past the request. This hint belongs to the vnode, so interleaved
readers can interrupt each other's sequential pattern.

A cache miss can start a synchronous fill within one inline or tree extent.
The window stops at EOF, a bitmap page boundary, a free block, a cached
block or a journal image. Pointer mappings use ordinary single-block reads.
If a multi-block request fails, only the requested block is retried and
the speculative buffer is ignored. Mounts without the optional aligned
scratch space (up to 36 KiB), sufficient cache or a multi-block callback
continue with single-block reads.

The host test reads 17 contiguous blocks one at a time from a cold data
cache. It checks for one single-block request and two eight-block requests.
These counts measure the filesystem interface.

## Multi-page DMA

NVMe and AHCI transfer up to eight pages (32 KiB) per command. NVMe
uses PRP2 directly for a second page and a PRP list for longer requests.
It observes the controller's MDTS and falls back to one page if the
larger DMA allocation fails. AHCI uses one PRDT entry per available
page and can operate with fewer than eight pages.

Sequential reads and contiguous journal payload writes share the aligned
scratch buffer under the mount lock. The commit record and all barriers
remain separate. Home-block writes still use individual requests.
An interrupted payload cannot publish a new commit record.

Run `make storage-dma-check` with OVMF configured to trace QEMU commands,
check 320 pages of data in the guest and on disk, and run offline fsck.
The test covers NVMe with 512-byte and 4096-byte sectors, NVMe with an
8 KiB transfer limit and AHCI.

## Bounded writeback

The kernel block adapter enables writeback on v3. Other device providers
opt in with `silliconfs_device.writeback`. Without the additional 64-slot
buffer (about 260 KiB per mount), writes remain synchronous. The disk
format is unchanged.

Creates, mkdir, unlink, rmdir and writes of up to 16 KiB can share a
commit across files and directories. Reads consult the current operation,
then the pending group, then the normal block cache. Only successful
operations or reported short prefixes join the group. A rejected name
or duplicate entry leaves earlier changes intact. Newly allocated blocks
are initialized in the overlay because an uncommitted removal may have
freed storage that the last durable filesystem image still references.

The mount commits after 16 operations that stage changes, at 48 distinct
images, or before adding an operation that might exceed the 64 slots.
Larger writes, rename, hard links, symlinks, truncate, range operations,
trim and defragmentation drain the group first. A read that updates atime
also forces a commit. Large orphan reaps retain their checkpoint protocol.

The final vnode release of a buffered writer drains the group. Closing an
empty newly created file can leave its directory entry pending. Sync the
parent directory to persist a creation or removal before the next drain.
Unmount waits for references to be released and drains pending updates.
If that drain fails, the first unmount reports the failure and a subsequent
attempt can detach the disabled mount for recovery.

The kernel wakes a writeback thread on the boot processor once per
second of scheduler ticks. The worker defers preemption across the mount
walk to protect the shared list while allowing device interrupts. It checks mounted filesystems on
return to userspace or while waiting for blocked processes. The timer
interrupt handler performs no disk I/O. Clean mounts need no device flush.
If thread allocation fails, the same periodic check runs inline at these
points. Long kernel operations can delay a pass. The interval is a target,
not a durability deadline. Host tools driving vnode operations directly
must arrange their own periodic checks if they opt into writeback.

A crash can lose the pending group. Use fsync to ensure durability and
check its result. A failed background commit causes fsync to return EIO.
The QEMU target `make writeback-check` verifies that open writers reach
disk during sleep and during a busy loop, then checks each stopped image
with offline fsck.

Last-reference cleanup cannot report errors to the caller. A failed
commit disables further I/O until remount. Global sync, reboot and poweroff
sync mounted filesystems before flushing block devices.

## Commit and recovery

One operation at a time accesses the overlay on a v3 mount. Repeated
writes to one block replace its staged image. Direct writes send regular
file data to its home location before the metadata commit. Buffered writes
stage both data and metadata. Truncate and hole punching also stage any
partial blocks they clear.

1. Write the payload slots and flush them together with ordered data.
2. Write the commit record and flush.
3. Copy the images to their home blocks and flush.
4. Zero the commit block and flush before reusing the slots.

When fsync commits a pending group, step 4 also completes the requested
device flush. With no pending group, fsync still calls the device directly.
Failure at any commit barrier stops the mount from accepting further I/O.

For paired timing runs from the repository root, use
`python3 tests/storage/compare_sfs.py --sync 8b2d211c 844657d4 --ram 8 --direct 4`.
The CRC workload covers 32 MiB in 4 KiB calls. The synchronous overwrite
workload verifies file contents after remount and measures 512 writes of
128 bytes with a sync after each. Direct mode uses an anonymous file in
the current directory with O_DIRECT and fdatasync on the host.

A commit failure stops further file operations until remount. A device
with no flush callback must provide synchronous ordered writes. Durability
assumes a functioning device flush and atomic commit-sector writes.
Direct in-place overwrites of ordinary file contents are not atomic.

Mount checks record bounds and checksums, then validates the filesystem
through the staged overlay before applying any home writes. Replay is
idempotent. A damaged record fails validation and is left intact.
Orphan cleanup follows replay. Large orphan cleanup can checkpoint batches
while the persistent REAPING flag allows interrupted work to resume.

Large writes may return a short count at the journal limit. A single
truncate touching too many distinct bitmap pages can fail with ENOSPC
even with free disk space. The v3 lock serializes synchronous device I/O
on each mount. This can increase latency under concurrent workloads.

## Online maintenance

Run `defrag path` on a writable regular file. It moves only physically
fragmented runs. Each run needs a contiguous free destination of equal
length. The old mapping remains usable until the journal commits. A
failure leaves completed runs in place. Sparse gaps and reservations
past EOF are preserved. Copying a large run holds the mount lock during
synchronous I/O, so schedule this operation during quiet periods.

As root, use `fstrim /mountpoint` on the root directory of a mounted v3
volume. This explicit operation issues synchronous deallocation requests
for free bitmap ranges after a successful flush. The allocator cannot
reuse those blocks while a request is in flight. SATA TRIM and NVMe
Dataset Management require device support. Unsupported devices return
EOPNOTSUPP. The operation can stop after a partially completed scan.
Discard does not guarantee secure erasure or subsequent zero reads.

Run `make trim-check` with OVMF configured to exercise both drivers on
temporary QEMU disks. The test checks a free block, the adjacent backup
superblock and offline filesystem integrity.

## Offline checks

Run `make silliconfs-check` for the legacy and journal tests. Use
`src/build/fsck_silliconfs -n image` on an offline host image, or
`fsck_silliconfs -n /dev/ada0p2` on an unmounted volume in the OS.
Read-only checks report pending replay without modifying the device.
Use `-y` to apply a validated transaction, repair leaked blocks and
finish orphan cleanup. Exit codes are 0 for clean, 1 for repaired,
4 for pending issues and 8 for failed checks or I/O errors.
