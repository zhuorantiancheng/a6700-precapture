#!/usr/bin/env bash
# Isolated real-kernel QEMU smoke test for Stage-4 AArch64 pilot_precapture_ctrl.so + pilot_menu_ui.so
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
pkg_dir="$(cd "$script_dir/.." && pwd)"
qemu_root="${A6700_QEMU_ROOT:-$HOME/a6700-qemu/runtime}"
sysroot="$qemu_root/analysis/menu-root"
ui_so="$pkg_dir/sd-stage4-package/pilot/pilot_menu_ui.so"
ctrl_so="$pkg_dir/sd-stage4-package/pilot/pilot_precapture_ctrl.so"

work="$(mktemp -d /tmp/a6700-s4-qemu.XXXXXX)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/initrd/lib" "$work/initrd/dev" "$work/initrd/proc" "$work/initrd/sys" "$work/initrd/pilot" "$work/prepared" "$work/out"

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

cat > "$work/smoke.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include "pilot.h"

static int g_saw_init = 0, g_saw_ui_reg = 0, g_saw_lock = 0, g_writes = 0, g_patches = 0;
static PilotStatus m_time(char *b, size_t c){ snprintf(b, c, "2026-11-27T23:25:00Z"); return 0; }
static PilotStatus m_mread(uintptr_t a, void *o, size_t l){ (void)a; memset(o, 0, l); return PILOT_STATUS_RANGE; }
static PilotStatus m_log(const char *s){ printf("[MAIN_LOG] %s\n", s); if (strstr(s, "PRECAP_STAGE4_INIT")) g_saw_init = 1; return 0; }
static PilotStatus m_mlog(const PilotModuleLogApi *m, const char *s){
    (void)m; printf("[MOD_LOG] %s\n", s);
    if (strstr(s, "UI_REGISTERED: 5 options")) g_saw_ui_reg = 1;
    if (strstr(s, "SAFETY_LOCK_ENGAGED")) g_saw_lock = 1;
    return 0;
}
static PilotStatus m_fread(const PilotFileApi *f, const char *n, char *b, size_t c){ (void)f;(void)n;(void)b;(void)c; return PILOT_STATUS_NOT_FOUND; }
static PilotStatus m_fwrite(const PilotFileApi *f, const char *n, const char *t){ (void)f;(void)n;(void)t; return 0; }
static PilotStatus m_fapp(const PilotFileApi *f, const char *n, const char *t){ (void)f;(void)n;(void)t; return 0; }
static PilotStatus m_cpread(uint64_t a, void *o, size_t l){ (void)a; memset(o, 0, l); return PILOT_STATUS_DISABLED; }
static PilotStatus m_cpwrite(uint64_t a, const void *i, size_t l){ (void)a;(void)i;(void)l; ++g_writes; return PILOT_STATUS_DISABLED; }
static PilotStatus m_cppatch(uint64_t a, const void *e, const void *r, size_t l){ (void)a;(void)e;(void)r;(void)l; ++g_patches; return PILOT_STATUS_DISABLED; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    void *h_ui = dlopen("/pilot/pilot_menu_ui.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_ui) { fprintf(stderr, "FAIL ui: %s\n", dlerror()); goto fail; }
    void *h_ctrl = dlopen("/pilot/pilot_precapture_ctrl.so", RTLD_NOW | RTLD_LOCAL);
    if (!h_ctrl) { fprintf(stderr, "FAIL ctrl: %s\n", dlerror()); goto fail; }
    PilotStatus (*init_fn)(const PilotApi *) = (PilotStatus (*)(const PilotApi *))dlsym(h_ctrl, "pilot_module_init");
    if (!init_fn) goto fail;

    PilotFileApi fa = { sizeof(PilotFileApi), NULL, m_fread, m_fwrite, m_fapp, NULL, NULL, NULL };
    PilotLogApi la = { m_log };
    PilotModuleLogApi mla = { NULL, m_mlog };
    PilotCpMemApi cpa = { sizeof(PilotCpMemApi), 0, m_cpread, m_cpwrite, m_cppatch, NULL, NULL };
    PilotApi api; memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION; api.struct_size = sizeof(api); api.feature_flags = 0x3fu;
    api.time_utc = m_time; api.memory_read = m_mread; api.log = &la; api.mlog = &mla; api.file = &fa; api.cp_mem = &cpa;
    api.version_string = "Pilot v0.2.1";

    if (init_fn(&api) != PILOT_STATUS_OK) goto fail;
    sleep(9);
    printf("SUMMARY init=%d ui_reg=%d lock=%d boot_writes=%d boot_patches=%d\n",
           g_saw_init, g_saw_ui_reg, g_saw_lock, g_writes, g_patches);
    if (!g_saw_init || !g_saw_ui_reg || !g_saw_lock || g_writes != 0 || g_patches != 0) goto fail;
    printf("STAGE4_REAL_KERNEL_SMOKE_PASS\n");
    fflush(stdout);
    reboot(RB_POWER_OFF);
    for (;;) pause();
fail:
    printf("STAGE4_REAL_KERNEL_SMOKE_FAIL\n");
    fflush(stdout);
    reboot(RB_POWER_OFF);
    for (;;) pause();
}
EOF

aarch64-linux-gnu-gcc -O2 -march=armv8-a -mno-outline-atomics -fno-stack-protector -Wall -Wextra -Werror \
    -I "$pkg_dir/include" "$work/smoke.c" \
    -L"$sysroot/lib" -Wl,-rpath-link,"$sysroot/lib" -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1 \
    -o "$work/initrd/init" -l:libdl.so.2 -l:libc.so.6 -static-libgcc

cp -a "$sysroot/lib/ld-linux-aarch64.so.1" "$sysroot/lib/ld-2.25.so" \
      "$sysroot/lib/libc.so.6" "$sysroot/lib/libc-2.25.so" \
      "$sysroot/lib/libdl.so.2" "$sysroot/lib/libdl-2.25.so" \
      "$sysroot/lib/libpthread.so.0" "$sysroot/lib/libpthread-2.25.so" \
      "$work/initrd/lib/"
cp "$ui_so" "$ctrl_so" "$work/initrd/pilot/"
chmod 0755 "$work/initrd/init"

(cd "$work/initrd" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null > "$work/initrd.cpio")
set +e
QEMU_TIMEOUT_SECONDS=60 \
QEMU_OUTPUT_DIR="$work/out" \
QEMU_TRACE_FLAGS="guest_errors" \
bash "$work/qemu-kernel-probe-private.sh" \
    4096 "$qemu_root/analysis/qemu-virt-board/virt-packed.dtb" 1 1 "$work/initrd.cpio" \
    > "$work/qemu.log" 2>&1
set -e

if [ -n "${PILOT_S4_QEMU_LOG_OUT:-}" ]; then
    mkdir -p "$(dirname "$PILOT_S4_QEMU_LOG_OUT")"
    cp "$work/qemu.log" "$PILOT_S4_QEMU_LOG_OUT"
fi

grep -E "Linux version|MAIN_LOG|MOD_LOG|SUMMARY|STAGE4_REAL_KERNEL_SMOKE" "$work/qemu.log" || true
grep -q "STAGE4_REAL_KERNEL_SMOKE_PASS" "$work/qemu.log"
echo "STAGE4_QEMU_REAL_KERNEL_PASS"
