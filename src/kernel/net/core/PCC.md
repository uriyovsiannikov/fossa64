# Proof-carrying Ethernet filters

The optional PCC live images load a mandatory filter before SMP and driver
startup. The boot CPU copies and checks the program before publishing it.
A missing or rejected filter halts boot. Ordinary images without a filter
or PCC options keep the existing receive path.

| Target | Boot mode | Late module policy |
| --- | --- | --- |
| `make run-live` | No filter | Normal |
| `make run-pcc` | `pcc=required`, bytecode interpreter | Normal |
| `make run-pcc-native` | `pcc=native pcc_seal`, verified x86-64 | Additional restrictions only |

## Try it

Use Python 3.10 or later for the assembler.

```sh
make check-pcc
make check-pcc-boot
make check-pcc-net
make check-pcc-native
make check-pcc-native-boot
make check-pcc-native-net
make check-pcc-seal
make run-pcc
make pcc-iso PCC_SOURCE=path/to/my.filter
make pcc-native-iso PCC_SOURCE=path/to/my.filter
```

The boot tests corrupt temporary copies of the images. The network tests
use a private socket pair to send frames through QEMU's e1000. The native
host test requires x86-64 Linux with 4 KiB pages and permission to change
a private mapping from writable to executable.

The output under `src/build/` is `rx.pcc` and `opensillicon-pcc.iso` for
the interpreter, or `rx.pcc.ko` and `opensillicon-pcc-native.iso` for native
execution. For a custom Limine entry use one `module_string: net/pcc` and
the corresponding boot mode above. The selected engine never falls back
to the other format. The native module appears as `pcc-rx` in `kldstat`.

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

The header is ASCII `PCC` followed by version byte 1. Each of 1–128 records
contains opcode (u8), V (u8), N or K (u16), destination (u8), rank (u8)
and minimum frame length (u16). Integers are little-endian. Unused operands
must be zero. Every instruction carries its own rank and length claim.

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

## Sealed module loading

The optional `pcc_seal` flag requires a boot filter. Once trusted boot
drivers have initialized and before userspace starts, the kernel closes
the general ELF load path and blocks unloads. Root can use `kldload` to
add at most four verified native filters. The ordinary UID check still
applies. For example, on a sealed guest with the object installed, run
`kldload /boot/modules/my.pcc.ko` as root. The live console runs as UID
1000. `make check-pcc-seal` uses a disposable init to exercise this path
without changing the normal console account or doas policy.

Each receive decision snapshots the published layer count. A frame passes
only when the boot filter and every additional filter accept. No late load
can loosen an earlier decision. A drop-all restriction can cut off network
access until reboot. The maximum chain costs 640 logical blocks per frame.

## Trust boundary

The proof covers read bounds, termination and the restricted native
translation. A program that accepts everything can satisfy those properties.
The boot configuration, policy selection, kernel, physical direct map, DMA
devices, native boot drivers and their buffer contracts remain trusted.
There is no policy authentication, guarantee against microarchitectural
side channels or generic verification of arbitrary C driver binaries.
