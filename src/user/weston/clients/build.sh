#!/bin/bash
set -euo pipefail
root=$(realpath ../../..)
port=$root/src/user/weston
cc=$root/src/build/musl/sysroot/bin/musl-gcc
w=weston-10.0.1
wl=wayland-1.21.0
prefix=$FOSSA64_REPO/build/x11/prefix
flags=(-std=gnu11 -D_GNU_SOURCE= -O2 -ffunction-sections -fdata-sections -fno-stack-protector
 -Igen -I"$root/src/include" -I"$wl/src" -I"$wl/cursor" -Ipixman-0.42.2/pixman -Ipix/pixman
 -Ilibxkbcommon-1.5.0/include -I"$w" -I"$w/include" -I"$w/clients"
 -Icairo/src -Icairo-1.18.4/src -I"$prefix/include" -I"$prefix/include/freetype2"
 -I"$FOSSA64_REPO/ports/twm/deps/libz" '-DBINDIR="/usr/bin"')
sources=("$wl"/cursor/{wayland-cursor,xcursor}.c
 "$w"/shared/{cairo-util,image-loader,frame,option-parser}.c
 "$w"/clients/window.c "$port/clients/native.c")
mkdir -p client-obj
printf '%s\0' "${sources[@]}" "$w"/clients/{desktop-shell,terminal}.c |
 xargs -0 -P 8 -n1 bash -c 'src=${!#}; "${@:1:$#-1}" -c "$src" -o "client-obj/${src##*/}.o"' _ "$cc" "${flags[@]}"
objects=(obj/{wayland-util,wayland-client,wayland-os,connection,config-parser,file-util,xalloc,matrix}.c.o obj/*-protocol.c.o)
for src in "${sources[@]}"; do objects+=("client-obj/${src##*/}.o"); done
for client in desktop-shell terminal; do
 "$cc" -static -no-pie -Wl,--gc-sections,--build-id=none,-T,gen/weston.ld,--wrap=cairo_select_font_face \
  "client-obj/$client.c.o" "${objects[@]}" cairo/src/libcairo.a "$prefix"/lib/{libpng16,libfreetype}.a \
  "$FOSSA64_REPO/build/libz/libz.a" pix/pixman/libpixman-1.a xkb/libxkbcommon.a ffi/.libs/libffi.a -o "weston-$client"
done
