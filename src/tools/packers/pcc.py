"""Assemble a proof-carrying Ethernet or syscall filter."""
import argparse
from pathlib import Path
import re
import struct


def types_after_test(offset, value):
    """Possible outer EtherTypes on the equal and unequal branches.

    Bits 0..5 denote (08, other) crossed with (00, 06, other).
    Comparing a single value from 'other' does not exclude that class
    on the false branch.
    """
    if offset == 12:
        return (0x07, 0x38) if value == 8 else (0x38, 0x3f)
    if offset == 13:
        if value == 0:
            return 0x09, 0x36
        if value == 6:
            return 0x12, 0x2d
        return 0x24, 0x3f
    return 0x3f, 0x3f


def lower_requirement(words):
    """Split a 64-bit masked equality into clear/set tests on input bytes."""
    if len(words) != 5:
        raise ValueError("expected require ARG MASK VALUE drop_label")
    arg, mask, value = (int(s, 0) for s in words[1:4])
    if not 0 <= arg < 6 or not 0 < mask < 1 << 64 or value < 0 or value & ~mask:
        raise ValueError("invalid argument index, mask or required value")
    for byte in range(8):
        for op, bits in [(4, mask & ~value), (5, value)]:
            selected = (bits >> (byte * 8)) & 255
            if selected:
                yield [op, 1 + 8 * arg + byte, selected, words[4]]


def assemble(source, ipv4_arp=False):
    return _assemble(source, ipv4_arp, False)


def _assemble(source, ipv4_arp, syscalls):
    labels, code = {}, []
    arguments = False
    for line, raw in enumerate(source.splitlines(), 1):
        words = raw.partition("#")[0].split()
        if not words:
            continue
        if words[0].endswith(":"):
            name = words.pop(0)[:-1]
            if not name.isidentifier() or name in labels:
                raise ValueError(f"line {line}: invalid or duplicate label")
            labels[name] = len(code)
        if syscalls and words[:1] == ["require"]:
            code.extend(lower_requirement(words))
            arguments = True
        elif words:
            code.append(words)
    n = len(code)
    if not 1 <= n <= 128:
        raise ValueError("expected 1..128 instructions")

    records, edges = [], []
    for pc, words in enumerate(code):
        match words:
            case ["drop"] | ["accept"]:
                records.append((int(words[0] == "accept"), 0, 0, 0))
                edges.append([])
                continue
            case ["short", length, label]:
                op, value, arg = 2, 0, int(length, 0)
            case ["eq", offset, byte, label]:
                op, value, arg = 3, int(byte, 0), int(offset, 0)
                if arguments and arg != 0:
                    raise ValueError(f"pc {pc}: use require to test arguments")
            case [4 | 5 as op, arg, value, label]:
                pass
            case _:
                raise ValueError(f"pc {pc}: invalid instruction")
        target = labels.get(label, n)
        if target >= n or pc + 1 >= n:
            raise ValueError(f"pc {pc}: missing branch destination")
        if op in (4, 5) and code[target] != ["drop"]:
            raise ValueError(f"pc {pc}: requirement must target drop")
        if not 0 <= value <= 255 or not 0 <= arg <= 65535:
            raise ValueError(f"pc {pc}: operand out of range")
        records.append((op, value, arg, target))
        edges.append([(target, 0), (pc + 1, arg if op == 2 else 0)])

    # Longest path to a verdict. Reverse postorder then visits all
    # predecessors before joining their length guarantees.
    rank, order = {}, []

    def visit(pc):
        if pc in rank:
            if not rank[pc]:
                raise ValueError(f"pc {pc}: cycle")
            return rank[pc]
        rank[pc] = 0
        rank[pc] = 1 + max((visit(dst) for dst, _ in edges[pc]), default=0)
        order.append(pc)
        return rank[pc]

    visit(0)
    if len(order) != n:
        raise ValueError("unreachable instruction")
    minimum = [0] + [65535] * (n - 1)
    types = [0x3f] + [0] * (n - 1)
    for pc in reversed(order):
        op, value, arg, _ = records[pc]
        if op >= 3 and arg >= minimum[pc]:
            raise ValueError(f"pc {pc}: unproved read at offset {arg}")
        if ipv4_arp and op == 1 and (minimum[pc] < 14 or types[pc] & ~3):
            raise ValueError(f"pc {pc}: accept not proved to be IPv4 or ARP")
        allowed = types_after_test(arg, value) if op == 3 else (0x3f, 0x3f)
        for (dst, bound), mask in zip(edges[pc], allowed):
            minimum[dst] = min(minimum[dst], max(minimum[pc], bound))
            types[dst] |= types[pc] & mask
    magic = b"PSC" if syscalls else b"PCC"
    proof = bytearray(magic + bytes([2 if arguments or ipv4_arp else 1]))
    for pc, record in enumerate(records):
        proof.extend(struct.pack("<BBHBBH", *record, rank[pc], minimum[pc]))
        if ipv4_arp:
            proof.append(types[pc])
    return bytes(proof)


