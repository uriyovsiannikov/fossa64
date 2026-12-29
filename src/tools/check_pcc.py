"""Boot the PCC live ISO and two temporary variants with invalid proofs."""
import mmap
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def boot(iso, case, expected):
    log = work / (case + ".log")
    cmd = [qemu, "-machine", "q35", "-cpu", cpu, "-m", "1024M", "-smp", "2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
           "-cdrom", str(iso), "-display", "none", "-monitor", "none",
           "-netdev", "user,id=n", "-device", "e1000,netdev=n",
           "-serial", f"file:{log}", "-no-reboot"]
    with subprocess.Popen(cmd) as vm:
        try:
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                output = log.read_bytes() if log.exists() else b""
                if expected in output:
                    print(f"PCC {case}: {expected.decode()}")
                    return
                if vm.poll() is not None or (case != "valid" and b"Initializing init" in output):
                    break
                time.sleep(0.1)
            raise RuntimeError(f"{case}: unexpected boot log {output[-800:]!r}")
        finally:
            vm.terminate()
            try:
                vm.wait(timeout=5)
            except subprocess.TimeoutExpired:
                vm.kill()


if __name__ == "__main__":
    _, qemu, cpu, firmware, image, proof = sys.argv
    rejection = b"pcc: missing or invalid RX proof, halting"
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        boot(image, "valid", b"Initializing init")
        # Only edit a temporary ISO. Keep byte lengths and ISO extents intact.
        copy = work / "test.iso"
        shutil.copyfile(image, copy)
        for case, needle, offset, replacement in [
            ("zero-rank", Path(proof).read_bytes(), 9, 0),
            ("missing", b"module_string: net/pcc", -1, ord("x")),
        ]:
            with copy.open("r+b") as f, mmap.mmap(f.fileno(), 0) as data:
                start = data.find(needle)
                if start < 0 or data.rfind(needle) != start:
                    raise RuntimeError(f"{case}: ambiguous ISO payload")
                index = start + offset % len(needle)
                original = data[index]
                data[index] = replacement
                data.flush()
                boot(copy, case, rejection)
                data[index] = original
