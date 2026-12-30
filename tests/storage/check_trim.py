"""Boot disposable disks to check discard, periodic writeback and DMA commands."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

qemu, firmware, build = sys.argv[1:4]
scheduler = sys.argv[4:] == ["scheduler-check"]
writeback = scheduler or sys.argv[4:] == ["writeback-check"]
dma = sys.argv[4:] == ["storage-dma-check"]
build = Path(build)


def run(*args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def persisted(image):
    with image.open("rb") as f:
        f.seek(64)
        start = int.from_bytes(f.read(4), "little")
        slots = int.from_bytes(f.read(4), "little")
        f.seek((start - slots) * 4096)
        if f.read(4096) != bytes(4096):
            return False
        f.seek(start * 4096)
        return b"Z" * 4096 in f.read()


def check_dma(image, trace, device):
    data = image.read_bytes()
    start = int.from_bytes(data[64:68], "little")
    journal = start - int.from_bytes(data[68:72], "little")
    assert data[journal * 4096:(journal + 1) * 4096] == bytes(4096)
    pattern = b"".join(bytes([i % 251 + 1]) + bytes(4095) for i in range(320))
    first = data.index(pattern, start * 4096)
    assert first % 4096 == 0
    commands = []
    for line in trace.read_text().splitlines():
        if device == "ahci":
            match = re.search(r"sector_num=(\d+) n=(\d+) cmd=DMA (READ|WRITE)", line)
            if match:
                lba, sectors, op = match.groups()
                commands.append((op.lower(), int(lba) * 512, int(sectors) * 512))
        else:
            match = re.search(r"pci_nvme_(read|write) .* count (\d+) lba (0x[0-9a-f]+)", line)
            if match:
                op, size, lba = match.groups()
                commands.append((op, int(lba, 16) * int(device.split("-")[0]), int(size)))
    reads = [n for op, pos, n in commands if op == "read" and first <= pos < first + len(pattern)]
    writes = [n for op, pos, n in commands if op == "write" and
              (journal + 1) * 4096 <= pos < start * 4096]
    limit = 8192 if device.endswith("-mdts1") else 32768
    assert reads and writes and max(reads) == max(writes) == limit, (device, reads, writes)
    # The first page establishes the sequential hint. Expect full-size
    # commands for the rest, allowing a final short transfer.
    assert sum(reads) == len(pattern), (device, reads)
    assert len(reads) <= 1 + (len(pattern) - 4096 + limit - 1) // limit, (device, reads)
    print(f"{device}: {len(reads)} reads for 320 pages, max read/write {limit} bytes", flush=True)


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
    sector = device.split("-")[0]
    drive = "ide-hd,drive=test,bus=ide.1" if device == "ahci" else (
        f"nvme,drive=test,serial=TRIMTEST,logical_block_size={sector},physical_block_size={sector}")
    if device.endswith("-mdts1"):
        drive += ",mdts=1"
    cmd = [qemu, "-machine", "q35", "-cpu", "max", "-m", "1024",
           "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
           "-cdrom", work / "boot.iso", "-drive",
           f"if=none,id=test,file={image},format=raw,discard=unmap",
           "-device", drive, "-display", "none", "-nic", "none",
           "-serial", f"file:{log}", "-no-reboot"]
    if scheduler:
        cmd.extend(["-smp", "4"])
    if dma:
        trace = work / (device + ".trace")
        events = work / "events"
        events.write_text("ide_dma_cb\n" if device == "ahci" else "pci_nvme_read\npci_nvme_write\n")
        cmd.extend(["-trace", f"events={events},file={trace}"])
    if writeback:
        assert not persisted(image)
    with subprocess.Popen(cmd, stdin=subprocess.DEVNULL) as vm:
        try:
            text = ""
            deadline = time.monotonic() + (20 if writeback else 70)
            while vm.poll() is None and time.monotonic() < deadline:
                text = log.read_text(errors="replace") if log.exists() else ""
                if scheduler and "SCHED_FAIL" in text:
                    raise RuntimeError(text[-1200:])
                if writeback and persisted(image):
                    break
                if "/sbin/init exited" in text:
                    break
                time.sleep(.2)
            else:
                raise RuntimeError(f"{device}: guest exited or timed out\n{text[-1200:]}")
            if scheduler:
                assert "SCHED_PASS BSP AP" in text, text[-1200:]
                rows = re.findall(r"^(?:mtx|spin|rw) +[0-9]+ +[0-9]+ +([0-9]+) .*$",
                                  text, re.MULTILINE)
                waits = list(map(int, rows))
                assert waits and waits == sorted(waits, reverse=True), text[-1600:]
                sample = next(line for line in text.splitlines() if "probe.remote#" in line)
                print(f"{device}: {sample}", flush=True)
                print(f"{device}: timer preemption, inheritance and WITNESS passed on BSP and AP", flush=True)
            if writeback:
                assert "/sbin/init exited" not in text and "running periodic writeback inline" not in text
                assert persisted(image), text[-1200:]
            else:
                assert ("DMA_PASS" if dma else "TRIM_PASS") in text and "exited with status 0" in text, text[-1200:]
        finally:
            vm.terminate()
            vm.wait(timeout=5)
    if dma:
        disk = "ada0" if device == "ahci" else "nvme0n1"
        row = next(line for line in text.splitlines() if line.startswith(disk + " "))
        fields = row.split()
        assert len(fields) == 11 and 0 <= float(fields[6]) <= 100, row
        print(f"{device}: {row}", flush=True)
        check_dma(image, trace, device)
        run(build / "fsck_silliconfs", "-n", image)
        return
    if writeback:
        assert persisted(image)
        run(build / "fsck_silliconfs", "-n", image)
        print(f"{device}: open writer persisted, journal clear, fsck clean", flush=True)
        return
    with image.open("rb") as f:
        f.seek(-8192, 2)
        assert f.read(4096) == bytes(4096), device
        assert f.read(4096) == mirror
    run(build / "fsck_silliconfs", "-n", image)
    print(f"{device}: free block discarded, backup intact, fsck clean", flush=True)


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    compiler = [build / "musl/sysroot/bin/musl-gcc", "-static", "-no-pie", "-Isrc/include",
                "-Wl,-T,src/user/thirdparty/musl/fossa64/linker.ld", "-Wl,--build-id=none",
                "-o", work / "probe"]
    iso = work / "iso"
    (iso / "EFI/BOOT").mkdir(parents=True)
    (iso / "boot").mkdir()
    shutil.copyfile("src/limine/BOOTX64.EFI", iso / "EFI/BOOT/BOOTX64.EFI")
    shutil.copyfile("src/limine/limine-uefi-cd.bin", iso / "boot/limine-uefi-cd.bin")
    for item in ["kernel.elf", "initramfs.cpio"]:
        source = "kernel-sched.elf" if scheduler and item == "kernel.elf" else item
        shutil.copyfile(build / source, iso / "boot" / item)
    options = " cmdline: witness lockprof\n" if scheduler else ""
    (iso / "limine.conf").write_text(
        "timeout: 0\n/trim check\n protocol: limine\n path: boot():/boot/kernel.elf\n"
        f"{options} module_path: boot():/boot/initramfs.cpio\n module_string: initramfs\n"
        " resolution: 1024x768x32\n")
    run("xorriso", "-as", "mkisofs", "-R", "-r", "-J", "--efi-boot",
        "boot/limine-uefi-cd.bin", "-efi-boot-part", "--efi-boot-image",
        "--protective-msdos-label", iso, "-o", work / "boot.iso")
    if dma:
        run(*compiler[:-2], "-Dmain=iostat_main", "-c", "src/user/coreutils/iostat.c",
            "-o", work / "iostat.o")
        run(*compiler, "tests/storage/dma_probe.c", work / "iostat.o")
        for device in ["512", "4096", "512-mdts1", "ahci"]:
            check(work, device)
    elif writeback:
        if scheduler:
            run(*compiler[:-2], "-Dmain=lockstat_main", "-c", "src/user/coreutils/lockstat.c",
                "-o", work / "lockstat.o")
            compiler.extend(["-DTEST_WITNESS", work / "lockstat.o"])
        run(*compiler, "tests/storage/writeback_probe.c")
        check(work, "512")
        run(*compiler, "-DBUSY", "tests/storage/writeback_probe.c")
        check(work, "ahci")
    else:
        run(*compiler, "tests/storage/trim_probe.c")
        for device in ["512", "4096", "ahci"]:
            check(work, device)
