<div align="center">
  <img src="other/logo.png" alt="Fossa64 logo" width="88">
  <h1>Fossa64</h1>
  <p>a small x86_64 operating system built from the ground up.</p>
  <img src="other/fossa64.png" alt="Fossa64 shell with the fetch package in QEMU" width="620">
</div>

Fossa64 is an experimental unix-like operating system with a modular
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

## optional Xfce desktop

the [Xfce and X.Org port](https://github.com/uriyovsiannikov/fossa64-repo/tree/main/ports/xfce)
lives in the packages repository. with that checkout at `~/fossa64-repo`,
run `make run-xfce` to boot a disposable desktop in QEMU. set
`FOSSA64_REPO=/path/to/fossa64-repo` for another location.

`make xfce` builds one desktop package. `make xfce-iso`, `make xfce-check` and
`make xfce-pkg-check` build the live image, test the session and test
installation inside Fossa64. these targets leave `src/build/root.img` alone.

## source map

- `src/kernel/` - kernel, architecture code, drivers, filesystems, and networking.
- `src/user/` - init, shell, utilities, musl under `thirdparty/musl/`, and Weston.
- `src/include/` - kernel and userspace abi headers.
- `src/tools/` - image and filesystem build tools.
- `src/build/` - generated build artifacts.

## license

project code is available under the [bsd 2-clause license](LICENSE). vendored
and third-party components retain their respective licenses.
