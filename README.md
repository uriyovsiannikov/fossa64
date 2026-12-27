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

The optional Weston 10.0.1 port runs the upstream kiosk shell on libweston
with an OpenSillicon console frontend. Pixman renders one XRGB8888 output.
The adapted headless backend presents damaged rectangles to the framebuffer.
The regular root image and TinyX session are unchanged.

On the Linux build host also install Bash, curl, patch, tar with gzip and xz,
Meson, Ninja, Bison, xxd, Linux UAPI and libdrm headers, wayland-scanner,
wayland-protocols, xkbcli and xkeyboard-config. The first build downloads
the tarballs listed in [sources](src/user/weston/sources) from Debian and
checks SHA-256 before extraction. For offline builds place those archives
in `src/build/weston/` first.

```sh
make weston           # static guest executable in src/build/weston/weston
make weston-package   # src/build/weston/weston-10.0.1.spkg
make weston-check     # QEMU test with the normal unprivileged console shell
make run-weston       # boot the separate minimal ISO in a graphical QEMU window
```

At the guest prompt run `weston --demo`. A teal disk with a thin ring
should appear. F12 closes the session and restores the console.
Use `weston -- program [args...]` to start a native client with the
session environment. For example, `weston -- weston --client` launches
the demo through exec. Plain `weston` waits for clients on
`/tmp/weston-<uid>/wayland-0` and initially shows a black background.

The port uses poll and monotonic deadlines, Unix sockets with SCM_RIGHTS,
and an embedded US keyboard map. OpenSillicon musl only maps anonymous
memory. Clients must write pixels to a seekable regular file before
committing a buffer. The server copies the pixels before rendering and
supports ARGB8888 and XRGB8888 pools up to 64 MiB. Clients expecting
file-backed MAP_SHARED need adaptation. There is no DRM, GL, Xwayland
or desktop panel in this build.

The check samples the actual QEMU screen in `src/build/weston/frame.ppm`,
sends F12, then runs `weston --check` to verify a second session, pool
resize, frame callback and compositor pixel. See `src/build/weston/serial.log`.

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
