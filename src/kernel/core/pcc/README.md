# Proof-carrying syscall filters

Every newly built root image includes `/bin/pccrun`. Use `make run-live`
for a fresh guest without changing your writable disk. No filter is
installed by default. From the guest console try these commands.

```sh
pccrun -l
pccrun -s
pccrun -d mkdir,unlink pccrun -s
pccrun -d mkdir mkdir /tmp/pcc-test
pccrun -f /etc/pcc/netcalls.psc uname
pccrun -f /etc/pcc/netcalls.psc ping 10.15.3.2
pccrun -f /etc/pcc/localipc.psc svctl list
pccrun -f /etc/pcc/readopen.psc cat /etc/hosts
pccrun -f /etc/pcc/readopen.psc touch /tmp/pcc-test
```

The third command lists `MKDIR,UNLINK` as blocked. The next command fails
with `EPERM`. Under the [netcalls example](../../../user/pcc/netcalls.filter),
`uname` still runs and `ping` fails at the ICMP call. The
[readopen example](../../../user/pcc/readopen.filter) permits `cat` to
open an existing file for reading and denies `touch` a writable descriptor.
The [localipc example](../../../user/pcc/localipc.filter) permits `svctl`
to reach init through its Unix socket. The invoking shell keeps its
original permissions.

- `-l` prints native ABI numbers and names. The names come from the
  [syscall registry](../../../include/abi/syscall_list.h).
- `-d` denies the listed calls. `-a` allows only the listed calls and
  the three mandatory calls. Names are case insensitive. An allow list
  must include `execve` and any calls required by the runtime linker,
  libc and the program itself. Denying a startup call may prevent startup.
- `-f` installs a compiled certificate. Policy files are read before
  installation. Use a trusted path when imposing restrictions on another
  program.
- `-s` reads `kern.pcc` and prints the current process's effective policy.
  The read also requires `sysctl` permission. A newly forked command
  starts with zero denials, so this is not a log of other processes.
- `-e` requires a matching proof in the target executable and all later
  executables. `-S` reports this separate requirement via `kern.pcc_exec`.

For example, the following allow list runs the current dynamic `uname`.

```sh
pccrun -a execve,openat,read,lseek,close,map_library,mmap,mprotect,set_fs_base,set_tid_address,write,writev,sysctl /bin/uname
```

## Write and assemble a policy

Create a text file named `example.filter` on the build host.

```
short 1 deny
syscall mkdir deny
syscall unlink deny
accept
deny: drop
```

```sh
python3 src/tools/packers/pcc.py --syscalls example.filter example.psc
make pcc-checker
src/build/pcc-check --syscalls example.psc
```

In a root image built with `populate_root --pcc-policy example.psc`
the file is available at `/etc/pcc/example.psc`. The standard root and
Weston images include `netcalls`, `localipc`, `readopen` and `reader`
from [the example policies](../../../user/pcc/). An installed file is
inert until a caller selects it.

The host checker links the kernel verifier and reports blocked names and
argument tests. Pass multiple files to preview their intersection in order.
The host process keeps its own permissions.

```sh
make src/build/pcc/netcalls.psc src/build/pcc/readopen.psc
src/build/pcc-check --syscalls src/build/pcc/netcalls.psc src/build/pcc/readopen.psc
```

The assembler expands `syscall NAME label` to `eq 0 NUMBER label`.
The input to this PSC v1 program is exactly one byte containing the native
syscall number. A `short 1 deny` guard proves that the following read
is safe. `accept` permits ordinary syscall dispatch and `drop` returns
`EPERM`. Ordinary permission checks still apply.

## Check scalar arguments

The assembler selects PSC v2 when a policy uses `require`. Its 49-byte
input begins with the syscall number and continues with six little-endian
64-bit arguments. Argument indices 0 through 5 correspond to `rdi`, `rsi`,
`rdx`, `r10`, `r8` and `r9`. The following policy is shipped as
`/etc/pcc/readopen.psc`.

```
short 49 deny
syscall openat check
accept
check: require 2 0x643 0 deny
accept
deny: drop
```

`require INDEX MASK VALUE LABEL` continues when `(argument & MASK) == VALUE`.
On failure, `LABEL` must lead directly to `drop`. Masks are nonzero and
values may only set bits in the mask. Here argument 2 contains the
[native flags](../../../include/abi/fcntl.h). The mask selects both access
mode bits and `O_CREAT`, `O_TRUNC` and `O_APPEND`. This check covers
`openat` only. It leaves other filesystem calls and previously acquired
descriptors available.

