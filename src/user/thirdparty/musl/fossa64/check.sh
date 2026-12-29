#!/bin/sh
set -eu
mkdir -p src/build/musl-check
python3 src/user/thirdparty/musl/fossa64/check.py
MUSL_CHECK_SHARED=1 python3 src/user/thirdparty/musl/fossa64/check.py
