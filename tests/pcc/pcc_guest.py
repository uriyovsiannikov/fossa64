"""Build disposable PCC images and drive QEMU guests on a private link."""
from contextlib import contextmanager
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import time

BUILD = Path("src/build")


def run(*args, **kwargs):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, **kwargs)


def prepare(work, init, *, modules=(), files=(), extra_options="", rtld=None):
    iso = work / "iso"
    boot = iso / "boot"
    boot.mkdir(parents=True)
    (iso / "EFI/BOOT").mkdir(parents=True)
    shutil.copyfile("src/limine/BOOTX64.EFI", iso / "EFI/BOOT/BOOTX64.EFI")
    shutil.copyfile("src/limine/limine-uefi-cd.bin", boot / "limine-uefi-cd.bin")
    for name in ("kernel.elf", "initramfs.cpio"):
        shutil.copyfile(BUILD / name, boot / name)
    (iso / "limine.conf").write_text("""timeout: 0
/PCC integration test
    protocol: limine
    path: boot():/boot/kernel.elf
    module_path: boot():/boot/initramfs.cpio
    module_string: initramfs
    module_path: boot():/boot/root.img
    module_string: live-root
    resolution: 1024x768x32
""" + extra_options)
    modules = [BUILD / "modules/e1000.ko", *modules]
    root = boot / "root.img"
    runtime = [rtld or BUILD / "ld-fossa64.so.1", BUILD / "musl/sysroot/lib/libc.so.1",
               BUILD / "rescue-sh.elf"]
    shell = BUILD / "shell.elf"
    run(sys.executable, "src/tools/packers/mksilliconfs.py", root, "--inodes", "1024",
        "--reserve-mib", "32", "--size-from", init, shell, *runtime, *modules,
        *(path for _, path in files))
    run(BUILD / "populate_root", root, init, shell, "--runtime", *runtime,
        *(arg for mod in modules for arg in ("--module", mod)),
        *(arg for pair in files for arg in pair))
    return iso


def package(iso, image):
    run(os.environ.get("XORRISO", "xorriso"), "-as", "mkisofs", "-R", "-r", "-J",
        "--efi-boot", "boot/limine-uefi-cd.bin", "-efi-boot-part", "--efi-boot-image",
        "--protective-msdos-label", iso, "-o", image)


def wait_for(vm, log, pattern, start=0, timeout=60):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = log.read_bytes() if log.exists() else b""
        match = re.search(pattern, data[start:])
        if match:
            return match
        if vm.poll() is not None or b"KERNEL PANIC" in data or b"PCC_FAIL" in data:
            break
        time.sleep(0.1)
    raise RuntimeError(f"missing {pattern!r} in {data[-1000:]!r}")


def command(vm, log, line, expected):
    offset = log.stat().st_size
    for char in line + "\n":
        key = {" ": "spc", "-": "minus", "\n": "ret", "/": "slash", ".": "dot"}.get(char, char)
        vm.stdin.write(f"sendkey {key} 10\n".encode())
        vm.stdin.flush()
        time.sleep(0.06)
    return wait_for(vm, log, expected, offset, 15)


@contextmanager
def guest(qemu, cpu, firmware, image, log, *, devices=(), cpus=2):
    host, nic = socket.socketpair()
    with host, nic:
        cmd = [qemu, "-machine", "q35", "-cpu", cpu, "-m", "1024M", "-smp", str(cpus),
               "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
               "-cdrom", image, "-display", "none", "-monitor", "stdio",
               "-netdev", f"socket,id=n,fd={nic.fileno()}",
               "-device", "e1000,netdev=n", "-serial", f"file:{log}", "-no-reboot", *devices]
        with subprocess.Popen(cmd, pass_fds=(nic.fileno(),), stdin=subprocess.PIPE,
                              stdout=subprocess.DEVNULL) as vm:
            try:
                nic.close()
                host.settimeout(3)
                yield vm, host
            finally:
                vm.terminate()
                try:
                    vm.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    vm.kill()


def send_frames(host, types):
    # The isolated socket is the only sender on this virtual wire.
    for ethertype in types:
        frame = struct.pack("!6s6sH46x", b"\xff" * 6, b"\x02\0\0\0\0\x01", ethertype)
        host.sendall(struct.pack("!I", len(frame)) + frame)
