# Proof-carrying Ethernet filters

The optional PCC live image loads one filter before SMP and driver startup.
The boot CPU copies its instructions into private kernel storage and checks
each proof obligation there. The kernel never executes bytes from the boot
module as native code. An invalid filter halts boot. The PCC image also sets
`pcc=required` so a missing filter halts boot. Ordinary images without a
`net/pcc` module or this option keep the existing receive path.

## Try it

Use Python 3.10 or later for the assembler.

```sh
make check-pcc
make check-pcc-boot
make run-pcc
make pcc-iso PCC_SOURCE=path/to/my.filter
```

The boot test starts three QEMU guests. It corrupts a temporary copy of the
image for the two rejection tests. The build writes the assembled module to
`src/build/rx.pcc` and the live image to `src/build/opensillicon-pcc.iso`.
For a custom Limine entry, set `module_string: net/pcc` for the filter
and include `pcc=required` in the kernel command line.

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

The proof covers read bounds and termination only. A program that accepts
everything can satisfy both. The boot configuration, policy selection,
kernel, native drivers and their buffer contracts remain trusted. There is
no authentication of the policy and no verification of native ELF modules.
