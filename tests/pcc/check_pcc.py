"""Boot PCC live images and check rejection diagnostics on temporary copies."""
import mmap
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time


def boot(iso, case, expected):
    log = work / (case + ".log")
    cmd = [qemu, "-machine", "q35", "-cpu", cpu, "-m", "1024M", "-smp", "2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
           "-cdrom", str(iso), "-display", "none", "-monitor", "none",
           "-nic", "none",
           "-serial", f"file:{log}", "-no-reboot"]
    with subprocess.Popen(cmd) as vm:
        try:
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                output = log.read_bytes() if log.exists() else b""
                if expected in output:
                    print(f"PCC {case}: {expected.decode()}")
                    return
                if (vm.poll() is not None or
                        (case != "valid" and b"Welcome to Fossa64!" in output) or
                        (case == "valid" and b"KERNEL PANIC" in output)):
                    break
                time.sleep(0.1)
            raise RuntimeError(f"{case}: unexpected boot log {output[-800:]!r}")
        finally:
            vm.terminate()
            try:
                vm.wait(timeout=5)
            except subprocess.TimeoutExpired:
                vm.kill()


def mutations(blob):
    module = b"module_string: net/pcc"
    mode = b"cmdline: pcc=" + (b"native" if blob.startswith(b"\x7fELF") else b"required")
    yield "unknown-option", mode, -1, ord("x"), b"pcc: invalid or duplicate boot option, halting"
    if blob.startswith(b"\x7fELF"):
        # sh_offset of section 3 in the assembler's canonical ELF64 layout.
        proof, = struct.unpack_from("<Q", blob, 64 + 3 * 64 + 24)
        prefix = b"pcc: native RX module rejected: "
        yield "layout", blob, 16, 2, prefix + b"invalid ELF layout"
        yield "zero-rank", blob, proof + 9, 0, prefix + b"invalid proof"
        if blob[proof + 3] == 2:
            yield "forged-types", blob, proof + 12, 3, prefix + b"invalid proof"
        yield "text", blob, 352, blob[352] ^ 1, prefix + b"code mismatch"
        yield "missing", module, -1, ord("x"), prefix + b"missing module"
    else:
        rejection = b"pcc: missing or invalid RX proof, halting"
        yield "zero-rank", blob, 9, 0, rejection
        if blob[3] == 2:
            yield "forged-types", blob, 12, 3, rejection
        yield "missing", module, -1, ord("x"), rejection


if __name__ == "__main__":
    _, qemu, cpu, firmware, image, proof = sys.argv
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        boot(image, "valid", b"Welcome to Fossa64!")
        # Only edit a temporary ISO. Keep byte lengths and ISO extents intact.
        copy = work / "test.iso"
        shutil.copyfile(image, copy)
        for case, needle, offset, replacement, rejection in mutations(Path(proof).read_bytes()):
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
