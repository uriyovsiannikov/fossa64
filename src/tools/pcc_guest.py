"""Build disposable live filesystems for PCC integration tests."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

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
    runtime = [rtld or BUILD / "ld-opensillicon.so.1", BUILD / "musl/sysroot/lib/libc.so.1",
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
