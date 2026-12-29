"""Check RX counters on live images and persistence across two disk boots."""
from pathlib import Path
import re
import shutil
import sys
import tempfile

from pcc_guest import command, guest, send_frames, wait_for


def counters(vm, log, engine, contract):
    mode = "sealed" if engine == "x86_64" else "normal"
    expected = f"engine={engine} contract={contract} additional=0 modules={mode}"
    result = command(vm, log, "netconf -p", rb"pcc rx=verified instructions=7 max_steps=5 "
                     rb"accepted=(\d+) dropped=(\d+) " + re.escape(expected.encode()))
    return tuple(map(int, result.groups()))


def check_rx(vm, host, log, engine, contract, types, expected):
    wait_for(vm, log, b"/% ")
    before = counters(vm, log, engine, contract)
    send_frames(host, types)
    after = counters(vm, log, engine, contract)
    if (after[0] - before[0], after[1] - before[1]) != expected:
        raise AssertionError(f"{engine} RX counters: {before} -> {after}")


def live(qemu, cpu, firmware, image, engine, contract, work):
    log = work / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, host):
        check_rx(vm, host, log, engine, contract, (0x0800, 0x86DD, 0x0806, 0x8100, 0x88B5), (2, 3))
        print(f"PCC {engine} QEMU e1000: two frames passed, three dropped")


def disk_boots(qemu, cpu, firmware, vm_iso, native_iso, seed, contract, work):
    disk = work / "root.img"
    shutil.copyfile(seed, disk)
    for iso, engine, cpus, device in (
        (vm_iso, "vm", 1, "ide-hd,drive=d,bus=ide.0"),
        (native_iso, "x86_64", 4, "nvme,drive=d,serial=PCCDISK"),
    ):
        devices = ["-drive", f"file={disk},if=none,id=d,format=raw", "-device", device]
        log = work / (engine + ".log")
        with guest(qemu, cpu, firmware, iso, log, devices=devices, cpus=cpus) as (proc, host):
            check_rx(proc, host, log, engine, contract, (0x0800, 0x86DD, 0x0806), (2, 1))
            if engine == "vm":
                command(proc, log, "mkdir /home/user/pccproof", rb"\n/# \r/% ")
                command(proc, log, "sync", rb"\n/# \r/% ")
            command(proc, log, "ls /home/user", rb"\npccproof\r?\n")
            command(proc, log, "pccrun -f /etc/pcc/readopen.psc touch /home/user/blocked",
                    rb"\ntouch: /home/user/blocked: Operation not permitted")
        print(f"PCC disk {engine}: {cpus} vCPU, {device.split(',')[0]}, RX and process guards passed")
    print("PCC disk: the marker persisted across both boots")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check = {"live": live, "disk": disk_boots}[sys.argv[1]]
        check(*sys.argv[2:], Path(work))
