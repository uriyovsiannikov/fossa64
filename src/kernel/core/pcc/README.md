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
```

The third command lists `MKDIR,UNLINK` as blocked. The next command fails
with `EPERM`. Under the [netcalls example](../../../user/pcc/netcalls.filter),
`uname` still runs and `ping` fails at the ICMP call. The invoking shell keeps
its original permissions.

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
```

In a root image built with `populate_root --pcc-policy example.psc`
the file is available at `/etc/pcc/example.psc`. The Makefile builds
`src/user/pcc/netcalls.filter` this way. An installed file is inert until
a caller selects it.

The assembler expands `syscall NAME label` to `eq 0 NUMBER label`.
The input to this program is exactly one byte containing the native
syscall number. A `short 1 deny` guard proves that the following read
is safe. `accept` permits ordinary syscall dispatch and `drop` returns
`EPERM`. Ordinary permission checks still apply.

## ABI and verification

ABI v34 adds `SYSCALL_PCC_RESTRICT` (139). The musl wrapper in
`<sys/opensillicon.h>` is `int os_pcc_restrict(const void *image, size_t size)`.
It returns zero on success or -1 and sets `errno`.

| Result | Reason |
| --- | --- |
| `EBUSY` | More than one active context shares the process |
| `EFAULT` | The certificate could not be copied from userspace |
| `EINVAL` | Bad size, certificate, or mandatory syscall omitted |
| `EPERM` | A previous policy blocked the restriction syscall |

The kernel copies 12 to 1028 bytes into private memory. A four-byte
`PSC\x01` identifier precedes 1 to 128 little-endian records of eight
bytes each. The [ABI header](../../../include/abi/pcc.h) defines their layout.
The verifier shares the [length and termination rules](../../net/core/PCC.md)
with the Ethernet interpreter. The two formats have different identifiers
and cannot be substituted for each other.

At installation the kernel evaluates all 256 possible input bytes with
a maximum of 128 instructions per evaluation. It rejects any policy that
denies `exit`, `exit_group` or `sigreturn`. Repeated installations intersect
the permitted sets. A rejected update leaves the earlier policy intact.
Only the resulting bitmap is needed for dispatch on any CPU. Unknown and
retired syscall numbers retain the native `ENOSYS` result.

Threads share the bitmap and a denial counter. A child created by `fork`
inherits the mask with a fresh counter. Successful `exec` preserves both
and can further narrow the mask. Read-only `kern.pcc` returns an
`os_pcc_status` for the caller. Word `i / 64`, bit `i % 64` indicates
whether the filter permits number `i`. The counter covers PSC dispatch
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

Check for an OpenSillicon note of type `0x505343` in a `PT_NOTE` segment.
Use the supplied link scripts when building static programs. The kernel
parses the main executable's program headers from the private image.
It rejects duplicate certificates, invalid proofs and certificates on
the runtime linker with `ENOEXEC`. The initial process also receives any
embedded policy. The kernel rejects setuid or setgid execution under
either inherited or embedded restrictions with `EPERM`.

## Scope and tests

The proof describes the filter. Enforcement covers native syscall numbers
for the process and descendants. It does not inspect paths, arguments,
IPC payloads or existing descriptors. For example, a program may use
`read` and `write` on an inherited socket even with the netcalls example.
Close unneeded descriptors before running untrusted programs. Executable
notes are optional and unauthenticated. A party able to replace the file
can remove a note. Apply a policy from a trusted launcher to protect
against that case. No general memory safety property of the executable
or availability guarantee follows from this filter.

`make check-pcc` covers the verifier, notes and syscall bitmaps.
`make check-pcc-sanitize` adds host instrumentation. `make musl-check`
uses two-CPU QEMU guests to test static and dynamic executables, early
constructors, failure rollback, fork, exec and threads. `make musl-system-check`
drives the live console through the public `pccrun` interface.
