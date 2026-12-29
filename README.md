<div align="center">
  <img src="other/logo.png" alt="Fossa64 logo" width="88">
  <h1>Fossa64</h1>
  <p>a small x86_64 operating system built from the ground up.</p>
  <img src="other/fossa64.png" alt="Fossa64 shell with the fetch package in QEMU" width="620">
</div>

Fossa64 is an experimental unix-like operating system with a modular
monolithic kernel and a native userspace.

See the [Fossa64 migration guide](MIGRATION.md) for image names and compatibility with existing installations.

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

## Experimental proof-carrying code

`make run-pcc` boots the interpreter. `make run-pcc-native` boots the
[verified x86-64 Ethernet filter](src/kernel/net/core/PCC.md) and seals
module loading after driver setup. Run `netconf -p` in the guest to see
the selected engine, execution bound and packet counts.

All fresh guest images include [syscall policies](src/kernel/core/pcc/README.md).
Try `pccrun -d mkdir,unlink pccrun -s` to see the inherited restrictions.
The kernel also verifies embedded ELF policies before starting the program.

## source map

- `src/kernel/` - kernel, architecture code, drivers, filesystems, and networking.
- `src/user/` - init, shell, utilities, musl under `thirdparty/musl/`, and xorg components.
- `src/include/` - kernel and userspace abi headers.
- `src/tools/` - image and filesystem build tools.
- `src/build/` - generated build artifacts.

## license

project code is available under the [bsd 2-clause license](LICENSE). vendored
and third-party components retain their respective licenses.
