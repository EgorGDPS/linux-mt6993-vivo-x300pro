#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the two Android programs of the fingerprint service: build.sh <output folder>
# No Android files needed: empty stand-ins with the right names satisfy the linker.
set -eu
cd "$(dirname "$0")"; O=${1:?output folder}; mkdir -p "$O"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
CC="${CROSS_COMPILE:-aarch64-linux-gnu-}gcc"
FL="-std=gnu17 -O2 -w -fno-stack-protector -ffreestanding -fno-builtin -fPIC"
LD="-nostdlib -Wl,-z,max-page-size=16384 -Wl,--build-id=none -s"
$CC $FL -c -o "$T/shim.o" shim.c; $CC $FL -c -o "$T/fphald.o" fphald.c
syms() { "${CROSS_COMPILE:-aarch64-linux-gnu-}nm" -u "$@" | awk '$1 == "U" && $2 !~ /^_GLOBAL_/ {print $2}' | sort -u; }
stub() {	# soname, symbols on standard input
	awk '{print "void " $1 "(void) {}"}' > "$T/s.c"; $CC -w -fno-builtin -ffreestanding -shared -fPIC -nostdlib -Wl,-soname,"$1" -o "$T/$1" "$T/s.c"
}
syms "$T/shim.o" "$T/fphald.o" | grep -vE '^(dl|TEEC_)' | stub libc.so
syms "$T/shim.o" "$T/fphald.o" | grep '^dl' | stub libdl.so
syms "$T/fphald.o" | grep '^TEEC_' | stub libMcClient.so
$CC $LD -shared -Wl,-soname,shim.so -o "$O/shim.so" "$T/shim.o" "$T/libc.so" "$T/libdl.so"
$CC $LD -pie -Wl,--dynamic-linker=/system/bin/linker64 -o "$O/fphald" "$T/fphald.o" "$T/libc.so" "$T/libdl.so" "$T/libMcClient.so"
