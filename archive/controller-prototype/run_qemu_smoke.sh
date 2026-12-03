#!/usr/bin/env bash
# Isolated real-kernel QEMU verification of Stage-2 AArch64 modules:
#   - pilot_menu_ui.so
#   - pilot_precapture_ctrl.so
# Boots REAL Sony ILCE-6700 Linux 4.9.337-scel+ kernel with stock A6700 glibc 2.25,
# dlopen(RTLD_NOW) both .so files, invokes pilot_module_init, verifies UI option
# registration, config persistence, detached startup_worker Fail-Closed behavior,
# and 0 crashes. Strictly read-only against ~/a6700-qemu/runtime/analysis/.
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
pkg_dir="$(cd "$script_dir/../.." && pwd)"
qemu_root="${A6700_QEMU_ROOT:-$HOME/a6700-qemu/runtime}"
sysroot="$qemu_root/analysis/menu-root"
ui_so="$pkg_dir/archive/sd-stage2-package/pilot/pilot_menu_ui.so"
ctrl_so="$pkg_dir/archive/sd-stage2-package/pilot/pilot_precapture_ctrl.so"

for req in "$ui_so" "$ctrl_so" "$sysroot/lib/ld-linux-aarch64.so.1" "$qemu_root/analysis/qemu-kernel-probe.sh"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: missing required file: $req" >&2
        exit 2
    fi
done

work="$(mktemp -d /tmp/a6700-s2-qemu.XXXXXX)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/initrd/lib" "$work/initrd/dev" "$work/initrd/proc" "$work/initrd/sys" "$work/initrd/pilot" "$work/prepared" "$work/out"

# Isolated private launcher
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

static int g_saw_init = 0;
static int g_saw_ui_reg = 0;
static int g_saw_safety_lock = 0;
static int g_saw_cfg_write = 0;

static PilotStatus m_time(char *b, size_t c){ snprintf(b, c, "2026-11-27T14:10:00Z"); return 0; }
static PilotStatus m_mread(uintptr_t a, void *o, size_t l){ (void)a; memset(o, 0, l); return PILOT_STATUS_RANGE; }
static PilotStatus m_log(const char *s){
    printf("[MAIN_LOG] %s\n", s);
    if (strstr(s, "PRECAP_STAGE2_INIT")) g_saw_init = 1;
    return 0;
}
static PilotStatus m_mlog(const PilotModuleLogApi *m, const char *s){
    (void)m;
    printf("[MOD_LOG] %s\n", s);
    if (strstr(s, "UI_REGISTERED")) g_saw_ui_reg = 1;
    if (strstr(s, "SAFETY_LOCK_ENGAGED")) g_saw_safety_lock = 1;
    return 0;
}
static PilotStatus m_fread(const PilotFileApi *f, const char *n, char *b, size_t c){ (void)f;(void)n;(void)b;(void)c; return PILOT_STATUS_NOT_FOUND; }
static PilotStatus m_fwrite(const PilotFileApi *f, const char *n, const char *t){
    (void)f;
    printf("[FWRITE %s] %zu B\n", n, strlen(t));
    if (strcmp(n, "config.json") == 0) g_saw_cfg_write = 1;
    return 0;
}
static PilotStatus m_fapp(const PilotFileApi *f, const char *n, const char *t){ (void)f;(void)n;(void)t; return 0; }
static PilotStatus m_cpread(uint64_t a, void *o, size_t l){ (void)a; memset(o, 0, l); return PILOT_STATUS_DISABLED; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    printf("=== STAGE2 REAL-KERNEL SMOKE START ===\n");
    void *h_ui = dlopen("/pilot/pilot_menu_ui.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_ui) { fprintf(stderr, "FAIL dlopen ui: %s\n", dlerror()); goto out_fail; }
    void *sym_reg = dlsym(RTLD_DEFAULT, "pilot_ui_register_options_v1");
    void *sym_toast = dlsym(RTLD_DEFAULT, "pilot_ui_text_show_v1");
    printf("DLOPEN_OK pilot_menu_ui.so reg=%p toast=%p\n", sym_reg, sym_toast);
    if (!sym_reg || !sym_toast) goto out_fail;

    void *h_ctrl = dlopen("/pilot/pilot_precapture_ctrl.so", RTLD_NOW | RTLD_LOCAL);
    if (!h_ctrl) { fprintf(stderr, "FAIL dlopen ctrl: %s\n", dlerror()); goto out_fail; }
    PilotStatus (*init_fn)(const PilotApi *) = (PilotStatus (*)(const PilotApi *))dlsym(h_ctrl, "pilot_module_init");
    if (!init_fn) { fprintf(stderr, "FAIL dlsym pilot_module_init\n"); goto out_fail; }
    printf("DLOPEN_OK pilot_precapture_ctrl.so init=%p\n", (void*)init_fn);

    PilotFileApi fa = { sizeof(PilotFileApi), NULL, m_fread, m_fwrite, m_fapp, NULL, NULL, NULL };
    PilotLogApi la = { m_log };
    PilotModuleLogApi mla = { NULL, m_mlog };
    PilotCpMemApi cpa = { sizeof(PilotCpMemApi), 0, m_cpread, NULL, NULL, NULL, NULL };
    PilotApi api; memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION; api.struct_size = sizeof(api); api.feature_flags = 0x3fu;
    api.time_utc = m_time; api.memory_read = m_mread; api.log = &la; api.mlog = &mla; api.file = &fa; api.cp_mem = &cpa;
    api.version_string = "Pilot v0.2.0";

    PilotStatus rc = init_fn(&api);
    printf("CTRL_INIT_RC=%d\n", (int)rc);
    if (rc != PILOT_STATUS_OK) goto out_fail;

    /* Wait 9s for detached startup_worker (2.5s settle + 5s CP wait + Fail-Closed lock) */
    sleep(9);
    printf("SUMMARY init=%d ui_reg=%d cfg_write=%d fail_closed=%d\n",
           g_saw_init, g_saw_ui_reg, g_saw_cfg_write, g_saw_safety_lock);
    if (!g_saw_init || !g_saw_ui_reg || !g_saw_cfg_write || !g_saw_safety_lock)
        goto out_fail;
    printf("SMOKE_EXIT_RC=0\n");
    printf("AARCH64_REAL_KERNEL_SMOKE_PASS\n");
    fflush(stdout);
    reboot(RB_POWER_OFF);
    for (;;) pause();
out_fail:
    printf("SMOKE_EXIT_RC=1\n");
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
QEMU_TIMEOUT_SECONDS=45 \
QEMU_OUTPUT_DIR="$work/out" \
QEMU_TRACE_FLAGS="guest_errors" \
bash "$work/qemu-kernel-probe-private.sh" \
    4096 "$qemu_root/analysis/qemu-virt-board/virt-packed.dtb" 1 1 "$work/initrd.cpio" \
    > "$work/qemu.log" 2>&1
set -e

grep -E "Linux version|STAGE2 REAL-KERNEL|DLOPEN_OK|MAIN_LOG|MOD_LOG|FWRITE|CTRL_INIT_RC|SUMMARY|SMOKE_EXIT_RC|AARCH64_REAL_KERNEL_SMOKE_PASS|FAIL" "$work/qemu.log" || true
grep -q "AARCH64_REAL_KERNEL_SMOKE_PASS" "$work/qemu.log"
grep -q "SMOKE_EXIT_RC=0" "$work/qemu.log"
echo "STAGE2_QEMU_REAL_KERNEL_PASS"
