# Proof-carrying Ethernet filters

The optional PCC boot images load a mandatory filter before SMP and driver
startup. The boot CPU copies and checks the program before publishing it.
A missing or rejected filter halts boot. Ordinary images without a filter
or PCC options keep the existing receive path.

The [syscall filter](../../core/pcc/README.md) shares this verifier.
It uses a separate certificate format and can run without an RX policy.

| Target | Boot mode | Late module policy |
| --- | --- | --- |
| `make run-live` | No filter | Normal |
| `make run-pcc` | `pcc=required`, bytecode interpreter | Normal |
| `make run-pcc-native` | `pcc=native pcc_seal`, verified x86-64 | Additional restrictions only |
| `make run-pcc-disk` | Bytecode, writable disk | Normal |
| `make run-pcc-native-disk` | Verified x86-64, writable disk | Additional restrictions only |

Both `-disk` targets share `src/build/pcc-root.img`. On first use the
build initializes it from the current live root. Later builds leave the
guest's files intact, including old userspace binaries. The ordinary
`src/build/root.img` is separate. `make clean` removes files under
`src/build`, so keep important data outside that directory. Select an
existing raw SilliconFS image with `PCC_DISK=/path/to/guest.img`. QEMU
opens it for writing.

The `pcc-disk-iso` and `pcc-native-disk-iso` targets build just the boot
media. The proof stays on the boot ISO and is checked on every boot.
Use `make check-pcc-disk` to exercise both engines with one disposable
disk, first via AHCI and then via NVMe.

## Try it

Use Python 3.10 or later for the assembler. `make -j4 check-pcc-all`
runs the host and QEMU checks for both Ethernet engines, executable notes,
process policies and services. Use `make check-pcc-sanitize` for a separate
host run with ASan and UBSan. Individual targets are also available.

```sh
make check-pcc
make check-pcc-boot
make check-pcc-net
make check-pcc-native
make check-pcc-native-boot
make check-pcc-native-net
make check-pcc-seal
make run-pcc
make pcc-iso PCC_SOURCE=path/to/my.filter PCC_CONTRACT=basic
make pcc-native-iso PCC_SOURCE=path/to/my.filter
```

The boot tests corrupt temporary copies of the images. The network tests
use a private socket pair to send frames through QEMU's e1000. The native
host test requires x86-64 Linux with 4 KiB pages and permission to change
a private mapping from writable to executable.

The output under `src/build/` is `rx.pcc` and `opensillicon-pcc.iso` for
the interpreter, or `rx.pcc.ko` and `opensillicon-pcc-native.iso` for native
execution. Both demonstration ISOs default to `PCC_CONTRACT=ipv4-arp`.
The build runs the kernel's C checkers on the assembler output before
replacing a previously built filter. You can also inspect files on the
host without executing their code.

```sh
make pcc-checker
src/build/pcc-check --rx --ipv4-arp src/build/rx.pcc
src/build/pcc-check --native --ipv4-arp src/build/rx.pcc.ko
```

Omit `--ipv4-arp` to accept either version. The report names the actual
contract, engine, instruction count and step bound. The kernel always
rechecks the bytes it loads.

For a custom Limine entry use one `module_string: net/pcc`, the boot mode
above and `pcc_ipv4_arp` to require this contract. The selected engine never falls back
to the other format. The native module appears as `pcc-rx` in `kldstat`.
Duplicate options and unknown `pcc=` or `pcc_` options halt boot. A seal
or contract flag without an explicit engine requires a bytecode filter.

Run `netconf -p` or read `net.pcc` with `sysctlbyname`. The counters count
each filtered frame once, after all active restrictions. Each counter is
read atomically. The pair may change during a snapshot. `max_steps` sums
the certified entry ranks, in logical blocks per frame.

The [example](ethernet.filter) checks the outer EtherType at offsets 12 and
13. It passes IPv4 and ARP and drops short, IPv6 and VLAN-tagged frames.
It does not validate the contents of IPv4 or ARP packets. Filtering occurs
in `net_device_receive` after driver ownership checks, before delivery to
CycloneTCP. Rejected buffers return to the pool. Transmit and traffic that
bypasses this receive function are outside its scope.

## Instruction set and certificate

Use one instruction per line, optional labels ending in a colon, and
`#` for comments. Offsets and branch destinations start at zero.

| Source | Opcode | Effect |
| --- | --- | --- |
| `drop` | 0 | Discard frame |
| `accept` | 1 | Pass frame |
| `short N label` | 2 | Jump if frame length is less than N, otherwise continue |
| `eq K V label` | 3 | Jump if byte K equals V, otherwise continue |

