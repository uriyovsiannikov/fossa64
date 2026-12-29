"""Exercise late module policy through the actual syscall and driver paths."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

from check_pcc_net import guest, send_frames, wait_for
from packers.pcc import assemble, native_object


def run(*args, **kwargs):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, **kwargs)


def build(work, init):
    build = Path("src/build")
    iso = work / "iso"
    boot = iso / "boot"
    boot.mkdir(parents=True)
    (iso / "EFI/BOOT").mkdir(parents=True)
    shutil.copyfile("src/limine/BOOTX64.EFI", iso / "EFI/BOOT/BOOTX64.EFI")
    shutil.copyfile("src/limine/limine-uefi-cd.bin", boot / "limine-uefi-cd.bin")
    for name in ("kernel.elf", "initramfs.cpio"):
        shutil.copyfile(build / name, boot / name)
    program = assemble(Path("src/kernel/net/core/ethernet.filter").read_text(), ipv4_arp=True)
    base = native_object(program)
    (iso / "limine.conf").write_text("""timeout: 0
/PCC seal test
    protocol: limine
    path: boot():/boot/kernel.elf
    module_path: boot():/boot/initramfs.cpio
    module_string: initramfs
    module_path: boot():/boot/root.img
    module_string: live-root
    module_path: boot():/boot/base.ko
    module_string: net/pcc
    cmdline: pcc=native pcc_seal pcc_ipv4_arp
    resolution: 1024x768x32
""")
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
    modules = [build / "modules/e1000.ko", *sorted(work.glob("*.ko"))]
    root = boot / "root.img"
    run(sys.executable, "src/tools/packers/mksilliconfs.py", root, "--inodes", "1024",
        "--reserve-mib", "32", "--size-from", init, *modules)
    run(build / "populate_root", root, init, build / "shell.elf", "--runtime",
        build / "ld-opensillicon.so.1", build / "musl/sysroot/lib/libc.so.1",
        build / "rescue-sh.elf", *(arg for mod in modules for arg in ("--module", mod)))
    return iso, base


def package(iso, image, policy):
    (iso / "boot/base.ko").write_bytes(policy)
    run(os.environ.get("XORRISO", "xorriso"), "-as", "mkisofs", "-R", "-r", "-J",
        "--efi-boot", "boot/limine-uefi-cd.bin", "-efi-boot-part", "--efi-boot-image",
        "--protective-msdos-label", iso, "-o", image)


if __name__ == "__main__":
    _, qemu, cpu, firmware, probe = sys.argv
    with tempfile.TemporaryDirectory() as path:
        root = Path(path)
        iso, policy = build(root, probe)
        # A completely valid v1 object must not satisfy the required v2 policy.
        downgrade = root / "downgrade.iso"
        package(iso, downgrade, native_object(assemble("accept")))
        log = root / "downgrade.log"
        with guest(qemu, cpu, firmware, downgrade, log) as (vm, _):
            wait_for(vm, log, b"pcc: native RX module rejected: invalid proof")
        print("PCC seal: rejected a valid basic proof for a stronger contract")
        image = root / "test.iso"
        package(iso, image, policy)
        log = root / "serial.log"
        with guest(qemu, cpu, firmware, image, log) as (vm, host):
            for stage in range(5):
                wait_for(vm, log, f"PCC_STAGE_{stage}".encode())
                send_frames(host, (0x0800, 0x0806, 0x86DD))
            wait_for(vm, log, b"PCC_SEAL_PASS")
            wait_for(vm, log, b"/sbin/init exited with status 0")
            print("PCC seal: credentials, rollback, module pinning and five RX stages passed")
