#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../../../.." && pwd)
build="$root/src/build/musl"
source="$root/src/user/thirdparty/musl"
port="$root/src/user/thirdparty/musl/fossa64"
mkdir -p "$build/source" "$build/obj"
exec 9>"$build/.build.lock"
flock 9
# preserve timestamps so repeated builds remain incremental
tar -C "$source" --exclude=./fossa64 -cf - . | tar -C "$build/source" -xf -
# Use two reserved stat words for the BSD creation timestamp.
sed -i 's/long __unused\[3\];/struct timespec st_birthtim; long __unused[1];/' "$build/source/arch/x86_64/bits/stat.h"
sed -i 's/long __unused\[3\];/long st_birthtime_sec, st_birthtime_nsec, __unused[1];/' "$build/source/arch/x86_64/kstat.h"
sed -i '/\.st_ctim.tv_nsec = kst.st_ctime_nsec,/a\
        .st_birthtim = { kst.st_birthtime_sec, kst.st_birthtime_nsec },
' "$build/source/src/stat/fstatat.c"
# in shared libc _DYNAMIC belongs to libc, not the main TLS image
sed -i 's/if (phdr->p_type == PT_DYNAMIC/if (!aux[AT_BASE] \&\& phdr->p_type == PT_DYNAMIC/' "$build/source/src/env/__init_tls.c"
cp -p "$port/include/sys/icmp.h" "$build/source/include/sys/icmp.h"
cp -p "$port/include/sys/fossa64.h" "$build/source/include/sys/fossa64.h"
cp -p "$port/include/sys/sysctl.h" "$build/source/include/sys/sysctl.h"
cp -p "$port/overlay/getloadavg.c" "$build/source/src/legacy/getloadavg.c"
cp -p "$port/overlay/getrlimit.c" "$build/source/src/misc/getrlimit.c"
cp -p "$port/overlay/openpty.c" "$build/source/src/misc/openpty.c"
cp -p "$port/overlay/uname.c" "$build/source/src/misc/uname.c"
cp -p "$port/overlay/resolvconf.c" "$build/source/src/network/resolvconf.c"
cp -p "$port/overlay/syscall_arch.h" "$build/source/arch/x86_64/syscall_arch.h"
cp -p "$port/overlay/fossa64.c" "$port/overlay/thread.c" "$port/overlay/network.c" "$port/overlay/sysctl.c" "$port/overlay/icmp_echo.c" "$port/overlay/native_control.c" "$build/source/src/misc/"
mkdir -p "$build/source/src/misc/x86_64"
cp -p "$port/overlay/raw.s" "$port/overlay/cp.s" "$build/source/src/misc/x86_64/"
# these Linux assembly entry points bypass syscall_arch.h
for name in syscall_cp __set_thread_area clone __unmapself; do
 rm -f "$build/source/src/thread/x86_64/$name.s"
done
# thread.c supplies both native entry points. removing the architecture
# assembly otherwise exposes musl's generic ENOSYS definitions as duplicates
rm -f "$build/source/src/thread/clone.c" "$build/source/src/thread/__set_thread_area.c"
# archive membership must also drop removed generic objects on incremental builds
rm -f "$build/obj/lib/libc.a"
cp -p "$port/overlay/unmapself.S" "$build/source/src/thread/x86_64/__unmapself.S"
# return ENOSYS through musl's errno conversion, rather than a Linux trap
rm -f "$build/source/src/process/x86_64/vfork.s"
cat > "$build/source/src/process/x86_64/vfork.c" <<'C'
#include <errno.h>
#include <unistd.h>
pid_t vfork(void) { errno=ENOSYS; return -1; }
C
# the kernel validates the exact native restorer instruction sequence
cp -p "$port/overlay/restore.s" "$build/source/src/signal/x86_64/restore.s"
cd "$build/obj"
if [ ! -f config.mak ] || [ "$port/build.sh" -nt config.mak ]; then
 AR="${AR:-ar}" RANLIB="${RANLIB:-ranlib}" CC="${CC:-gcc}" CFLAGS="-DFOSSA64 -O2 -mno-red-zone -fno-stack-protector -I$root/src/include" \
  ../source/configure --target=x86_64 --enable-wrapper=gcc --disable-shared \
   --prefix="$build/sysroot" > configure.log
