"""Exercise init and its policy-bearing services on isolated live roots."""
from pathlib import Path
import sys
import tempfile

from check_pcc_net import command, guest, wait_for
from packers.pcc import assemble_syscalls
from pcc_guest import BUILD, package, prepare


def check_no_services(qemu, cpu, firmware, root):
    root = root / "no-config"
    iso = prepare(root, BUILD / "init.elf")
    image = root / "test.iso"
    package(iso, image)
    log = root / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, _):
        wait_for(vm, log, rb"init: /etc/service\.d: cannot check directory")
        if b"/% " in log.read_bytes():
            raise RuntimeError("an unconfigured console started")
    print("PCC services: missing configuration reported without a fallback console")


def check_rescue(qemu, cpu, firmware, probe, root):
    root = root / "rescue"
    root.mkdir()
    console = root / "console.conf"
    console.write_text("command=/bin/sh\nuid=1000\ngid=1000\nconsole=yes\n"
                       "restart=always\npcc=console\n")
    # Refuse the dynamic linker's map operation, forcing init to respawn
    # the console with the static shell. Its children must stay restricted.
    policy = root / "console.psc"
    policy.write_bytes(assemble_syscalls(
        "short 49 deny\nsyscall map_library deny\nsyscall socketpair deny\n"
        "syscall openat flags\naccept\nflags: require 2 0x643 0 deny\naccept\ndeny: drop"))
    iso = prepare(root, BUILD / "init.elf", files=[
        ("--libc", probe), ("--service", console), ("--pcc-policy", policy)])
    image = root / "test.iso"
    package(iso, image)
    log = root / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, _):
        wait_for(vm, log, b"ld-fossa64: mmap failed")
        wait_for(vm, log, b"init: console: starting static rescue shell")
        wait_for(vm, log, b"/% ")
        command(vm, log, "/bin/libc-test worker", rb"\nblocked\r?\n")
    print("PCC services: static rescue shell retained the console policy after rtld failure")


def check_local_ipc(qemu, cpu, firmware, probe, root):
    root = root / "localipc"
    root.mkdir()
    config = root / "local.conf"
    config.write_text("command=/bin/libc-test localipc\nuid=1000\ngid=1000\n"
                      "console=yes\nrestart=never\npcc=localipc\n")
    iso = prepare(root, BUILD / "init.elf", files=[
        ("--libc", probe), ("--service", config), ("--pcc-policy", BUILD / "pcc/localipc.psc")])
    image = root / "test.iso"
    package(iso, image)
    log = root / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, _):
        wait_for(vm, log, b"PCC_LOCAL_IPC_PASS")
    print("PCC services: localipc allowed AF_UNIX exchange and denied IPv4 sockets")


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


def check_contract(qemu, cpu, firmware, root, name, executable, required, valid,
                   launcher_source=None):
    root = root / name
    root.mkdir()
    worker = root / "reader.conf"
    worker.write_text("command=/bin/libc-test /etc/hosts\nuid=1000\ngid=1000\n"
                      "console=yes\nrestart=never\npcc=launcher\npcc_exec=contract\n")
    # Install order matters. This independent filter blocks later requests
    # for exec contracts, including those from an untrusted executable.
    launcher = root / "launcher.psc"
    launcher.write_bytes(assemble_syscalls(launcher_source or
        "short 1 deny\nsyscall pcc_require_exec deny\nsyscall pcc_check_exec deny\n"
        "syscall pcc_check_launch deny\naccept\ndeny: drop"))
    contract = root / "contract.psc"
    contract.write_bytes(assemble_syscalls(required))
    iso = prepare(root, BUILD / "init.elf", files=[
        ("--libc", BUILD / "coreutils" / executable), ("--service", worker),
        ("--pcc-policy", launcher), ("--pcc-policy", contract)])
    image = root / "test.iso"
    package(iso, image)
    log = root / "serial.log"
    with guest(qemu, cpu, firmware, image, log) as (vm, _):
        wait_for(vm, log, b"127\\.0\\.0\\.1 localhost" if valid else
                 rb"init: reader\.conf: invalid service configuration")
        if not valid and b"127.0.0.1 localhost" in log.read_bytes():
            raise RuntimeError(f"{name}: inadmissible reader ran")
    print(f"PCC service contract {name}: {'admitted' if valid else 'rejected'}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(*sys.argv[1:], Path(work))
        check_no_services(*sys.argv[1:4], Path(work))
        check_rescue(*sys.argv[1:], Path(work))
        check_local_ipc(*sys.argv[1:], Path(work))
        flags = Path("src/user/pcc/readopen.filter").read_text()
        deny = "short 1 d\nsyscall openat d\naccept\nd: drop"
        for case in (("matching", "pcccat.elf", flags, True),
                     ("missing", "cat.elf", flags, False),
                     ("weaker", "pcccat.elf", deny, False)):
            check_contract(*sys.argv[1:4], Path(work), *case)
        # All eight calls survive the reader note. It adds one openat guard,
        # so the first launcher exactly fills the table and the next exceeds it.
        for count in (15, 16):
            source = "short 49 deny\n"
            for name in ("readv", "writev", "read", "write", "fstat", "mprotect", "munmap"):
                source += f"syscall {name} both\n"
            target = "first" if count == 15 else "both"
            source += (f"syscall close {target}\naccept\n"
                       "both: require 1 0x8000000000000000 0 deny\n"
                       "first: require 0 0x8000000000000000 0 deny\naccept\ndeny: drop")
            check_contract(*sys.argv[1:4], Path(work), f"guards-{count}+1",
                           "pcccat.elf", flags, count == 15, source)
