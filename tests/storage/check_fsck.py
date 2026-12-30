"""Exercise the checker on disposable images, including unsafe repair cases."""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

BS = 4096
checker = Path(sys.argv[1]).resolve()


def check(code, *flags):
    run = subprocess.run([checker, *flags, image], capture_output=True, text=True)
    assert run.returncode == code, (flags, run.returncode, run.stdout, run.stderr)
    return run.stdout


with tempfile.TemporaryDirectory() as tmp:
    image = Path(tmp) / "volume.img"
    subprocess.run([sys.executable, "src/tools/packers/mksilliconfs.py", image,
                    "--version", "2", "--blocks", "16", "--inodes", "8"], check=True)
    clean = image.read_bytes()
    check(0)
    check(0, "-y")
    assert image.read_bytes() == clean

    # A leaked allocation plus an unlinked file owning the last block.
    damaged = bytearray(clean)
    damaged[BS] |= 1 << 5
    damaged[BS + 1] |= 1 << 7
    damaged[2 * BS] |= 2
    inode = 3 * BS + 128
    struct.pack_into("<HH12xQI", damaged, inode, 0o100644, 1, 1, 15)
    image.write_bytes(damaged)
    assert "1 leaked blocks" in check(4)
    check(4, "-n")
    assert image.read_bytes() == damaged
    check(1, "-y")
    assert image.read_bytes() == clean
    check(0)

    # Root and orphan must never share storage, even with -y.
    struct.pack_into("<I", damaged, inode + 24, 4)
    image.write_bytes(damaged)
    check(8, "-y")
    assert image.read_bytes() == damaged

    damaged[72] ^= 1
    image.write_bytes(damaged)
    check(8, "-y")
    assert image.read_bytes() == damaged

    # Cover the second bitmap page and the final valid bit before padding.
    subprocess.run([sys.executable, "src/tools/packers/mksilliconfs.py", image,
                    "--version", "2", "--blocks", "32769", "--inodes", "8"], check=True)
    with image.open("r+b") as f:
        f.seek(2 * BS)
        assert f.read(1) == b"\xfe"
        f.seek(2 * BS)
        f.write(b"\xff")
    assert "Unreferenced block 32768" in check(4)
    check(1, "-y")
    check(0)

print("SilliconFS offline checks passed")
