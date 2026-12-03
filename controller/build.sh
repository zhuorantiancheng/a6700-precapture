#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PKG_DIR=$(cd "$SCRIPT_DIR/.." && pwd)
SYSROOT_LIB=${PILOT_A6700_LIB_DIR:-"$HOME/a6700-qemu/runtime/analysis/menu-root/lib"}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
OUT_DIR="$PKG_DIR/sd-package/pilot"
OUT_CTRL="$OUT_DIR/pilot_precapture_ctrl.so"
UI_BUILD="$PKG_DIR/menu-ui/build.sh"
OUT_UI="$OUT_DIR/pilot_menu_ui.so"

if [ ! -f "$SYSROOT_LIB/libc.so.6" ] || [ ! -f "$SYSROOT_LIB/libpthread.so.0" ]; then
    echo "ERROR: A6700 glibc 2.25 target libraries not found in $SYSROOT_LIB" >&2
    exit 1
fi
if [ ! -f "$UI_BUILD" ]; then
    echo "ERROR: menu-ui build script not found at $UI_BUILD" >&2
    exit 1
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/a6700-precap-build.XXXXXX")
trap 'rm -f "$TMP/ctrl.o" "$TMP/test_host_s4"; rmdir "$TMP"' EXIT

echo "=== 1. Running Host Unit & Fault-Injection Tests (ASan + UBSan) ==="
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DSTAGE4_HOST_TEST \
    "$SCRIPT_DIR/pilot_precapture_ctrl.c" "$SCRIPT_DIR/test_host_s4.c" \
    -lpthread -o "$TMP/test_host_s4"
"$TMP/test_host_s4"

echo "=== 2. Building AArch64 Stage-4 pilot_precapture_ctrl.so (A6700 glibc 2.25) ==="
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

echo "=== 2b. Building AArch64 pilot_menu_ui.so (camera-language + in-camera [?] guide) ==="
bash "$UI_BUILD" "$OUT_UI"

echo "=== 3. ELF & ABI Verification ==="
readelf -h "$OUT_CTRL" | grep -q "AArch64"
if readelf -d "$OUT_CTRL" | grep -q "TEXTREL"; then
    echo "ERROR: TEXTREL detected!" >&2
    exit 1
fi
readelf -d "$OUT_CTRL" | grep NEEDED
BAD_VER=$(readelf -V "$OUT_CTRL" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u | awk -F. '$2 > 25 {print}')
readelf -V "$OUT_CTRL" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u
if [ -n "$BAD_VER" ]; then
    echo "ERROR: Incompatible GLIBC version: $BAD_VER" >&2
    exit 1
fi
EXPORTS=$(readelf --dyn-syms -W "$OUT_CTRL" |
    awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND" {print $8}' |
    LC_ALL=C sort)
EXPECTED_EXPORTS=$(printf '%s\n' pilot_module_init pilot_precapture_prepare_disable_v1)
if [ "$EXPORTS" != "$EXPECTED_EXPORTS" ]; then
    printf 'ERROR: Unexpected controller exports:\n%s\n' "$EXPORTS" >&2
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

(cd "$OUT_DIR" && sha256sum pilot_menu_ui.so pilot_precapture_ctrl.so modules.example.json modules.json README-Setup.txt README-上机步骤.txt > SHA256SUMS.txt)
cat "$OUT_DIR/SHA256SUMS.txt"
stat -c '%n %s bytes' "$OUT_UI" "$OUT_CTRL"
echo "STAGE4_BUILD_AND_VERIFY_OK"