The assembler expands each requirement into byte tests. `CLEAR` and `SET`
require every selected bit to be zero or one, respectively. They can read
only offsets 1 through 48 with a sufficient proven input length. `eq` in
PSC v2 can read only offset zero. For any syscall number there is therefore
at most one path that can reach `accept`. The kernel combines all its
requirements into one masked equality for each affected argument.
Conflicting bits deny the whole call. A policy can hold up to 16 distinct
number and argument pairs after merging. Blocking a number frees its slots.

## Keep local sockets available

The `localipc` policy checks all 64 bits of argument 0 to `socket` and
`socketpair`. Only [`OS_AF_UNIX`](../../../include/abi/socket.h) is allowed.
It also denies the dedicated UDP send and receive calls and ICMP echo.
Unix socket connections and descriptor passing remain available.

```sh
pccrun -f /etc/pcc/localipc.psc svctl list
pccrun -f /etc/pcc/localipc.psc ping 10.15.3.2
pccrun -f /etc/pcc/localipc.psc weston
```

The first command lists services. The second fails with `EPERM`. Run the
last command in the Weston image. `make weston-check` runs the desktop
and terminal under this policy, then starts a second session from the
original shell. A process can still use network descriptors it inherits
or receives over Unix sockets, or ask a local service to access the network.

## ABI and verification

ABI v34 introduced `SYSCALL_PCC_RESTRICT` (139). ABI v35 added
`SYSCALL_PCC_REQUIRE_EXEC` (140), v36 added `SYSCALL_PCC_CHECK_EXEC`
(141) and v37 adds `SYSCALL_PCC_CHECK_LAUNCH` (142). The musl wrappers
return zero on success or -1 and set `errno`.

```c
#include <sys/fossa64.h>

int os_pcc_restrict(const void *image, size_t size);
int os_pcc_require_exec(const void *image, size_t size);
int os_pcc_check_exec(const char *path);
int os_pcc_check_launch(const char *path, const void *image, size_t size);
```

| Result | Reason |
| --- | --- |
| `EBUSY` | More than one active context shares the process |
| `EFAULT` | The certificate could not be copied from userspace |
| `EINVAL` | Bad size or proof, mandatory call restricted, or more than 16 guards |
| `EPERM` | A previous policy blocked the restriction syscall |

The kernel copies 12 to 1028 bytes into private memory. A four-byte
`PSC\x01` or `PSC\x02` identifier precedes 1 to 128 little-endian records of eight
bytes each. The [ABI header](../../../include/abi/pcc.h) defines their layout.
The verifier shares the [length and termination rules](../../net/core/PCC.md)
with the Ethernet interpreter. The two formats have different identifiers
and cannot be substituted for each other.

At installation the kernel specializes the filter for all 256 numbers with
at most 128 instructions per number. It requires `exit`, `exit_group`
and `sigreturn` to be available for every argument tuple. Repeated
installations intersect permissions. A rejected update leaves the earlier
policy intact. Dispatch uses a bitmap and checks scalar conditions only
for guarded numbers. No bytecode runs at dispatch time. Unknown and
retired syscall numbers retain the native `ENOSYS` result.

Threads share the policy and a denial counter. A child created by `fork`
inherits the policy with a fresh counter. Successful `exec` preserves both
and can further narrow the policy. Read-only `kern.pcc` returns an
`os_pcc_status` (version 2) for the caller. A set bit `i % 64` in
`allowed[i / 64]` permits number `i` subject to all matching entries among
the first `guard_count` elements of `guards`. The counter covers PSC dispatch
denials only. An inactive policy permits every number through this check.

## Embed a policy in an executable

To apply a policy before the dynamic linker or constructors execute,
include a [note object](../../../user/pcc/note.S) in the final link.
After `make musl` and assembling `example.psc`, build on the host.

```sh
cc -Isrc/include -DPCC_POLICY='"example.psc"' -c src/user/pcc/note.S -o note.o
src/build/musl/sysroot/bin/musl-gcc program.c note.o -o program
readelf -n -l program
```

Check for a Fossa64 note of type `0x505343` in a `PT_NOTE` segment.
The owner must be exactly `Fossa64` including its terminating NUL.
The kernel rejects any other owner for this note type.
Use the supplied link scripts when building static programs. The kernel
parses the main executable's program headers from the private image.
It rejects duplicate certificates, invalid proofs and certificates on
the runtime linker with `ENOEXEC`. The initial process also receives any
embedded policy. Intersecting inherited and embedded policies can fail
with `E2BIG` if the result exceeds 16 guards. The old process continues
with unchanged permissions. The kernel rejects setuid or setgid execution under
either inherited or embedded restrictions with `EPERM`.

