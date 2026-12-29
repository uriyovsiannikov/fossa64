"""Exercise late module policy through the actual syscall and driver paths."""
from pathlib import Path
import os
import sys
import tempfile

from check_pcc_net import guest, send_frames, wait_for
from packers.pcc import assemble, native_object
from pcc_guest import package, prepare, run


def build(work, init, native):
    program = assemble(Path("src/kernel/net/core/ethernet.filter").read_text(), ipv4_arp=True)
    base = native_object(program)
    # Include a plain, otherwise loadable kernel module as a negative control.
    run(os.environ.get("CC", "gcc"), "-ffreestanding", "-fno-stack-protector",
        "-fno-pie", "-fno-asynchronous-unwind-tables", "-mno-red-zone", "-mcmodel=kernel",
        "-x", "c", "-c", "-", "-o", work / "ordinary.ko",
        input=b"int module_init(void) { return 0; }\n")
    for name, source in [
        ("ipv4", "short 14 deny\neq 13 0 pass\ndeny: drop\npass: accept"),
        ("allow", "accept"), ("deny", "drop"), ("last", "accept"), ("overflow", "accept"),
    ]:
        (work / (name + ".ko")).write_bytes(native_object(assemble(source)))
    for name, index in [("badtext", 352), ("badproof", len(base) - len(program) + 9)]:
        changed = bytearray(base)
        changed[index] = 0
        (work / (name + ".ko")).write_bytes(changed)
    (work / "oversize.ko").write_bytes(bytes(4097))
    mode = "native" if native else "required"
    iso = prepare(work, init, modules=sorted(work.glob("*.ko")), extra_options=f"""
    module_path: boot():/boot/base
    module_string: net/pcc
    cmdline: pcc={mode} pcc_seal pcc_ipv4_arp
""")
    return iso, base if native else program


def check(qemu, cpu, firmware, probe, native):
    engine = "x86_64" if native else "vm"
    with tempfile.TemporaryDirectory() as path:
        root = Path(path)
        iso, policy = build(root, probe, native)
        # A valid v1 program must not satisfy the required v2 policy.
        downgrade = root / "downgrade.iso"
        basic = assemble("accept")
        (iso / "boot/base").write_bytes(native_object(basic) if native else basic)
        package(iso, downgrade)
        log = root / "downgrade.log"
        with guest(qemu, cpu, firmware, downgrade, log) as (vm, _):
            wait_for(vm, log, b"pcc: native RX module rejected: invalid proof" if native
                     else b"pcc: missing or invalid RX proof, halting")
        print(f"PCC seal {engine}: rejected a valid basic proof for a stronger contract")
        image = root / "test.iso"
        (iso / "boot/base").write_bytes(policy)
        package(iso, image)
        log = root / "serial.log"
        with guest(qemu, cpu, firmware, image, log) as (vm, host):
            for stage in range(5):
                wait_for(vm, log, f"PCC_STAGE_{stage}".encode())
                send_frames(host, (0x0800, 0x0806, 0x86DD))
            wait_for(vm, log, b"PCC_SEAL_PASS")
            wait_for(vm, log, b"/sbin/init exited with status 0")
            print(f"PCC seal {engine}: credentials, rollback, module pinning and five RX stages passed")


if __name__ == "__main__":
    for native in (True, False):
        check(*sys.argv[1:], native=native)
