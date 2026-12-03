#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PKG_DIR=$(cd "$SCRIPT_DIR/../.." && pwd)
REPO_DIR=$(cd "$PKG_DIR/.." && pwd)
UPSTREAM_UI="$REPO_DIR/.agent-temp/2026-11-26-a6700-precapture-re/pilot-v021-upstream"
SYSROOT_LIB=${PILOT_A6700_LIB_DIR:-"$HOME/a6700-qemu/runtime/analysis/menu-root/lib"}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
OUT_DIR="$PKG_DIR/archive/sd-stage2-package/pilot"
OUT_CTRL="$OUT_DIR/pilot_precapture_ctrl.so"
OUT_UI="$OUT_DIR/pilot_menu_ui.so"

if [ ! -f "$SYSROOT_LIB/libc.so.6" ] || [ ! -f "$SYSROOT_LIB/libpthread.so.0" ]; then
    echo "ERROR: A6700 glibc 2.25 target libraries not found in $SYSROOT_LIB" >&2
    exit 1
fi

TMP=$(mktemp -d /tmp/a6700-precap-stage2.XXXXXX)
trap 'rm -rf "$TMP"' EXIT

echo "=== 1. Running Host Unit & Fault-Injection Tests (ASan + UBSan) ==="
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DSTAGE2_HOST_TEST \
    "$SCRIPT_DIR/pilot_precapture_ctrl.c" "$SCRIPT_DIR/test_host_ctrl.c" \
    -lpthread -o "$TMP/test_host_ctrl"
"$TMP/test_host_ctrl"

echo "=== 2. Building AArch64 pilot_precapture_ctrl.so (A6700 glibc 2.25) ==="
mkdir -p "$OUT_DIR"
"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector \
    -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
    -c "$SCRIPT_DIR/pilot_precapture_ctrl.c" -o "$TMP/ctrl.o"

"$CC" -shared -nostdlib -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -Wl,-soname,pilot_precapture_ctrl.so \
    -Wl,--version-script="$SCRIPT_DIR/exports.map" \
    -L"$SYSROOT_LIB" \
    -o "$OUT_CTRL" "$TMP/ctrl.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

echo "=== 3. Building Official pilot_menu_ui.so (A6700 glibc 2.25) ==="
"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector \
    -fPIC -fvisibility=hidden -Wall -Wextra -Werror -Wno-array-bounds \
    -I "$UPSTREAM_UI/patch" \
    -c "$UPSTREAM_UI/modules/menu_ui/pilot_menu_ui.c" \
    -o "$TMP/pilot_menu_ui.o"

"$CC" -shared -nostdlib -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -Wl,-soname,pilot_menu_ui.so \
    -L"$SYSROOT_LIB" \
    -o "$OUT_UI" "$TMP/pilot_menu_ui.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

echo "=== 4. ELF & ABI Verification ==="
for so in "$OUT_CTRL" "$OUT_UI"; do
    echo "--- Checking $(basename "$so") ---"
    readelf -h "$so" | grep -q "AArch64"
    if readelf -d "$so" | grep -q "TEXTREL"; then
        echo "ERROR: TEXTREL detected in $so!" >&2
        exit 1
    fi
    readelf -d "$so" | grep NEEDED
    BAD_VER=$(readelf -V "$so" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u | awk -F. '$2 > 25 {print}')
    readelf -V "$so" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u
    if [ -n "$BAD_VER" ]; then
        echo "ERROR: Incompatible GLIBC version in $so: $BAD_VER" >&2
        exit 1
    fi
done

EXP_COUNT=$(readelf --dyn-syms -W "$OUT_CTRL" | awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND"' | wc -l)
if [ "$EXP_COUNT" -ne 1 ]; then
    echo "ERROR: Expected exactly 1 exported symbol in pilot_precapture_ctrl.so, got $EXP_COUNT" >&2
    exit 1
fi

cat > "$OUT_DIR/modules.example.json" <<'EOF'
{
  "modules": [
    "pilot_menu_ui.so",
    "pilot_precapture_ctrl.so"
  ]
}
EOF

(cd "$OUT_DIR" && sha256sum pilot_menu_ui.so pilot_precapture_ctrl.so modules.example.json > SHA256SUMS.txt)
cat "$OUT_DIR/SHA256SUMS.txt"
stat -c '%n %s bytes' "$OUT_UI" "$OUT_CTRL"
echo "STAGE2_BUILD_AND_VERIFY_OK"
