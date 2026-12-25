#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the helper library of the GPS service: build.sh <output folder>
# No Android files needed: an empty stand-in with the right name satisfies the linker.
set -eu
cd "$(dirname "$0")"; O=${1:?output folder}; mkdir -p "$O"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
CC="${CROSS_COMPILE:-aarch64-linux-gnu-}gcc -std=gnu17 -O2 -w -fno-stack-protector -ffreestanding -fno-builtin -fPIC"
$CC -I../../fingerprint/android -c -o "$T/shim.o" shim.c
"${CROSS_COMPILE:-aarch64-linux-gnu-}nm" -u "$T/shim.o" | awk '$1 == "U" && $2 !~ /^_GLOBAL_/ {print "void " $2 "(void) {}"}' > "$T/s.c"
$CC -shared -nostdlib -Wl,-soname,libc.so -o "$T/libc.so" "$T/s.c"
$CC -shared -nostdlib -Wl,-z,max-page-size=16384 -Wl,--build-id=none -s -Wl,-soname,shim.so -o "$O/shim.so" "$T/shim.o" "$T/libc.so"
