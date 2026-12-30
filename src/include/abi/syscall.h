#ifndef ABI_SYSCALL_H
#define ABI_SYSCALL_H

// ABI v41. retired slots: 4–10, 14, 17, 23, 33, 34, 41, 43–47, 49–51, 53, 58,
// 63, 67, 69, 81–90, 91–94, 96, 101, 109 and 121.
// slots are never reused; rebuild userspace after an ABI change
#define SYSCALL_ABI_VERSION 41U

// FALLOCATE(fd, mode, offset, length) uses OS_FALLOC_FL_* from abi/fcntl.h.

#ifdef __ASSEMBLER__
#define OS_SYSCALL(name, number) .equ name, number ;
#include "abi/syscall_list.h"
#undef OS_SYSCALL
#else
enum os_syscall_number {
#define OS_SYSCALL(name, number) name = number,
#include "abi/syscall_list.h"
#undef OS_SYSCALL
};
#endif

// process private 32 bit wait words: WAIT(address, expected, relative timespec
// or NULL); WAKE(address, maximum) returns the number released. aligned words
// are keyed by process group and virtual address, never across fork
// SET_TID_ADDRESS(address_or_null) returns TID and replaces the caller's
// clear on exit word. a missing/unwritable mapping at exit is ignored
// RENAME(old_path, new_path) atomically replaces same directory regular
// files. other rename modes return EOPNOTSUPP; mount crossings return EXDEV
// PCC_RESTRICT(image, size) intersects the calling process's syscall set
// with a verified PSC filter. single threaded install, inherited on exec
// PCC_REQUIRE_EXEC(image, size) requires every subsequent main executable
// to carry a PSC at least as restrictive as the supplied contract
// PCC_CHECK_EXEC(path) checks a main executable against the installed
// contract without running it or granting a reusable authorization
// PCC_CHECK_LAUNCH(path, image, size) additionally models installing a
// PSC before exec. the inherited execution contract may be inactive
// SHM_OPEN_ANON() returns a private, close on exec read/write descriptor.
// SHM_TRUNCATE(fd, size) resizes shared memory or a writable regular file.
// SHM_MAP(fd, length, prot, byte_offset)
// installs a page aligned shared view, released by MUNMAP(base, length)
// FACCESSAT(dirfd, path, mode, flags) defaults to real credentials.
// FSTATAT and FACCESSAT both accept AT_SYMLINK_NOFOLLOW.
#define OS_AT_FDCWD (-100)
#define OS_AT_SYMLINK_NOFOLLOW 0x100U
#define OS_AT_SYMLINK_FOLLOW 0x400U
#define OS_AT_EACCESS 0x200U
#define OS_WAIT_NOHANG 1U
#define OS_SOCKET_KIND_UNIX 1U
#define OS_SOCKET_KIND_TCP 2U
#define OS_SOCKET_KIND_UDP 3U
#include "abi/power.h"

#endif
