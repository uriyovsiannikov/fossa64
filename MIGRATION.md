# Moving to Fossa64

The kernel reports `Fossa64` as its OS type and `fossa64` as its default host
name. Update scripts that compare the output of `uname` or read `kern.ostype`.
The original OpenSillicon copyright notice remains in [LICENSE](LICENSE).

## Building and booting

Build from the repository root. The usual make targets produce these files.

| Target | Image in `src/build/` |
| --- | --- |
| `make iso` | `fossa64.iso` |
| `make live-iso` | `fossa64-live.iso` |
| `make pcc-iso` | `fossa64-pcc.iso` |
| `make pcc-native-iso` | `fossa64-pcc-native.iso` |
| `make pcc-disk-iso` | `fossa64-pcc-disk.iso` |
| `make pcc-native-disk-iso` | `fossa64-pcc-native-disk.iso` |

Point external launchers at the new image names. Old ISO files in an existing
build directory are stale. `make run-live` starts the Live image in QEMU
without attaching the normal writable disk. The README screenshot shows a
Live system with the optional `fetch` package installed.

The build converts [the logo](other/logo.png) into a framebuffer bitmap for
the kernel and init. The console name, Limine entries and installer use the
same system name independently of the bitmap.

## Existing installations

1. Upgrade the kernel and initramfs before installing programs linked for
   Fossa64. The old kernel cannot load the new interpreter path.
2. Install the matching runtime, including `/libexec/ld-fossa64.so.1` and
   `/lib/libc.so.1`, before replacing dynamic commands. The
   [runtime linker](src/user/rtld/README.md) explains the loading checks.
3. Keep the existing GPT type GUIDs, partition UUIDs and SilliconFS data.
   A fresh EFI partition carries the FAT volume label `FOSSA64` and the
   Limine menu entry `Fossa64`. Updates preserve an existing volume label and
   [dual-boot menu](src/user/scinstall/DUAL_BOOT.md), including the exact
   historical OpenSillicon entry for the same root UUID.

The new kernel loads an older executable with
`/libexec/ld-opensillicon.so.1` in its ELF interpreter field using the new
loader when present. Only an old executable can use the old loader when
the new path is absent. An invalid new loader fails the normal checks.

## Source and policy compatibility

- The musl port now lives in `src/user/thirdparty/musl/fossa64/`. Include
  `<sys/fossa64.h>`. The original `<sys/opensillicon.h>` forwards to it.
- The `musl-gcc` wrapper and TinyCC both define `__Fossa64__` and `FOSSA64`.
  TinyCC also defines `__OpenSillicon__` and `OPEN_SILLICON` for existing
  programs.
- New syscall policies use the ELF note owner `Fossa64` and the section
  `.note.fossa64.psc`. Both link scripts retain `.note.opensillicon.psc`.
  The verifier checks the old owner `OpenSillicon` under the same rules.
  Combining the two owners cannot bypass the single-policy limit.
- miniJVM accepts the new `-Dfossa64.profile` properties and
  `FOSSA64_JVM_PROFILE` environment variables, including their methods
  and log settings. Old `-Dopensillicon.profile` and
  `OPEN_SILLICON_JVM_PROFILE` spellings remain available.
- The htop build adapts its imported platform snapshot in the build
  directory. The source snapshot keeps its historical path and names.

## Release tooling

`SIGNING_KEY` and `PKG_PUBLISH_KEY` still override the local defaults.
The kernel package builder prefers `~/.config/fossa64/sysupgrade-signing.pem`
and the publisher prefers `~/.ssh/fossa64_pkg_publish`. Each can use the
corresponding old path, `~/.config/opensillicon/sysupgrade-signing.pem` or
`~/.ssh/opensillicon_pkg_publish`, if its new key is absent. The deployed
package repository remains under `/opt/opensillicon-pkg` on the server.

## Checks

`make rtld-check` exercises both interpreter names on a disposable disk.
`make dual-check` validates the ESP, installs onto a synthetic GPT disk
and boots it under QEMU. `make check-pcc` tests both ELF note owners.
