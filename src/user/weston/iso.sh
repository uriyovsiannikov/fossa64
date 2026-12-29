#!/bin/sh
set -eu
module=$1 firmware=$2 notice=$3 pnvm=$4
shift 4
d=src/build/weston
iso=$d/iso
mkdir -p "$iso/EFI/BOOT" "$iso/boot"
python3 src/tools/packers/mksilliconfs.py "$d/root.img" --inodes 1024 --reserve-mib 32 --size-from "$d"/stage/usr/bin/* "$d"/stage/usr/share/weston/* "$@" \
 ${module:+"$module" "$firmware" "$notice"} ${pnvm:+"$pnvm"} $PSC_POLICIES
set -- --coreutils "$@"
for policy in $PSC_POLICIES; do
 set -- --pcc-policy "$policy" "$@"
done
src/build/populate_root "$d/root.img" src/build/init.elf src/build/shell.elf --weston-stage "$d/stage" --service src/user/init/console.conf --runtime \
 src/build/ld-fossa64.so.1 src/build/musl/sysroot/lib/libc.so.1 src/build/rescue-sh.elf \
 ${module:+--module "$module" --iwl-firmware "$firmware" "$notice"} ${pnvm:+--iwl-pnvm "$pnvm"} \
 "$@"
cp src/limine/BOOTX64.EFI "$iso/EFI/BOOT/"
cp src/limine/limine-uefi-cd.bin src/build/kernel.elf src/build/initramfs.cpio "$d/root.img" "$iso/boot/"
cat >"$iso/limine.conf" <<'CONF'
timeout: 0
/Weston check
 protocol: limine
 path: boot():/boot/kernel.elf
 module_path: boot():/boot/initramfs.cpio
 module_string: initramfs
 module_path: boot():/boot/root.img
 module_string: live-root
 resolution: 1024x768x32
CONF
xorriso -as mkisofs -R -r -J --efi-boot boot/limine-uefi-cd.bin -efi-boot-part \
 --efi-boot-image --protective-msdos-label "$iso" -o "$d/check.iso"