The header is ASCII `PCC` followed by a version byte. Each of 1–128 records
contains opcode (u8), V (u8), N or K (u16), destination (u8), rank (u8)
and minimum frame length (u16). Version 1 ends there. Version 2 adds an
EtherType mask (u8) to each record. Integers are little-endian. Unused
operands must be zero.

The entry minimum is zero. Each edge must imply the destination minimum.
Only the fallthrough of `short N` strengthens the lower bound to the larger
of N and the current minimum. At a join the producer takes the smallest
incoming guarantee. A read at K requires K strictly below the current
minimum. Induction over executed edges therefore bounds all reads by the
supplied frame length, assuming a valid buffer of that length.

Each rank lies between one and the program size. Every edge strictly
decreases rank and both verdicts have rank one. Thus every path terminates
within 128 instructions, including paths that jump backward. The interpreter
also checks the step budget and read bounds at runtime.

## Optional EtherType contract

The `--ipv4-arp` assembler flag generates a version 2 certificate. Its
six-bit mask overapproximates which outer EtherTypes may reach each block.
Bits 0 through 5 denote the following combinations, in order.

| Byte 12 | Byte 13 = 00 | Byte 13 = 06 | Other low byte |
| --- | --- | --- | --- |
| 08 | IPv4, bit 0 | ARP, bit 1 | bit 2 |
| Other high byte | bit 3 | bit 4 | bit 5 |

Entry must allow all six classes. Comparisons at offsets 12 and 13 may
eliminate classes on either branch. Comparing one member of an "other"
class cannot eliminate the whole class on mismatch. The checker verifies
that each edge preserves all still-feasible classes. An accept instruction
must prove at least 14 bytes and a subset of bits 0 and 1. This is a
sufficient condition. More complex safe programs may be rejected if the
six classes cannot express their invariants.

`pcc_ipv4_arp` rejects a missing policy or a valid version 1 policy. For
other protocols, explicitly select `PCC_CONTRACT=basic` when building the
image. Additional restrictions can use either certificate version because
they never override a rejection by the boot filter.

## Native objects

`python3 src/tools/packers/pcc.py --native my.filter my.pcc.ko` emits a
closed ELF64 ET_REL layout. The [checker](../../module/pcc_native.c)
derives the number of blocks from file size, verifies every header byte and
checks the certificate in `.pcc` using the same rules as the interpreter.
It then checks the copy of `.text` that will execute. No symbols, callbacks,
relocations, data sections or alternate entry points are permitted.

The System V AMD64 entry takes a frame pointer in RDI and length in RSI.
Each 16-byte block must match its proven instruction, including the branch
displacement, operands and padding. Byte comparisons have an LFENCE before
the load. Branches target block boundaries. A verdict sets EAX to zero or
one and returns. There are no stores or calls. Only after verification
does the loader map the physical page read-only and executable in the
module arena. Published pages and their module slots remain pinned.

The kernel reserves one 4 KiB frame for a native boot filter and four
more if sealed loading is requested. Before SMP starts it splits large
direct mappings as necessary and removes those frames from the physical
direct map. The allocator refuses to free them or pin them for DMA.
The loader uses an RW/NX staging mapping and waits for invalidation on
the other CPUs before mapping those bytes RX. Both transitions check
the page tables, including the absence of the direct alias. The general
mapping API cannot create a new alias or unmap a reserved code page.
A failed proof returns the frame to the staging pool.

## Sealed module loading

The optional `pcc_seal` flag requires a boot filter. Once trusted boot
drivers have initialized and before userspace starts, the kernel closes
the general ELF load path and blocks unloads. Root can use `kldload` to
add at most four verified native filters. The ordinary UID check still
applies. For example, on a sealed guest with the object installed, run
`kldload /boot/modules/my.pcc.ko` as root. The live console runs as UID
1000. `make check-pcc-seal` uses a disposable init to exercise this path
over both native and interpreted boot filters. It checks the accepted and
dropped frame counts before and after each load, keeps the normal console
account and doas policy intact, and verifies rejection of a weaker proof
when the IPv4 and ARP contract is required.

Each receive decision snapshots the published layer count. A frame passes
only when the boot filter and every additional filter accept. No late load
can loosen an earlier decision. A drop-all restriction can cut off network
access until reboot. The maximum chain costs 640 logical blocks per frame.

## Trust boundary

The basic proof covers read bounds, termination and the restricted native
translation. A program that accepts everything can satisfy those properties
but fails the IPv4 and ARP contract. Neither version guarantees availability.
The boot configuration, policy selection, kernel, DMA devices, native
boot drivers and their buffer contracts remain trusted. Page-table and
allocator checks do not isolate devices that can write physical RAM directly.
There is no policy authentication, guarantee against microarchitectural
side channels or generic verification of arbitrary C driver binaries.
