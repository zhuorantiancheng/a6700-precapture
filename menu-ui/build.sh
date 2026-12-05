#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
PKG_DIR=$(cd "$SCRIPT_DIR/.." && pwd)
SYSROOT_LIB=${PILOT_A6700_LIB_DIR:-"$HOME/a6700-qemu/runtime/analysis/menu-root/lib"}
CC=${AARCH64_CC:-aarch64-linux-gnu-gcc}
OUT_SO=${1:-"$PKG_DIR/sd-package/pilot/pilot_menu_ui.so"}

if [ ! -f "$SYSROOT_LIB/libc.so.6" ] || [ ! -f "$SYSROOT_LIB/libpthread.so.0" ]; then
    echo "ERROR: A6700 glibc 2.25 target libraries not found in $SYSROOT_LIB" >&2
    exit 1
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/a6700-menu-ui.XXXXXX")
trap 'rm -f "$TMP/pilot_menu_ui.o"; rmdir "$TMP"' EXIT

echo "=== Building AArch64 pilot_menu_ui.so (A6700 glibc 2.25) ==="
mkdir -p "$(dirname "$OUT_SO")"

"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector \
    -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
    -I"$PKG_DIR/include" -I"$SCRIPT_DIR" \
    -c "$SCRIPT_DIR/pilot_menu_ui.c" -o "$TMP/pilot_menu_ui.o"

"$CC" -shared -nostdlib -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -Wl,-soname,pilot_menu_ui.so \
    -L"$SYSROOT_LIB" \
    -o "$OUT_SO" "$TMP/pilot_menu_ui.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

echo "=== ELF & ABI Verification (pilot_menu_ui.so) ==="
readelf -h "$OUT_SO" | grep -q "AArch64"
if readelf -d "$OUT_SO" | grep -q "TEXTREL"; then
    echo "ERROR: TEXTREL detected in $OUT_SO!" >&2
    exit 1
fi
readelf -d "$OUT_SO" | grep NEEDED
BAD_VER=$(readelf -V "$OUT_SO" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u | awk -F. '$2 > 25 {print}')
readelf -V "$OUT_SO" | grep -oE 'GLIBC_2\.[0-9]+' | sort -u
if [ -n "$BAD_VER" ]; then
    echo "ERROR: Incompatible GLIBC version: $BAD_VER" >&2
    exit 1
fi

EXPORTS=$(readelf --dyn-syms -W "$OUT_SO" | awk '$4 == "FUNC" && $5 == "GLOBAL" && $7 != "UND" {print $8}' | sort)
echo "$EXPORTS"
for sym in \
    pilot_module_init \
    pilot_ui_get_language_v1 \
    pilot_ui_hide_busy_v1 \
    pilot_ui_register_choice_mask_v1 \
    pilot_ui_register_lang_cb_v1 \
    pilot_ui_register_option_help_v1 \
    pilot_ui_register_options_v1 \
    pilot_ui_set_photo_key_v1 \
    pilot_ui_set_memory_saved_v1 \
    pilot_ui_set_native_shortcuts_v1 \
    pilot_ui_set_native_shortcuts_v2 \
    pilot_ui_notify_fn_state_v1 \
    pilot_ui_set_precapture_status_v1 \
    pilot_ui_precapture_icon_ready_v1 \
    pilot_ui_set_module_desc_v1 \
    pilot_ui_set_module_title_v1 \
    pilot_ui_set_rid_override_v1 \
    pilot_ui_show_busy_v1 \
    pilot_ui_text_clear_v1 \
    pilot_ui_text_show_v1; do
    if ! echo "$EXPORTS" | grep -qx "$sym"; then
        echo "ERROR: Missing exported symbol: $sym" >&2
        exit 1
    fi
done

stat -c '%n %s bytes' "$OUT_SO"
echo "MENU_UI_BUILD_AND_VERIFY_OK"
