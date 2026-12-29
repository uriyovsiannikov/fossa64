"""Black-box checks of the offline verifier with both proof producers."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from packers.pcc import assemble, assemble_syscalls, native_object


def note(policy, owner=b"Fossa64\0"):
    return (struct.pack("<III", len(owner), len(policy), 0x505343) +
            owner + bytes(-len(owner) % 4) + policy + bytes(-len(policy) % 4))


def executable(notes):
    # A minimal, non-executed ET_EXEC. Headers and entry point are in one
    # RX segment, followed by the PT_NOTE payload. No section table needed.
    address, offset = 0x400000, 180
    size = offset + len(notes)
    header = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01", 2, 62, 1,
                         address + 176, 64, 0, 0, 64, 56, 2, 0, 0, 0)
    load = struct.pack("<II6Q", 1, 5, 0, address, 0, size, size, 4096)
    info = struct.pack("<II6Q", 4, 4, offset, address + offset, 0, len(notes), len(notes), 4)
    return header + load + info + b"\xcc" * 4 + notes


def check(checker, work):
    def expect(code, message, *args):
        p = subprocess.run([checker, *args], capture_output=True, text=True)
        if p.returncode != code or message not in (p.stderr if code else p.stdout):
            raise AssertionError(f"{args}: status {p.returncode}, {p.stdout!r} {p.stderr!r}")

    def emit(name, data):
        path = work / name
        path.write_bytes(data)
        return path

    source = Path("src/kernel/net/core/ethernet.filter").read_text()
    strong = assemble(source, ipv4_arp=True)
    for mode, encode, engine in [("--rx", bytes, "vm"), ("--native", native_object, "x86_64")]:
        basic = emit("basic", encode(assemble(source)))
        required = emit("required", encode(strong))
        expect(0, f"engine={engine} contract=basic", mode, basic)
        expect(0, f"engine={engine} contract=ipv4-arp", mode, "--ipv4-arp", required)
        expect(1, "IPv4/ARP proof required", mode, "--ipv4-arp", basic)
        expect(1, "invalid PSC", "--syscalls", required)
        bad = bytearray(required.read_bytes())
        bad[-len(strong) + 9] = 0
        expect(1, "proof", mode, emit("bad-rank", bad))
    wrong = bytearray(native_object(strong))
    wrong[352] ^= 1
    expect(1, "code mismatch", "--native", emit("text", wrong))
    expect(1, "ELF layout", "--native", emit("wrong-domain", strong))
    expect(1, "1..4096", "--rx", emit("empty", b""))
    expect(1, "1..4096", "--rx", emit("large", bytes(4097)))
    expect(2, "usage", "--rx", "--typo", "file")

    def policy(name):
        return emit(name, assemble_syscalls(Path(f"src/user/pcc/{name}.filter").read_text()))

    net, files = policy("netcalls"), policy("readopen")
    for args in ((net, files), (files, net), (net, files, files)):
        expect(0, "ICMP_ECHO", "--syscalls", *args)
        expect(0, "guards=1", "--syscalls", *args)
        expect(0, "OPENAT[106] arg2 & 0x643 = 0x0", "--syscalls", *args)
    deny = emit("deny", assemble_syscalls("short 1 d\nsyscall openat d\naccept\nd: drop"))
    expect(0, "guards=0 blocked=OPENAT", "--syscalls", files, deny)
    expect(0, "guards=0 blocked=OPENAT", "--requires", files, "--syscalls", deny)
    expect(0, "guards=1", "--requires", files, "--syscalls", files, net)
    expect(1, "candidate permits OPENAT[106](0x0, 0x0, 0x643, 0x0, 0x0, 0x0)",
           "--requires", files, "--syscalls", net)
    expect(1, "candidate permits OPENAT[106](0x0, 0x0, 0x0,", "--requires", deny,
           "--syscalls", files)
    expect(1, "invalid required policy", "--requires", required, "--syscalls", files)
    reader = policy("reader").read_bytes()
    current = note(reader)
    image = emit("reader.elf", executable(current))
    expect(0, "guards=1", "--elf", image)
    expect(0, "guards=1", "--requires", files, "--elf", image)
    expect(0, "guards=1", "--requires", net, "--elf", image)
    expect(1, "candidate permits OPENAT", "--requires", deny, "--elf", image)
    plain = emit("plain", executable(b""))
    expect(1, "missing executable policy", "--elf", plain)
    expect(0, "guards=1", "--launch", files, plain)
    expect(0, "guards=1", "--requires", files, "--launch", net, image)
    expect(1, "missing executable policy", "--requires", files, "--launch", files, plain)
    expect(1, "candidate permits OPENAT", "--requires", deny, "--launch", deny, image)
    expect(1, "invalid launch policy", "--launch", required, image)
    expect(1, "launcher denies EXECVE", "--launch", policy("reader"), image)
    expect(1, "invalid executable", "--launch", files, required)
    expect(2, "usage", "--launch", files)

    # A default-allow note preserves all sixteen guards on unassigned slots.
    # Its OPENAT guard fits only if the launcher has at least one free slot.
    guarded = emit("guarded.elf", executable(note(files.read_bytes())))
    for count, code, message in ((15, 0, "guards=16"), (16, 1, "combined guard limit")):
        source = "short 49 drop\n" + "".join(f"eq 0 {200+i} g\n" for i in range(count))
        source += "accept\ng: require 0 1 0 drop\naccept\ndrop: drop"
        launcher = emit("guarded.psc", assemble_syscalls(source))
        expect(code, message, "--launch", launcher, guarded)
    for bad in (current + current, current[:-1], note(strong), note(reader, b"fossa64\0"),
                note(reader, b"Fossa64"), note(reader, b"Fossa64\0more\0")):
        expect(1, "invalid executable", "--elf", emit("bad-note", executable(bad)))
    expect(1, "Ethernet proof", "--rx", files)
    expect(1, "invalid PSC", "--syscalls", net, emit("mandatory", b"PSC" + assemble("drop")[3:]))
    print("PCC checker: domains, contracts, rejected objects and PSC intersections passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(sys.argv[1], Path(work))
