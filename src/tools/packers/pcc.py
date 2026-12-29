"""Assemble an Ethernet filter and supply a checkable proof for each PC."""
import argparse
from pathlib import Path
import struct


def assemble(source):
    labels, code = {}, []
    for line, raw in enumerate(source.splitlines(), 1):
        words = raw.partition("#")[0].split()
        if not words:
            continue
        if words[0].endswith(":"):
            name = words.pop(0)[:-1]
            if not name.isidentifier() or name in labels:
                raise ValueError(f"line {line}: invalid or duplicate label")
            labels[name] = len(code)
        if words:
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
            case _:
                raise ValueError(f"pc {pc}: invalid instruction")
        target = labels.get(label, n)
        if target >= n or pc + 1 >= n:
            raise ValueError(f"pc {pc}: missing branch destination")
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
    for pc in reversed(order):
        op, _, arg, _ = records[pc]
        if op == 3 and arg >= minimum[pc]:
            raise ValueError(f"pc {pc}: unproved read at offset {arg}")
        for dst, bound in edges[pc]:
            minimum[dst] = min(minimum[dst], max(minimum[pc], bound))
    return b"PCC\x01" + b"".join(
        struct.pack("<BBHBBH", *record, rank[pc], minimum[pc])
        for pc, record in enumerate(records)
    )


def native_object(proof):
    """Produce the fixed-layout x86-64 ET_REL accepted by the PCC loader."""
    text = bytearray()
    for pc, (op, value, arg, target, _, _) in enumerate(
            struct.iter_unpack("<BBHBBH", proof[4:])):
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
    parser.add_argument("--native", action="store_true", help="emit an x86-64 PCC object")
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        proof = assemble(args.source.read_text())
        args.output.write_bytes(native_object(proof) if args.native else proof)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
