"""Run a real init with two services on an isolated, temporary live root."""
from pathlib import Path
import sys
import tempfile

from check_pcc_net import guest, wait_for
from packers.pcc import assemble_syscalls
from pcc_guest import BUILD, package, prepare


def check(qemu, cpu, firmware, probe, root):
    controller = root / "controller.conf"
    controller.write_text("command=/bin/libc-test controller\nuid=0\ngid=0\nconsole=yes\n")
    worker = root / "worker.conf"
    worker.write_text("command=/bin/libc-test worker\nuid=1000\ngid=1000\npcc=worker\n")
    policy = root / "worker.psc"
    # Denying setuid/setgid proves that init dropped credentials before install.
    policy.write_bytes(assemble_syscalls(
        "short 49 deny\nsyscall setuid deny\nsyscall setgid deny\n"
        "syscall socketpair deny\nsyscall openat flags\naccept\n"
        "flags: require 2 0x643 0 deny\naccept\ndeny: drop"))
    iso = prepare(root, BUILD / "init.elf", files=[
        ("--libc", probe), ("--svctl", BUILD / "coreutils/svctl.elf"),
        ("--service", controller), ("--service", worker), ("--pcc-policy", policy)])
    image = root / "test.iso"
    package(iso, image)
    log = root / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, _):
        wait_for(vm, log, b"PCC_SERVICES_PASS")
    print("PCC services: UID/GID drop, argument guards, restarts and reload rollback passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(*sys.argv[1:], Path(work))
