"""Boot both PCC engines in succession with one private, writable guest disk."""
from pathlib import Path
import shutil
import sys
import tempfile

from check_pcc_net import command, counters, guest, send_frames, wait_for


def check(qemu, cpu, firmware, vm_iso, native_iso, seed, contract, work):
    disk = work / "root.img"
    shutil.copyfile(seed, disk)
    for iso, engine, cpus, device in (
        (vm_iso, "vm", 1, "ide-hd,drive=d,bus=ide.0"),
        (native_iso, "x86_64", 4, "nvme,drive=d,serial=PCCDISK"),
    ):
        devices = ["-drive", f"file={disk},if=none,id=d,format=raw", "-device", device]
        log = work / (engine + ".log")
        with guest(qemu, cpu, firmware, iso, log, devices=devices, cpus=cpus) as (proc, host):
            wait_for(proc, log, b"/% ")
            before = counters(proc, log, engine, contract)
            send_frames(host, (0x0800, 0x86DD, 0x0806))
            after = counters(proc, log, engine, contract)
            if (after[0] - before[0], after[1] - before[1]) != (2, 1):
                raise AssertionError(f"{engine} disk RX: {before} -> {after}")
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
        check(*sys.argv[1:], Path(work))
