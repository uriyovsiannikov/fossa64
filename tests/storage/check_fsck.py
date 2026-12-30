"""Exercise the checker on disposable images, including unsafe repair cases."""
import struct
import subprocess
import sys
import tempfile
import zlib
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

    # A committed v3 chmod whose home inode table has not been written yet.
    subprocess.run([sys.executable, "src/tools/packers/mksilliconfs.py", image,
                    "--no-checksums", "--blocks", "96", "--inodes", "32"], check=True)
    original = image.read_bytes()
    assert struct.unpack_from("<H", original, 8)[0] == 3
    assert struct.unpack_from("<I", original, 68)[0] == 65

    def journal(target, payload):
        header = bytearray(BS)
        struct.pack_into("<8sI4xI", header, 0, b"SFS3REDO", 1, target)
        struct.pack_into("<I", header, 272, zlib.crc32(payload))
        struct.pack_into("<I", header, 12, zlib.crc32(header))
        result = bytearray(original)
        result[4 * BS:6 * BS] = header + payload
        return result

    payload = bytearray(original[3 * BS:4 * BS])
    struct.pack_into("<H", payload, 0, 0o40700)
    committed = journal(3, payload)
    image.write_bytes(committed)
    assert "awaiting replay" in check(4, "-n")
    assert image.read_bytes() == committed
    check(1, "-y")
    recovered = image.read_bytes()
    assert recovered[3 * BS:4 * BS] == payload
    assert recovered[4 * BS:5 * BS] == bytes(BS)
    check(0)

    bad_payload = committed.copy()
    bad_payload[5 * BS] ^= 1
    bad_header = committed.copy()
    bad_header[4 * BS + 12] ^= 1
    for invalid in [bad_header, bad_payload, journal(0, payload),
                    journal(4, payload), journal(96, payload), journal(3, bytes(BS))]:
        image.write_bytes(invalid)
        check(8, "-y")
        assert image.read_bytes() == invalid

    # Two directory entries must agree with the stored extra link count.
    inode = 3 * BS + 128
    root = 69 * BS
    linked = bytearray(original)
    linked[2 * BS] |= 2
    struct.pack_into("<H", linked, inode, 0o100644)
    struct.pack_into("<I", linked, inode + 12, 1)
    struct.pack_into("<H", linked, root + 16, 12)
    struct.pack_into("<IHBBc", linked, root + 24, 2, 12, 1, 1, b"a")
    struct.pack_into("<IHBBc", linked, root + 36, 2, BS - 36, 1, 1, b"b")
    image.write_bytes(linked)
    check(0)
    struct.pack_into("<I", linked, inode + 12, 0)
    image.write_bytes(linked)
    check(8, "-y")
    assert image.read_bytes() == linked

    # The extent occupies logical blocks 2 and 3. Neither the pointer
    # tree nor another inode may claim those logical or physical blocks.
    extent = linked.copy()
    struct.pack_into("<H", extent, root + 28, BS - 24)
    extent[root + 36:root + BS] = bytes(BS - 36)
    struct.pack_into("<Q", extent, inode + 16, 4 * BS)
    struct.pack_into("<III", extent, inode + 112, 2, 70, 2)
    extent[BS + 8] |= 0xc0
    image.write_bytes(extent)
    check(0)
    for offset, value in [(112, 3), (116, 69), (116, 95), (120, 0),
                          (120, 0xffffffff), (24, 70), (32, 72)]:
        invalid = extent.copy()
        if offset == 32:
            invalid[BS + 9] |= 1
        struct.pack_into("<I", invalid, inode + offset, value)
        image.write_bytes(invalid)
        check(8, "-y")
        assert image.read_bytes() == invalid

    # An additional run at logical blocks 12 and 13, with both tree
    # levels allocated. Corruptions must never be treated as bitmap leaks.
    tree = extent.copy()
    tree[BS + 9] |= 0x0f
    struct.pack_into("<Q", tree, inode + 16, 14 * BS)
    struct.pack_into("<I", tree, inode + 124, 72)
    struct.pack_into("<I", tree, 72 * BS, 73)
    leaf = 73 * BS
    struct.pack_into("<IIHHI", tree, leaf, 1, 0, 12, 2, 74)
    image.write_bytes(tree)
    check(0)
    for offset, fmt, value in [(inode + 124, "I", 69), (72 * BS, "I", 72),
                               (leaf, "I", 512), (leaf + 4, "I", 1),
                               (leaf + 8, "H", 2), (leaf + 10, "H", 0),
                               (leaf + 10, "H", 3), (leaf + 12, "I", 70),
                               (leaf + 12, "I", 95), (leaf + 16, "I", 1)]:
        invalid = tree.copy()
        struct.pack_into("<" + fmt, invalid, offset, value)
        image.write_bytes(invalid)
        check(8, "-y")
        assert image.read_bytes() == invalid

    # A symlink may dangle, but its target cannot contain a NUL byte.
    symlink = bytearray(original)
    symlink[2 * BS] |= 2
    symlink[BS + 70 // 8] |= 1 << (70 % 8)
    struct.pack_into("<H", symlink, inode, 0o120777)
    struct.pack_into("<QI", symlink, inode + 16, 3, 70)
    struct.pack_into("<H", symlink, root + 16, 12)
    struct.pack_into("<IHBBc", symlink, root + 24, 2, BS - 24, 1, 5, b"s")
    symlink[70 * BS:70 * BS + 3] = b"abc"
    image.write_bytes(symlink)
    check(0)
    symlink[70 * BS + 1] = 0
    image.write_bytes(symlink)
    check(8, "-y")
    assert image.read_bytes() == symlink

    # Change valid-looking fields that structural validation alone accepts.
    subprocess.run([sys.executable, "src/tools/packers/mksilliconfs.py", image,
                    "--blocks", "2050", "--inodes", "32"], check=True)
    check(0)
    protected = image.read_bytes()
    assert protected[16] == protected[20] == 1
    assert protected[:BS] == protected[-BS:]
    for offset in [0, -BS]:
        damaged = bytearray(protected)
        damaged[offset] ^= 1
        image.write_bytes(damaged)
        check(4, "-n")
        assert image.read_bytes() == damaged
        check(1, "-y")
        assert image.read_bytes() == protected
    damaged[0] ^= 1
    image.write_bytes(damaged)
    check(8, "-y")
    assert image.read_bytes() == damaged
    # Another valid geometry with the same inode table length.
    conflict = bytearray(protected)
    struct.pack_into("<I", conflict, len(conflict) - BS + 32, 31)
    struct.pack_into("<I", conflict, len(conflict) - BS + 72, 0)
    struct.pack_into("<I", conflict, len(conflict) - BS + 72, zlib.crc32(conflict[-BS:]))
    image.write_bytes(conflict)
    check(8, "-y")
    assert image.read_bytes() == conflict
    root = struct.unpack_from("<I", protected, 64)[0]
    for offset in [BS + 200, 2 * BS + 1, 3 * BS + 4, 4 * BS + 4095,
                   6 * BS + 4095, root * BS + 100]:
        damaged = bytearray(protected)
        damaged[offset] ^= 1
        image.write_bytes(damaged)
        check(8, "-y")
        assert image.read_bytes() == damaged

print("SilliconFS offline checks passed")