fi
# upstream musl does not track headers outside its source tree. the native
# adapters must be recompiled when their shared kernel ABI changes
cat > fossa64-abi.mk <<EOF
\$(ALL_OBJS) \$(AOBJS): config.mak
obj/src/mman/shm_open.lo obj/src/conf/sysconf.lo obj/src/network/sendmmsg.lo obj/src/network/recvmmsg.lo obj/src/misc/openpty.lo obj/src/misc/fossa64.lo obj/src/misc/thread.lo obj/src/misc/network.lo obj/src/misc/sysctl.lo obj/src/legacy/getloadavg.lo obj/src/misc/uname.lo obj/src/misc/getrlimit.lo obj/src/misc/icmp_echo.lo obj/src/misc/native_control.lo obj/src/thread/x86_64/__unmapself.lo obj/src/network/resolvconf.lo: $(printf '%s ' "$root"/src/include/abi/*.h)
EOF
make -f Makefile -f fossa64-abi.mk -j"${JOBS:-4}" > build.log 2>&1 || { tail -60 build.log; exit 1; }
make install > install.log 2>&1
# always start from musl's original specs, even if make install skipped them
sed \
  -e '1i%rename cpp old_cpp\n\n*cpp:\n-D__Fossa64__ -DFOSSA64 %(old_cpp)\n' \
  -e 's@-dynamic-linker /lib/ld-musl-x86_64.so.1@-dynamic-linker /libexec/ld-fossa64.so.1 --hash-style=both -z now -z noexecstack@' \
  -e '/^\*cc1:$/ { n; s/^/-mno-red-zone %{!static:%{!fno-pic:%{!fno-pie:-fPIC}}} /; }' \
  lib/musl-gcc.specs > "$build/sysroot/lib/musl-gcc.specs"
ln -sf libc.so.1 "$build/sysroot/lib/libc.so"
cp -R "$port/include/." "$build/sysroot/include/"

install -D -m 644 "$root/src/include/abi/sysctl.h" "$build/sysroot/include/abi/sysctl.h"
install -D -m 644 "$root/src/include/abi/pcc.h" "$build/sysroot/include/abi/pcc.h"
install -D -m 644 "$root/src/include/abi/fcntl.h" "$build/sysroot/include/abi/fcntl.h"
install -D -m 644 "$root/src/include/abi/time.h" "$build/sysroot/include/abi/time.h"
install -D -m 644 "$root/src/include/abi/dirent.h" "$build/sysroot/include/abi/dirent.h"
install -D -m 644 "$root/src/include/abi/inet.h" "$build/sysroot/include/abi/inet.h"
install -D -m 644 "$root/src/include/abi/socket.h" "$build/sysroot/include/abi/socket.h"
install -D -m 644 "$root/src/include/abi/unix_socket.h" "$build/sysroot/include/abi/unix_socket.h"
install -D -m 644 "$root/src/include/abi/hda.h" "$build/sysroot/include/abi/hda.h"
install -D -m 644 "$root/src/include/abi/icmp.h" "$build/sysroot/include/abi/icmp.h"
install -D -m 644 "$root/src/include/abi/ioctl.h" "$build/sysroot/include/abi/ioctl.h"
install -D -m 644 "$root/src/include/abi/framebuffer.h" "$build/sysroot/include/abi/framebuffer.h"
install -D -m 644 "$root/src/include/abi/input.h" "$build/sysroot/include/abi/input.h"
install -D -m 644 "$root/src/include/abi/power.h" "$build/sysroot/include/abi/power.h"
install -D -m 644 "$root/src/include/abi/uio.h" "$build/sysroot/include/abi/uio.h"
install -D -m 644 "$root/src/include/abi/poll.h" "$build/sysroot/include/abi/poll.h"
install -D -m 644 "$root/src/include/abi/exec.h" "$build/sysroot/include/abi/exec.h"
install -D -m 644 "$root/src/include/abi/process_info.h" "$build/sysroot/include/abi/process_info.h"
