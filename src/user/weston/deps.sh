#!/bin/sh
set -eu
build=$PWD/src/build/weston
cc=$PWD/src/build/musl/sysroot/bin/musl-gcc
cd "$build"
export CFLAGS="-O2 -ffunction-sections -fdata-sections -fno-stack-protector -std=gnu11"
cat >cross.ini <<CROSS
[binaries]
c = '$cc'
ar = 'ar'
strip = 'strip'
[host_machine]
system = 'opensillicon'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
[properties]
needs_exe_wrapper = true
CROSS
mkdir -p ffi
if [ ! -f ffi/.libs/libffi.a ] || [ ../musl/sysroot/lib/libc.a -nt ffi/.libs/libffi.a ]; then
 (cd ffi && CC="$cc -U__linux__" ../libffi-3.4.4/configure --host=x86_64-linux-musl --build=x86_64-linux-gnu --disable-shared --disable-docs --disable-exec-static-tramp && make -j8)
fi
setup() {
 out=$1 src=$2
 shift 2
 meson setup "$out" "$src" --cross-file cross.ini --default-library static --buildtype release "$@"
}
setup pix pixman-0.42.2 -Dtests=disabled -Dgtk=disabled -Dlibpng=disabled -Dopenmp=disabled
ninja -C pix pixman/libpixman-1.a
setup xkb libxkbcommon-1.5.0 -Denable-x11=false -Denable-tools=false -Denable-docs=false -Denable-wayland=false -Denable-xkbregistry=false
ninja -C xkb libxkbcommon.a
