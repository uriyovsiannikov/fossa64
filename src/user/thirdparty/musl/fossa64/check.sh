#!/bin/sh
set -eu
mkdir -p src/build/musl-check
src/build/musl/sysroot/bin/musl-gcc -Werror -fsyntax-only -x c - <<'C'
#if !defined(__Fossa64__) || !defined(FOSSA64)
#error missing Fossa64 target definitions
#endif
#include <sys/opensillicon.h>
#include <sys/fossa64.h>
C
python3 src/user/thirdparty/musl/fossa64/check.py
MUSL_CHECK_SHARED=1 python3 src/user/thirdparty/musl/fossa64/check.py