## Require a proof on exec

The `-e` option installs an execution contract in the launcher. Every
subsequent main executable must carry a PSC whose permissions are a
subset of that contract. The caller's existing permissions stay unchanged
until an image starts. The requirement persists across `fork` and
successful `exec`. Additional contracts can only narrow it.

```sh
pccrun -e /etc/pcc/readopen.psc -S
pccrun -e /etc/pcc/readopen.psc /bin/cat /etc/hosts
pccrun -e /etc/pcc/readopen.psc /bin/pcccat /etc/hosts
```

The first command displays the requirement and exits. Plain `cat` has no
note, so the second command fails with `EPERM`. The third command prints
the hosts file. `pcccat` links the same implementation with the
[reader certificate](../../../user/pcc/reader.filter). Its allow list
covers the loader, memory management, descriptor I/O and required calls.
It rules out `fork`, `execve` and dedicated socket calls. It still permits
writes on inherited descriptors.

For each of 256 numbers the kernel checks that every allowed call is
also allowed by the contract. Every bit the contract fixes must be fixed
to the same value in the image. The test covers all six 64-bit arguments
without enumerating their values. It includes reserved numbers. The
kernel checks the verified note from the private executable image before
intersecting with inherited permissions. Even a contract permitting all
calls requires an explicit note. A missing or weaker proof returns
`EPERM`. A malformed note returns `ENOEXEC`. Both leave the running
image intact.

`kern.pcc_exec` uses the same status layout as `kern.pcc`. Its masks
describe the required upper bound. Its `denied_calls` field counts images
rejected for missing or weaker proofs. A successful `exec` preserves
the counter and `fork` starts a fresh one.

Check the proof in a linked executable on the host with the same ELF
validator and verifier used by the kernel.

```sh
make src/build/coreutils/pcccat.elf src/build/pcc/readopen.psc
src/build/pcc-check --elf src/build/coreutils/pcccat.elf
src/build/pcc-check --requires src/build/pcc/readopen.psc --elf src/build/coreutils/pcccat.elf
```

`--requires` also works before `--syscalls`. On a permission mismatch
the checker shows one syscall number and six register values admitted
by the candidate but denied by the contract. The host check covers the
main ELF and its note. Filesystem permissions, loader availability and
inherited restrictions still apply at execution.

Both the guest and the host ship the file checker. The guest can also
ask the kernel to check the main executable with the calling user's
execute permissions, even when it cannot read the file directly.

```sh
pcc-check --elf /bin/pcccat
pccrun -e /etc/pcc/readopen.psc -c /bin/pcccat
```

The second command installs a contract in the launcher and calls
`os_pcc_check_exec`. It never runs the target. An inactive contract
returns `EINVAL`. The kernel checks the path, execute permissions, ELF
structure, proof and whether the inherited restrictions and note fit the
guard limit. Preflight leaves the counters unchanged. It neither checks
runtime dependencies nor reserves the file. The next `exec` takes and
verifies a new snapshot.

## Check the filter and executable together

Put `-e` first to combine a required proof with `-f`, `-a` or `-d`.
Use `-c` with an executable path to check the combination before launching.

```sh
pccrun -f /etc/pcc/netcalls.psc -c /bin/cat
pccrun -e /etc/pcc/readopen.psc -f /etc/pcc/netcalls.psc -c /bin/pcccat
pccrun -e /etc/pcc/readopen.psc -f /etc/pcc/netcalls.psc /bin/pcccat /etc/hosts
```

With a prospective syscall filter, `-c` uses `os_pcc_check_launch`.
This models the install in a private copy of the calling process's
restrictions, even if the new filter would block the check itself.
Like an install, this check requires a single active context and
permission to call `os_pcc_restrict` with the supplied buffer and size.
An inherited restriction can block the install. Testing that restriction
leaves the live denial counter unchanged.
A launcher denying `execve` outright or a set-ID target returns `EPERM`.
The kernel checks the note independently against any active contract,
then verifies that combining the note with the prospective policy fits
the 16 guards. A seventeenth pair returns `E2BIG`. Neither policy is
installed by the query. Without a contract a note is optional.

