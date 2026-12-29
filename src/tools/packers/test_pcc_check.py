"""Black-box checks of the offline verifier with both proof producers."""
from pathlib import Path
import subprocess
import sys
import tempfile

from pcc import assemble, assemble_syscalls, native_object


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
    expect(1, "Ethernet proof", "--rx", files)
    expect(1, "invalid PSC", "--syscalls", net, emit("mandatory", b"PSC" + assemble("drop")[3:]))
    print("PCC checker: domains, contracts, rejected objects and PSC intersections passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(sys.argv[1], Path(work))