def assemble_syscalls(source):
    registry = Path(__file__).resolve().parents[2] / "include/abi/syscall_list.h"
    ids = {name: int(number) for name, number in
           re.findall(r"OS_SYSCALL\(SYSCALL_(\w+),\s*(\d+)\)", registry.read_text())}
    lines = []
    for line in source.splitlines():
        words = line.partition("#")[0].split()
        pos = 1 if words and words[0].endswith(":") else 0
        if words[pos:pos + 1] == ["syscall"]:
            if len(words) != pos + 3 or words[pos + 1].upper() not in ids:
                raise ValueError(f"invalid syscall comparison: {line}")
            words[pos:pos + 2] = ["eq", "0", str(ids[words[pos + 1].upper()])]
        lines.append(" ".join(words))
    proof = _assemble("\n".join(lines), False, True)
    code = list(struct.iter_unpack("<BBHBBH", proof[4:]))
    mandatory = {ids[name]: name for name in ("EXIT", "EXIT_GROUP", "SIGRETURN")}
    size = 49 if proof[3] == 2 else 1
    guards = 0
    for number in range(256):
        pc = 0
        clear, required = [0] * 6, [0] * 6
        while True:
            op, value, arg, target, _, _ = code[pc]
            if op == 0:
                if number in mandatory:
                    raise ValueError(f"policy denies mandatory syscall {mandatory[number]}")
                break
            if op == 1:
                if not any(a & b for a, b in zip(clear, required)):
                    guards += sum(bool(a | b) for a, b in zip(clear, required))
                break
            if op in (4, 5):
                if number in mandatory:
                    raise ValueError(f"policy guards mandatory syscall {mandatory[number]}")
                index, byte = divmod(arg - 1, 8)
                bits = clear if op == 4 else required
                bits[index] |= value << (8 * byte)
                pc += 1
                continue
            take = size < arg if op == 2 else number == value
            pc = target if take else pc + 1
    if guards > 16:
        raise ValueError("policy requires more than 16 syscall argument guards")
    return proof


def native_object(proof):
    """Produce the fixed-layout x86-64 ET_REL accepted by the PCC loader."""
    if proof[:4] not in (b"PCC\x01", b"PCC\x02"):
        raise ValueError("native objects require an Ethernet program")
    text = bytearray()
    layout = "<BBHBBHx" if proof[3] == 2 else "<BBHBBH"
    for pc, (op, value, arg, target, _, _) in enumerate(struct.iter_unpack(layout, proof[4:])):
        # A logical instruction occupies one 16-byte basic block. Branches
        # end at the next block boundary, including on backward edges.
        displacement = (target - pc - 1) * 16
        if op in (0, 1):
            block = struct.pack("<BI", 0xB8, op) + b"\xc3" + b"\xcc" * 10
        elif op == 2:
            # nop x3; cmp rsi, imm32; jb target
            block = b"\x90\x90\x90\x48\x81\xfe" + struct.pack("<I", arg)
            block += b"\x0f\x82" + struct.pack("<i", displacement)
        elif op == 3:
            # lfence; cmp byte ptr [rdi + disp32], imm8; je target
            block = b"\x0f\xae\xe8\x80\xbf" + struct.pack("<IB", arg, value)
            block += b"\x0f\x84" + struct.pack("<i", displacement)
        else:
            raise ValueError(f"pc {pc}: unsupported native opcode")
        text.extend(block)

    names = b"\0.shstrtab\0.text\0.pcc\0"
    ident = b"\x7fELF\x02\x01\x01"
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 1, 62, 1, 0, 0, 64,
                         0, 64, 0, 0, 64, 4, 1)

    def section(name, kind, flags, offset, size, alignment):
        return struct.pack("<IIQQQQIIQQ", names.index(name), kind, flags, 0,
                           offset, size, 0, 0, alignment, 0)

    return b"".join([
        header, bytes(64),
        section(b".shstrtab", 3, 0, 320, len(names), 1),
        section(b".text", 1, 6, 352, len(text), 16),
        section(b".pcc", 1, 0, 352 + len(text), len(proof), 1),
        names.ljust(32, b"\0"), text, proof,
    ])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--syscalls", action="store_true",
                        help="emit a PSC syscall filter (v2 when require is used)")
    parser.add_argument("--native", action="store_true", help="emit an x86-64 PCC object")
    parser.add_argument("--ipv4-arp", action="store_true",
                        help="also prove that accept implies an IPv4 or ARP EtherType")
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.syscalls and (args.native or args.ipv4_arp):
        parser.error("--syscalls cannot be combined with Ethernet options")
    try:
        source = args.source.read_text()
        proof = assemble_syscalls(source) if args.syscalls else assemble(source, args.ipv4_arp)
        args.output.write_bytes(native_object(proof) if args.native else proof)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
