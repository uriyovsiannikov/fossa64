<div align="center">
  <img src="other/logo.png" alt="Fossa64 logo" width="88">
  <h1>Fossa64</h1>
  <p>a small x86_64 operating system built from the ground up.</p>
  <img src="other/fossa64.png" alt="Fossa64 shell with the fetch package in QEMU" width="620">
</div>

Fossa64 is an experimental Unix-like operating system with a modular
monolithic kernel and a native userspace.

## architecture

```
hardware - uefi - smp - pci - disk - nic - hda - gpu - usb
    |
    v
+----------------------------------------------------------------+
| kernel                                                         |
| boot/mm/sched / process/ipc / vfs / ctcp / drivers             |
+----------------------------------------------------------------+
    | syscalls - sysctl - /dev
    v
+----------------------------------------------------------------+
| userspace                                                      |
| init/svctl / sh / coreutils / pkg                              |
+----------------------------------------------------------------+
```

## build and run

Use an x86_64 Linux host with GCC, GNU binutils, GNU Make 4.3+, Python 3.10+,
Bash, standard build tools, `flock`, libpng development headers and `xorriso`.
Install QEMU for x86_64 and OVMF to boot the images.

```sh
make -j4 run-live
```

The live session runs in memory. It boots the current build without using a
writable disk. To build just the image, run `make live-iso`. The result is
`src/build/fossa64-live.iso`. Set `OVMF_CODE=/path/to/OVMF_CODE.fd` if the
firmware is installed in a nonstandard location.

To install, boot the **Fossa64 Live** ISO with the target disk attached.
Run `scinstall` at the normal shell prompt. Select a disk to see its GPT
partitions and detected EFI boot loaders. Choose **Install alongside** to
use unallocated space or a dedicated pair of prepared partitions. Check the
[dual boot guide](src/user/scinstall/DUAL_BOOT.md) before confirming.
**Erase disk deletes all systems and data on that disk.**

For a read-only preview of the alongside plan, run `scinstall -N /dev/nvme0n1`
with the correct device name. Use `scinstall --text` for a line-oriented interface.

Read the kernel and module boot log with `cat /tmp/btlog.log`. Add `verbose`
to the Limine kernel command line to show messages on the boot screen and
include additional hardware diagnostics.

```sh
make run-gui   # QEMU window with the framebuffer console
make run       # serial console
```

Both disk modes create `src/build/root.img` on first boot and reuse it.
An existing disk keeps its installed userland and logo. Use a new filename
such as `make run-gui ROOT_IMAGE=src/build/second.img` for a fresh disk.
Back up any data you want to keep before `make root`, which can replace
the selected disk, or `make clean`, which removes `src/build/`.

## packages

The base system includes `pkg` and `sysupgrade`. The shell screenshot shows
the optional `fetch` package. Port sources, package recipes, the archive
builder, repository server and publishing tools live in the separate
[`fossa64-repo`](https://github.com/uriyovsiannikov/fossa64-repo) checkout.
The base system builds without it.

```sh
git clone https://github.com/uriyovsiannikov/fossa64-repo.git "$HOME/fossa64-repo"
make -C "$HOME/fossa64-repo" FOSSA64_SRC="$PWD" list
make -C "$HOME/fossa64-repo" FOSSA64_SRC="$PWD" fetch
```

The optional `make run-weston` target uses fonts and libraries from
`$HOME/fossa64-repo`. Set `FOSSA64_REPO` to use another directory.

## source map

- `src/kernel/` contains the kernel, drivers, filesystems and networking.
- `src/user/` contains init, the shell, utilities, the runtime and Weston.
- `src/include/` holds the kernel and userspace ABI headers.
- `src/tools/` contains the build and image creation tools.
- `tests/` holds boot, storage, installer and policy checks.
- `src/build/` contains generated files, disk images and logs.

## license

Project code is available under the [BSD 2-Clause license](LICENSE). Vendored
and third-party components retain their respective licenses.
