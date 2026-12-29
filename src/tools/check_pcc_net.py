"""Verify the sample filter against Ethernet frames on a private QEMU link."""
from contextlib import contextmanager
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time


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


def counters(vm, log, engine, contract):
    mode = "sealed" if engine == "x86_64" else "normal"
    expected = f"engine={engine} contract={contract} additional=0 modules={mode}"
    result = command(vm, log, "netconf -p", rb"pcc rx=verified instructions=7 max_steps=5 "
                     rb"accepted=(\d+) dropped=(\d+) " + re.escape(expected.encode()))
    return tuple(map(int, result.groups()))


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


def check(qemu, cpu, firmware, image, engine, contract, log):
    with guest(qemu, cpu, firmware, image, log) as (vm, host):
        wait_for(vm, log, b"/% ")
        before = counters(vm, log, engine, contract)
        send_frames(host, (0x0800, 0x86DD, 0x0806, 0x8100, 0x88B5))
        after = counters(vm, log, engine, contract)
        if (after[0] - before[0], after[1] - before[1]) != (2, 3):
            raise AssertionError(f"unexpected RX counters: {before} -> {after}")
        print(f"PCC {engine} QEMU e1000: two frames passed, three dropped")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        check(*sys.argv[1:], Path(work) / "serial.log")
