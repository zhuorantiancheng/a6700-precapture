#!/usr/bin/env bash
# Real-kernel (Sony 4.9.337) collect-window smoke for Stage 4 v5.3.3-cpwatch.
#
# Unlike run_qemu_smoke.sh (which only proves "loads, registers menu, fails closed"),
# this drives Collect Mode through the module's own menu callback and flips a
# fabricated AP/CP state so the window recorder actually runs: anchors, live AP
# values, the CP counter cluster and the trace appends are all exercised on the
# shipped AArch64 .so under the guest libc.
#
# It says nothing about camera behaviour; it only checks that the telemetry path
# produces the lines the field round depends on.
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
pkg_dir="$(cd "$script_dir/.." && pwd)"
qemu_root="${A6700_QEMU_ROOT:-$HOME/a6700-qemu/runtime}"
sysroot="$qemu_root/analysis/menu-root"
ctrl_so="$pkg_dir/sd-stage4-package/pilot/pilot_precapture_ctrl.so"

if [ ! -f "$ctrl_so" ]; then
    echo "ERROR: controller .so not built at $ctrl_so" >&2
    exit 1
fi

work="$(mktemp -d /tmp/a6700-s4-collect.XXXXXX)"
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/initrd/lib" "$work/initrd/dev" "$work/initrd/proc" "$work/initrd/sys" \
         "$work/initrd/pilot" "$work/prepared" "$work/out"

python3 - "$qemu_root/analysis/qemu-kernel-probe.sh" "$work/qemu-kernel-probe-private.sh" "$qemu_root" "$work/prepared" <<'PY'
import sys
from pathlib import Path
orig, out, runtime_root, prepared = map(Path, sys.argv[1:5])
s = orig.read_text(encoding="utf-8")
s = s.replace('project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"', f'project_dir="{runtime_root}"', 1)
s = s.replace('output_dir="$analysis_dir/qemu-kernel-output-$ram_mb"', f'output_dir="{prepared}/qemu-kernel-output-$ram_mb"', 1)
out.write_text(s, encoding="utf-8", newline="\n")
out.chmod(0o755)
PY

# --- fake appFw.so: the module looks for a loaded object whose name matches ---
cat > "$work/appfw_stub.c" <<'EOF'
int appfw_stub_anchor(void) { return 0; }
EOF

CFLAGS="-O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector -Wall -Wextra -Werror"

aarch64-linux-gnu-gcc $CFLAGS -fPIC -shared "$work/appfw_stub.c" -o "$work/initrd/lib/appFw.so"

# --- fake menu module: keeps the option table so the harness can toggle it ---
aarch64-linux-gnu-gcc $CFLAGS -fPIC -shared \
    -I "$pkg_dir/include" "$script_dir/qemu_ui_shim.c" \
    -o "$work/initrd/pilot/pilot_menu_ui.so"

# --- harness ---
aarch64-linux-gnu-gcc $CFLAGS \
    -I "$pkg_dir/include" -I "$pkg_dir/stage4-cp-hooks" "$script_dir/qemu_collect_smoke.c" \
    -L"$sysroot/lib" -Wl,-rpath-link,"$sysroot/lib" -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1 \
    -o "$work/initrd/init" -l:libdl.so.2 -l:libc.so.6 -static-libgcc

cp -a "$sysroot/lib/ld-linux-aarch64.so.1" "$sysroot/lib/ld-2.25.so" \
      "$sysroot/lib/libc.so.6" "$sysroot/lib/libc-2.25.so" \
      "$sysroot/lib/libdl.so.2" "$sysroot/lib/libdl-2.25.so" \
      "$sysroot/lib/libpthread.so.0" "$sysroot/lib/libpthread-2.25.so" \
      "$work/initrd/lib/"
cp "$ctrl_so" "$work/initrd/pilot/pilot_precapture_ctrl.so"
chmod 0755 "$work/initrd/init"

(cd "$work/initrd" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null > "$work/initrd.cpio")

set +e
QEMU_TIMEOUT_SECONDS=90 \
QEMU_OUTPUT_DIR="$work/out" \
QEMU_TRACE_FLAGS="guest_errors" \
bash "$work/qemu-kernel-probe-private.sh" \
    4096 "$qemu_root/analysis/qemu-virt-board/virt-packed.dtb" 1 1 "$work/initrd.cpio" \
    > "$work/qemu.log" 2>&1
set -e

if [ -n "${PILOT_COLLECT_QEMU_LOG_OUT:-}" ]; then
    mkdir -p "$(dirname "$PILOT_COLLECT_QEMU_LOG_OUT")"
    cp "$work/qemu.log" "$PILOT_COLLECT_QEMU_LOG_OUT"
fi

grep -E "Linux version|MAIN_LOG|COLLECT_|SUMMARY|TRACE_BEGIN|TRACE_END|^\[" "$work/qemu.log" | head -200 || true
grep -q "COLLECT_SMOKE_PASS" "$work/qemu.log"
echo "STAGE4_QEMU_COLLECT_PASS"
