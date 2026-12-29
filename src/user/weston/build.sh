#!/bin/bash
set -euo pipefail
root=$PWD
port=$root/src/user/weston
build=$root/src/build/weston
mkdir -p "$build"
cd "$build"
while read -r hash path; do
 file=${path##*/}
 if [[ ! -f $file ]]; then
  curl -fsSL "https://deb.debian.org/debian/pool/main/$path" -o "$file.part"
  mv "$file.part" "$file"
 fi
 echo "$hash  $file" | sha256sum -c -
 tar xf "$file"
done < "$port/sources"
(cd "$root" && sh "$port/deps.sh")
patch --batch -p0 < "$port/native.patch"
patch --batch -p0 < "$port/color.patch"
patch --batch -p0 < "$port/cadence.patch"
patch --batch -p0 < "$port/dispatch.patch"
patch --batch -p0 < "$port/clients.patch"
w=weston-10.0.1
wl=wayland-1.21.0
mkdir -p gen/{libweston,linux} obj
cat >gen/config.h <<'CONFIG'
#define HAVE_ACCEPT4 1
#define DATADIR "/usr/share"
#define HAVE_MKOSTEMP 1
#define HAVE_POSIX_MEMALIGN 1
#define LIBWESTON_MODULEDIR "/lib/weston"
#define PACKAGE_VERSION "10.0.1"
#define PACKAGE_STRING "weston 10.0.1"
#define BUILD_ID "OpenSillicon"
#define WESTON_SHELL_CLIENT "weston-desktop-shell"
CONFIG
cp gen/config.h "$wl/config.h"
echo '#include "config.h"' >gen/git-version.h
sed 's/@WESTON_VERSION_MAJOR@/10/g;s/@WESTON_VERSION_MINOR@/0/g;s/@WESTON_VERSION_MICRO@/1/g;s/@WESTON_VERSION@/10.0.1/g' "$w/include/libweston/version.h.in" >gen/libweston/version.h
sed 's/@WAYLAND_VERSION_MAJOR@/1/g;s/@WAYLAND_VERSION_MINOR@/21/g;s/@WAYLAND_VERSION_MICRO@/0/g;s/@WAYLAND_VERSION@/1.21.0/g' "$wl/src/wayland-version.h.in" >gen/wayland-version.h
# Only numeric key codes, pixel formats and UAPI scalar types are needed.
cp /usr/include/linux/input-event-codes.h gen/linux/input.h
printf '#include <stdint.h>\ntypedef uint32_t __u32; typedef uint64_t __u64; typedef int32_t __s32;\n' >gen/linux/types.h
echo '#include <sys/ioctl.h>' >gen/linux/ioctl.h
sed 's/"drm.h"/<linux\/types.h>/' /usr/include/libdrm/drm_fourcc.h >gen/drm_fourcc.h
scan() {
 wayland-scanner server-header "$1" gen/"$2"-server-protocol.h
 wayland-scanner client-header "$1" gen/"$2"-client-protocol.h
 wayland-scanner public-code "$1" gen/"$2"-protocol.c
}
scan "$wl/protocol/wayland.xml" wayland
scan "$w/protocol/weston-desktop-shell.xml" weston-desktop-shell
for name in $(sed -n 's/^[[:space:]]*\([a-z0-9_]*\)_protocol_c,$/\1/p' "$w"/{libweston,libweston-desktop}/meson.build | tr _ -); do
 xml=$(find "$w/protocol" /usr/share/wayland-protocols -name "$name.xml" -print -quit)
 scan "${xml:?missing protocol $name}" "$name"
done
xkbcli compile-keymap --layout us >gen/us.xkb
xxd -i gen/us.xkb >gen/keymap.h
cat "$w/COPYING" "$wl/COPYING" libffi-3.4.4/LICENSE pixman-0.42.2/COPYING \
 libxkbcommon-1.5.0/LICENSE cairo-1.18.4/COPYING* >licenses.txt
bash "$port/compile.sh"
bash "$port/clients/build.sh"
