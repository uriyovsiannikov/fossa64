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


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        args.output.write_bytes(assemble(args.source.read_text()))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
