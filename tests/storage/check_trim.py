"""Boot disposable disks and check the effect of DSM deallocation on free space."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

qemu, firmware, build = sys.argv[1:]
build = Path(build)


def run(*args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def check(work, device):
    image = work / "disk.img"
    log = work / (device + ".log")
    run(sys.executable, "src/tools/packers/mksilliconfs.py", image,
        "--blocks", "8192", "--inodes", "1024")
    run(build / "populate_root", image, work / "probe", build / "shell.elf")
    # The penultimate block is free, followed by the reserved mirror.
    with image.open("r+b") as f:
        f.seek(4096 + 8190 // 8)
        assert not f.read(1)[0] & (1 << (8190 % 8))
        f.seek(-8192, 2)
        f.write(b"!" * 4096)
        mirror = f.read(4096)
    drive = "ide-hd,drive=test,bus=ide.1" if device == "ahci" else (
        f"nvme,drive=test,serial=TRIMTEST,logical_block_size={device},physical_block_size={device}")
    cmd = [qemu, "-machine", "q35", "-cpu", "max", "-m", "1024",
           "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
           "-cdrom", work / "boot.iso", "-drive",
           f"if=none,id=test,file={image},format=raw,discard=unmap",
           "-device", drive, "-display", "none", "-nic", "none",
           "-serial", f"file:{log}", "-no-reboot"]
    with subprocess.Popen(cmd, stdin=subprocess.DEVNULL) as vm:
        try:
            deadline = time.monotonic() + 70
            while vm.poll() is None and time.monotonic() < deadline:
                text = log.read_text(errors="replace") if log.exists() else ""
                if "/sbin/init exited" in text:
                    break
                time.sleep(.2)
            else:
                raise RuntimeError(log.read_text(errors="replace")[-1200:])
            assert "TRIM_PASS" in text and "exited with status 0" in text, text[-1200:]
        finally:
            vm.terminate()
            vm.wait(timeout=5)
    with image.open("rb") as f:
        f.seek(-8192, 2)
        assert f.read(4096) == bytes(4096), device
        assert f.read(4096) == mirror
    run(build / "fsck_silliconfs", "-n", image)
    print(f"{device}: free block discarded, backup intact, fsck clean", flush=True)


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    run(build / "musl/sysroot/bin/musl-gcc", "-static", "-no-pie", "-Isrc/include",
        "-Wl,-T,src/user/thirdparty/musl/fossa64/linker.ld", "-Wl,--build-id=none",
        "tests/storage/trim_probe.c", "-o", work / "probe")
    iso = work / "iso"
    (iso / "EFI/BOOT").mkdir(parents=True)
    (iso / "boot").mkdir()
    shutil.copyfile("src/limine/BOOTX64.EFI", iso / "EFI/BOOT/BOOTX64.EFI")
    shutil.copyfile("src/limine/limine-uefi-cd.bin", iso / "boot/limine-uefi-cd.bin")
    for item in ["kernel.elf", "initramfs.cpio"]:
        shutil.copyfile(build / item, iso / "boot" / item)
    (iso / "limine.conf").write_text(
        "timeout: 0\n/trim check\n protocol: limine\n path: boot():/boot/kernel.elf\n"
        " module_path: boot():/boot/initramfs.cpio\n module_string: initramfs\n"
        " resolution: 1024x768x32\n")
    run("xorriso", "-as", "mkisofs", "-R", "-r", "-J", "--efi-boot",
        "boot/limine-uefi-cd.bin", "-efi-boot-part", "--efi-boot-image",
        "--protective-msdos-label", iso, "-o", work / "boot.iso")
    for device in ["512", "4096", "ahci"]:
        check(work, device)
