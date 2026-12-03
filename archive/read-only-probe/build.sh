#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PKG_DIR=$(cd "$SCRIPT_DIR/../.." && pwd)
SYSROOT_LIB=${PILOT_A6700_LIB_DIR:-"$HOME/a6700-qemu/runtime/analysis/menu-root/lib"}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
OUT_SO="$PKG_DIR/archive/sd-stage1-package/pilot/pilot_precapture_probe.so"

if [ ! -f "$SYSROOT_LIB/libc.so.6" ] || [ ! -f "$SYSROOT_LIB/libpthread.so.0" ]; then
    echo "ERROR: A6700 glibc 2.25 target libraries not found in $SYSROOT_LIB" >&2
    exit 1
fi

TMP=$(mktemp -d /tmp/a6700-precap-stage1.XXXXXX)
trap 'rm -rf "$TMP"' EXIT

echo "=== 1. Running Host Unit Test (x86_64) ==="
gcc -std=c11 -O2 -Wall -Wextra -Werror -DPROBE_HOST_TEST \
    "$SCRIPT_DIR/pilot_precapture_probe.c" "$SCRIPT_DIR/test_host_probe.c" \
    -lpthread -o "$TMP/test_host_probe"
"$TMP/test_host_probe" > "$TMP/host_test.out"
grep -q "HOST_UNIT_TEST_PASS (writes=0)" "$TMP/host_test.out"
echo "Host unit test PASSED (0 writes verified)."

echo "=== 2. Building AArch64 Pilot Module (.so) against A6700 glibc 2.25 ==="
mkdir -p "$(dirname "$OUT_SO")"
"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector \
    -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/pilot_precapture_probe.c" -o "$TMP/probe.o"

"$CC" -shared -nostdlib -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -Wl,-soname,pilot_precapture_probe.so \
    -Wl,--version-script="$SCRIPT_DIR/exports.map" \
    -L"$SYSROOT_LIB" \
    -o "$OUT_SO" "$TMP/probe.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

echo "=== 3. Binary Verification ==="
readelf -h "$OUT_SO" | grep -q "AArch64"
if readelf -d "$OUT_SO" | grep -q "TEXTREL"; then
    echo "ERROR: TEXTREL detected!" >&2
    exit 1
fi

echo "-- Exported dynamic symbols --"
readelf --dyn-syms -W "$OUT_SO" | awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND" {print $8}'
EXP_COUNT=$(readelf --dyn-syms -W "$OUT_SO" | awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND"' | wc -l)
if [ "$EXP_COUNT" -ne 1 ]; then
    echo "ERROR: Expected exactly 1 exported symbol (pilot_module_init), got $EXP_COUNT" >&2
    exit 1
fi

echo "-- NEEDED libraries --"
readelf -d "$OUT_SO" | grep NEEDED

echo "-- Required GLIBC symbol versions (must be <= GLIBC_2.25) --"
BAD_VER=$(readelf -V "$OUT_SO" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u | awk -F. '$2 > 25 {print}')
readelf -V "$OUT_SO" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u
if [ -n "$BAD_VER" ]; then
    echo "ERROR: Incompatible GLIBC version required: $BAD_VER" >&2
    exit 1
fi

sha256sum "$OUT_SO"
stat -c 'size_bytes=%s' "$OUT_SO"
echo "STAGE1_BUILD_AND_VERIFY_OK"
