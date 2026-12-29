#!/bin/sh
# Use the same native syscall and thread adapters as the base system, but
# include musl's dlopen and DSO TLS support in the desktop ISO interpreter.
set -eu
root=$PWD
port=$root/src/user/xfce
cd src/build/xfce
mkdir -p runtime/source runtime/obj
cp -a ../musl/source/. runtime/source/
cd runtime
patch --batch -d source -p1 < "$port/loader.patch"
patch --batch -d source -p1 < "$port/desktop.patch"
cd obj
CC="${CC:-gcc}" CFLAGS="-DFOSSA64 -O2 -mno-red-zone -fno-stack-protector -I$root/src/include" \
    ../source/configure --target=x86_64 --disable-static >configure.log
make -j"${JOBS:-8}" lib/libc.so >build.log 2>&1 || { tail -20 build.log; exit 1; }
strip -o ../../ld-fossa64.so.1 lib/libc.so
