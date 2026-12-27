#!/bin/bash
set -euo pipefail
root=$(realpath ../../..)
port=$root/src/user/weston
cc=$root/src/build/musl/sysroot/bin/musl-gcc
w=weston-10.0.1
wl=wayland-1.21.0
flags=(-std=gnu11 -D_GNU_SOURCE= -O2 -ffunction-sections -fdata-sections -fno-stack-protector
 -Igen -I"$root/src/kernel/tty/font" -I"$root/src/include" -I"$wl/src" -Iffi/include -Ipixman-0.42.2/pixman -Ipix/pixman
 -Ilibxkbcommon-1.5.0/include -I"$w" -I"$w/include" -I"$w/libweston" -I"$w/compositor")
sources=("$wl"/src/{wayland-util,wayland-os,wayland-server,wayland-client,connection,event-loop,wayland-shm}.c
 gen/*-protocol.c "$w"/shared/{matrix,config-parser,file-util,os-compatibility,shell-utils,xalloc,signal}.c
 "$w"/desktop-shell/*.c "$w"/compositor/text-backend.c
 "$w"/kiosk-shell/*.c "$w"/libweston/backend-headless/headless.c "$port"/*.c)
for dir in libweston libweston-desktop; do
 while read -r file; do sources+=("$w/$dir/$file"); done < <(sed -n "/^srcs_lib\(weston\|desktop\) = \[/,/^\]/s/^[[:space:]]*'\([^']*\.c\)',/\1/p" "$w/$dir/meson.build")
done
printf '%s\0' "${sources[@]}" | xargs -0 -P 10 -n1 bash -c 'src=${!#}; "${@:1:$#-1}" -c "$src" -o "obj/${src##*/}.o"' _ "$cc" "${flags[@]}"
objects=()
for src in "${sources[@]}"; do objects+=("obj/${src##*/}.o"); done
# --gc-sections must retain both halves of musl's crti/crtn routines.
sed 's/\*(.text .text.\*)/*(.text .text.*) KEEP(*(.init)) KEEP(*(.fini))/' "$root/src/user/thirdparty/musl/opensillicon/linker.ld" >gen/weston.ld
"$cc" -static -no-pie -Wl,--gc-sections,--build-id=none,-T,gen/weston.ld "${objects[@]}" pix/pixman/libpixman-1.a xkb/libxkbcommon.a ffi/.libs/libffi.a -o weston
