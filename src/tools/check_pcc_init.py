"""Exercise executable notes at the bootstrap boundary in isolated guests."""
import os
from pathlib import Path
import shlex
import struct
import sys
import tempfile

from check_pcc_net import guest, wait_for
from packers.pcc import assemble_syscalls
from pcc_guest import BUILD, package, prepare, run

PORT = Path("src/user/thirdparty/musl/fossa64")


def replace_once(path, old, new):
    data = path.read_bytes()
    if data.count(old) != 1 or len(old) != len(new):
        raise RuntimeError(f"ambiguous test fixture {path}")
    path.write_bytes(data.replace(old, new))


def check(qemu, cpu, firmware, cc, work):
    policy = work / "init.psc"
    proof = assemble_syscalls((PORT / "check_pcc.filter").read_text())
    policy.write_bytes(proof)
    note = [f'-DPCC_POLICY="{policy}"', "src/user/pcc/note.S"]
    init = work / "probe.elf"
    rtld = work / "ld-fossa64.so.1"
    compiler = BUILD / "musl/sysroot/bin/musl-gcc"
    flags = ["-O2", "-Isrc/include", "-Wl,--build-id=none"]

    def boot(name, valid, loader=None):
        root = work / name
        iso = prepare(root, init, rtld=loader)
        image = root / "test.iso"
        package(iso, image)
        log = root / "serial.log"
        with guest(qemu, cpu, firmware, image, log) as (vm, _):
            if valid:
                wait_for(vm, log, b"PSC_INIT_PASS")
                wait_for(vm, log, b"/sbin/init exited with status 0")
            else:
                wait_for(vm, log, b"/sbin/init missing or failed to load")
                if b"PSC_INIT_PASS" in log.read_bytes():
                    raise RuntimeError("an invalid image ran")
        print(f"PSC init {name}: {'enforced before main' if valid else 'load rejected'}")

    run(compiler, *flags, PORT / "check_pcc_elf.c", *note, "-o", init)
    boot("valid", True)
    replace_once(init, proof, proof[:9] + b"\0" + proof[10:])
    boot("zero-rank", False)
    run(compiler, *flags, PORT / "check_pcc_elf.c", *note, *note[-1:], "-o", init)
    boot("duplicate", False)

    # Older executables carry a longer owner and different note padding.
    # Link the two records independently so the kernel sees both layouts.
    legacy = work / "legacy.S"
    legacy.write_text(Path(note[1]).read_text().replace(
        ".asciz OS_PCC_NOTE_NAME", ".asciz OS_PCC_LEGACY_NOTE_NAME"))
    run(compiler, *flags, PORT / "check_pcc_elf.c", note[0], legacy, "-o", init)
    if b"OpenSillicon\0" not in init.read_bytes():
        raise RuntimeError("legacy PSC owner missing from test fixture")
    boot("legacy", True)
    run(compiler, *flags, PORT / "check_pcc_elf.c", *note, legacy, "-o", init)
    boot("mixed-owners", False)

    # Keep main unchanged across the two loader tests. Only the note type
    # changes, so rejecting the first loader cannot be a general link failure.
    run(compiler, *flags, PORT / "check_pcc_elf.c", *note, "-o", init)
    run(cc, *shlex.split(os.environ["LIBC_CFLAGS"]), "-fvisibility=hidden",
        "-nostdlib", "-pie", "-Wl,--no-dynamic-linker,-z,defs,-z,noexecstack,--build-id=none",
        "src/user/rtld/start.S", "src/user/rtld/rtld.c", PORT / "overlay/raw.s",
        *note, "-o", rtld)
    boot("policy-on-rtld", False, rtld)
    owner = b"Fossa64\0"
    replace_once(rtld, struct.pack("<I", 0x505343) + owner, bytes(4) + owner)
    boot("unrelated-rtld-note", True, rtld)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(*sys.argv[1:], Path(work))
