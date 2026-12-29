"""Generate native/interpreter pairs for the guard-page test executable."""
from pathlib import Path
import random
import subprocess
import sys
import tempfile

from pcc import assemble, native_object


def examples():
    yield Path("src/kernel/net/core/ethernet.filter").read_text()
    yield "accept"
    yield "drop"
    yield "short 65535 deny\neq 65534 73 pass\ndeny: drop\npass: accept"
    yield "short 14 deny\neq 13 0 pass\ndeny: drop\npass: eq 12 0 deny\naccept"
    yield "short 1 deny\n" * 126 + "eq 0 42 deny\ndeny: drop"
    rng = random.Random(340)
    for count in (4, 7, 12, 21, 33, 64):
        lines = ["short 14 deny"]
        for pc in range(count):
            if rng.randrange(3):
                insn = f"eq {rng.randrange(14)} {rng.randrange(256)}"
            else:
                insn = f"short {rng.randrange(65536)}"
            dest = rng.randrange(pc + 1, count + 2)
            target = f"b{dest}" if dest < count else ("deny" if dest == count else "pass")
            lines.append(f"b{pc}: {insn} {target}")
        # A terminal branch makes both verdicts structurally reachable.
        lines.extend(["eq 12 8 pass", "deny: drop", "pass: accept"])
        yield "\n".join(lines)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        obj, proof = Path(work) / "rx.ko", Path(work) / "rx.pcc"
        for index, source in enumerate(examples(), 1):
            program = assemble(source)
            proof.write_bytes(program)
            obj.write_bytes(native_object(program))
            subprocess.run([sys.argv[1], obj, proof], check=True, stdout=subprocess.DEVNULL)
        print(f"PCC native: {index} filters passed text mutation and guard-page checks")
