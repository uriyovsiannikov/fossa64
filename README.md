<div align="center">
  <img src="other/logo.png" alt="logo" width="88">
  <h1>opensillicon</h1>
  <p>a small x86_64 operating system built from the ground up.</p>
  <img src="other/screenshot2.png" alt="shell" width="620">
</div>

opensillicon is an experimental unix-like operating system with a modular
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

on a linux x86_64 host, install gcc, gnu binutils, gnu make, py3, qemu-x86 and `xorriso`, then run:

```sh
make
make root      # build the root filesystem
make run-gui   # graphical display
```

## Weston on Wayland

The optional Weston 10.0.1 port runs the upstream desktop shell on libweston
with an OpenSillicon console frontend. Pixman renders one XRGB8888 output.
Pixman draws into a shared memory buffer. The console accepts up to 64
damaged rectangles per ioctl and copies them into the firmware framebuffer.
Larger batches trigger a full buffer copy. If shared presentation is unavailable,
Weston can still submit individual rectangles.
The regular root image and TinyX session are unchanged.

On the Linux build host also install Bash, curl, patch, tar with gzip and xz,
Meson, Ninja, pkg-config, Bison, xxd, Linux UAPI and libdrm headers, wayland-scanner,
wayland-protocols, xkbcli and xkeyboard-config. The first build downloads
the tarballs listed in [sources](src/user/weston/sources) from Debian and
checks SHA-256 before extraction. For offline builds place those archives
in `src/build/weston/` first.

```sh
make weston           # compositor and two static clients in src/build/weston/
make weston-i915-iso  # src/build/weston/i915.iso for the Arrow Lake-P laptop
make weston-package   # src/build/weston/weston-10.0.1.spkg
make weston-check     # QEMU test with the normal unprivileged console shell
make run-weston       # boot the separate minimal ISO in a graphical QEMU window
```

At the guest prompt run `weston` and click the terminal icon at the top
left. Try `uname -a` or `ls /usr/bin` in the terminal. Type `exit` to close
the terminal. F12 closes Weston and restores the console.

The optional Intel ISO starts at the same shell. Its first entry requests
3120×2080 from firmware and reads the display registers. The second enables
experimental AUX transactions. The third disables i915 and requests 1024×768.
The fourth scans the Intel graphics page table read-only and requests
3120×2080. It can take longer to boot. Run `pciconf -g` before `weston` to see the boot report. When the measured
frame rate matches the panel timing, Weston uses it for the Wayland output
and repaint timer. Otherwise it retains its 60 Hz default. The message
`weston: scanout frame counter active` means Weston also checks for a new
frame after each shared presentation. If the counter stops advancing,
Weston falls back to the timer. Rendering and copying still use the CPU. See the [Intel driver notes](src/kernel/drivers/gpu/i915/README.md).

![OpenSillicon running Weston and its terminal in QEMU](other/weston.png)

* `weston --demo` opens the software RGB triangle. Click the launcher to
  add a terminal and drag the windows by their title bars as shown above.
* `weston -- weston-terminal` starts a session tied to the terminal's lifetime.
  Substitute another Wayland program and its arguments after `--` as needed.
* `weston --kiosk --demo` runs the demo in the fullscreen kiosk shell.

The port uses poll, monotonic deadlines, native PTYs, an embedded US keymap
and Unix sockets with SCM_RIGHTS under `/tmp/weston-<uid>`. Clients share
pixels using BSD-style `shm_open(SHM_ANON, O_RDWR, 0600)`, `ftruncate` and
`MAP_SHARED` on OpenSillicon ABI 33. Pools support ARGB8888 and XRGB8888
up to 64 MiB. Unmap whole views before shrinking. Regular disk files still
use a copy path in the server. General file-backed shared mappings, DRM,
OpenGL, Xwayland and a web browser are outside this build.

The check clicks the launcher, runs commands through the terminal PTY,
tests `exit` and F12, then uses `weston --check` to verify a second session,
pool growth, a frame callback and the rendered triangle's center pixel.
See `src/build/weston/terminal.ppm`, `frame.ppm` and `serial.log`.

## NVMe storage

The x86_64 kernel probes PCIe NVMe controllers at boot. It exposes namespace
1 on up to four controllers as `/dev/nvme0n1` through `/dev/nvme3n1`.
GPT partitions use names such as `/dev/nvme0n1p2`. The current driver
supports 512-byte and 4096-byte logical sectors without metadata, polls
one command at a time and transfers up to 4 KiB per command. Pass
`nvme=off` on the kernel command line to skip this probe.

Run `make nvme-check` with QEMU and OVMF installed to boot temporary
copies of the root image at both sector sizes. The test checks for init
on the serial console and a persisted boot log on each virtual disk.

Build the Live USB image with `make live-iso`. Choose OpenSillicon Live
to inspect `/tmp/btlog.log` and `blkconf -l`. The whole-disk installer replaces
all partitions. For a disk shared
with another OS, use the [prepared dual boot mode](src/user/scinstall/DUAL_BOOT.md).
Back up the disk before changing partitions.

## source map

- `src/kernel/` - kernel, architecture code, drivers, filesystems, and networking.
- `src/user/` - init, shell, utilities, musl under `thirdparty/musl/`, and xorg components.
- `src/include/` - kernel and userspace abi headers.
- `src/tools/` - image and filesystem build tools.
- `src/build/` - generated build artifacts.

## license

project code is available under the [bsd 2-clause license](LICENSE). vendored
and third-party components retain their respective licenses.
