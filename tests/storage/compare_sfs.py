"""Run from the repository root. Each revision formats and mounts its own disks."""
import argparse
import csv
import fcntl
import hashlib
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile

REVISIONS = ("cec33cd1ba044e24e4deb49f4324b1120768111c",
             "e696b822666778d85ac0a98c209f103624d0cb35")
SOURCES = ("src/include", "src/kernel/fs/silliconfs", "src/kernel/fs/vfs/vfs.c",
           "src/limine/limine.h", "src/tools/packers/mksilliconfs.py")


def build(work, rev, modern, mode=None):
    tree = work / rev
    tree.mkdir()
    with tempfile.TemporaryFile() as archive:
        sp.run(["git", "archive", rev, *SOURCES], stdout=archive, check=True)
        archive.seek(0)
        sp.run(["tar", "x", "-C", tree], stdin=archive, check=True)
    src = tree / "src"
    fs = src / "kernel/fs"
    sp.run(["cc", "-std=gnu11", "-O2", "-g", "-DKERNEL_SPINLOCK_HOST_TEST",
            *(["-DCOMPARE_DMA", "-DCOMPARE_" + mode] if mode else []),
            *(["-DCURRENT"] if modern else []), "-ffunction-sections", "-fdata-sections",
            "-Wl,--gc-sections", "-I", src / "include", "-I", src / "limine",
            Path(__file__).with_suffix(".c"), fs / "vfs/vfs.c",
            *sorted((fs / "silliconfs").glob("*.c")), "-o", tree / "run"], check=True)
    for count, inodes in [(192, 64), (8192, 1024)]:
        image = tree / f"{count}.img"
        sp.run([sys.executable, src / "tools/packers/mksilliconfs.py", image,
                "--blocks", str(count), "--inodes", str(inodes)], check=True)
        data = image.read_bytes()
        assert len(data) == count * 4096 and data[8] == (3 if modern else 2)
        print(rev[:8], count, hashlib.sha256(data).hexdigest(), file=sys.stderr)


def run(tree, backend, trial):
    kind = "safety" if backend == "fault" else "perf"
    args = [tree / "run", kind, tree / ("192.img" if kind == "safety" else "8192.img")]
    env = os.environ.copy()
    env.pop("SFS_TIMING_ONLY", None)
    if backend == "ram" and trial > 1:
        env["SFS_TIMING_ONLY"] = "1"
    if backend == "direct":
        with tempfile.TemporaryFile(dir=".") as f:
            fd = f.fileno()
            fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) | os.O_DIRECT)
            return sp.check_output([*args, str(fd)], pass_fds=(fd,), text=True, env=env)
    return sp.check_output(args, text=True, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--direct", type=int, default=0, help="O_DIRECT rounds on temporary files in cwd")
    parser.add_argument("--ram", type=int, default=8)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--sync", nargs=2, metavar=("BEFORE", "AFTER"),
                       help="compare v3 CRC32, buffered writes and per-write sync")
    group.add_argument("--directories", nargs=2, metavar=("BEFORE", "AFTER"),
                        help="compare two v3 revisions with multi-block journal writes")
    opts = parser.parse_args()
    revisions = REVISIONS
    mode = "DIRECTORY_DMA" if opts.directories else "SYNC" if opts.sync else None
    if mode:
        revisions = tuple(sp.check_output(["git", "rev-parse", "--verify", "--end-of-options",
                                           rev + "^{commit}"], text=True).strip()
                          for rev in (opts.directories or opts.sync))
    cpu = min(os.sched_getaffinity(0))
    os.sched_setaffinity(0, {cpu})
    print(f"CPU {cpu}", file=sys.stderr)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["revision", "backend", "round", "kind", "test",
                     "ns_or_result", "reads_or_detail", "blocks_or_detail",
                     "writes_or_detail", "flushes_or_detail", "live_bytes", "peak_bytes"])
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for i, rev in enumerate(revisions):
            build(work, rev, i == 1 or bool(mode), mode)
        for backend, rounds in [("fault", 1), ("ram", opts.ram), ("direct", opts.direct)]:
            if mode and backend == "fault":
                continue
            for i in range(rounds):
                for rev in revisions[::(-1 if i % 2 else 1)]:
                    print(backend, i + 1, rev[:8], file=sys.stderr, flush=True)
                    rows = run(work / rev, backend, i + 1)
                    for row in csv.reader(rows.splitlines()):
                        writer.writerow([rev[:8], backend, i + 1, *row, *([""] * (9 - len(row)))])
                    sys.stdout.flush()


if __name__ == "__main__":
    main()