Success does not predict every runtime result. The actual register
values of a guarded `execve`, interpreter and library dependencies,
and any calls made by the program are outside this check.

For an offline check, supply a launcher certificate followed by the
linked program. The checker reads both files without executing either.

```sh
make check-pcc-userspace
src/build/pcc-check --launch src/build/pcc/netcalls.psc src/build/coreutils/cat.elf
src/build/pcc-check --requires src/build/pcc/readopen.psc --launch src/build/pcc/netcalls.psc src/build/coreutils/pcccat.elf
```

The report describes the intersection of the filter and the main
executable's note. A required proof must hold for the note alone.
File access uses the host's read permissions. The checker has no access
to the target process's credentials, counters or inherited restrictions.
The same options work with `/bin/pcc-check` in a guest.

## Apply a policy to a service

Set `pcc=netcalls` in a service file under `/etc/service.d/` to load
`/etc/pcc/netcalls.psc`. The value is a basename of 1 to 31 ASCII letters,
digits, hyphens or underscores. The directory and regular file must be
root-owned and must not grant write access to group or other users.
The standard `/etc/service.d/console.conf` requests no policy. If the
service directory is missing, init reports the error and does not start
an implicit console.

For a one-shot test service use a file named `policy-check.conf` with
these contents.

```ini
command=/bin/pccrun -s
uid=1000
gid=1000
restart=never
pcc=netcalls
```

Add `pcc_exec=NAME` to require a matching or stronger note on every
executable launched by the service. It uses the same directory and file
rules. Both options may be used together. For example, a second one-shot
service can read the hosts file under two independent restrictions.

```ini
command=/bin/pcccat /etc/hosts
uid=1000
gid=1000
restart=never
pcc=netcalls
pcc_exec=readopen
```

PID 1 snapshots both certificates. A temporary child assumes the
configured credentials, installs any contract, checks the executable
together with the prospective filter and tests the actual installation.
This order permits the filter to block the preflight syscall.
A missing required proof, a weaker or invalid proof, a blocked launch
or an oversized guard table rejects the configuration, leaving a working
service intact on reload. At startup the service child sets its credentials,
prepares its environment and installs the contract followed by the syscall
filter.
The restrictions also apply to a console's rescue shell.
Installation failure stops the child.
Check `/var/log/services/policy-check.log` as root for the effective mask.

A restart uses the last accepted snapshot. As root, use `svctl reload`
after editing a policy and `svctl restart policy-check` to run a fresh
process. Reload does not change running processes. A bad certificate
rejects the reload and leaves the current configuration intact. A valid
certificate may still deny a syscall needed for startup. The kernel
checks the actual executable at launch. An otherwise valid contract
can prevent startup if the program lacks a matching proof. In particular,
the standard shell and its rescue fallback have no embedded certificate.

## Scope and tests

The proof describes the filter. Enforcement covers native syscall numbers
and selected raw register bits for the process and descendants. A pointer
is just a number. The kernel never follows it while evaluating the policy.
The filter cannot inspect paths, IPC payloads or descriptor contents.
For example, a program may use
`read` and `write` on an inherited socket even with the netcalls example.
Close unneeded descriptors before running untrusted programs. Executable
notes are unauthenticated. Without a trusted execution contract a party
able to replace the file can remove a note. With a contract, a replacement
still has to satisfy it, even if its code is entirely different.
No general memory safety property of the executable
or availability guarantee follows from this filter.

`make check-pcc` covers the verifier, notes, syscall bitmaps and argument
specialization. It compares all 384 argument bits and the lowest 20 bits
of `openat` flags with the reference interpreter.
`make check-pcc-sanitize` adds host instrumentation. `make musl-check`
uses two-CPU QEMU guests to test static and dynamic executables, early
constructors, failure rollback, fork, exec and threads. `make musl-system-check`
drives the live console through the public `pccrun` interface.
`make check-pcc-userspace` checks every main ELF in the root build
against the kernel's loader rules and an example launcher policy.
`make check-pcc-init` checks PID 1 with a valid note, a wrong owner,
a foreign interpreter, a corrupted rank, duplicate proofs and a policy
on the runtime loader. A control image changes only the loader note
type to verify handling of unrelated notes.
`make check-pcc-services` exercises real init and svctl with a disposable
root, including a failed policy reload and a subsequent restart. It also
denies `map_library` to the console and checks that a child of the static
rescue shell still has the configured syscall and argument restrictions.
Use `make -j4 check-pcc-all` to run the full suite including Ethernet.
