#!/usr/bin/env python3
"""
Full-Pipeline Instruction-Level Unicorn 2.1.4 Emulation of Sony ILCE-6700 (Ver.2.00)
Stage 4 Compressed RAW Pre-Capture CP RAM Hooks on the REAL stock cpapp-b-61b7fe5c.bin.

What this simulator actually executes as REAL ARMv7-A Cortex-A9 Thumb-2 instructions
from the unmodified stock 17,892,024-byte cpapp-b-61b7fe5c.bin (+ 572 B UIPC v4 base):
  1. Pilot CP UIPC v4 handler (0x004A7E52 -> 0x00C12D68) to dynamically deploy
     cp_hooks_a6700.bin into live-verified zero cave 0x00C46F00 and arm/disarm
     the 3 x 4-byte branch hooks at 0x004761B2, 0x00AF98CA, 0x00AF5968.
  2. Stock Stage 4 VDF + Capture-Complete function 0x00AF98C2 (hooked at 0x00AF98CA).
  3. Stock Stage 5 table init (0x00AF89E2), Stage 5 selector 0x00476114 (hooked at
     0x004761B2), and actual Stage 5 sequences (seq 4 = 0x004762DC, seq 9 = 0x00476458).
  4. Stock Timeshift enqueue chain: 0x00AF97BA -> 0x00AF5556 -> 0x00AF5590 ->
     0x0046E808 -> 0x0046E904 (FSM) -> 0x0046E9A8 (enqueue) -> 0x00AF591E ->
     0x00AF5968 (hooked to cp_raw_pressure_hook) -> 0x0046EB3C (CheckNoNeedInstance).
  5. Stock Timeshift dequeue & classifier: 0x0046EC58 (Timeshift_Deque) ->
     0x0047A568 -> 0x0047A740 (frame classifier).
  6. Stock Stage 6 table init (0x00AF8C92), Stage 6 selector 0x00AF7496, and actual
     Stage 6 sequences (seq 4 = 0x00476540, seq 6 = 0x004765DC, seq 8 = 0x00476678),
     including real 0x00AF98C2 and 0x00AF9904.

Usage:
  python emu_stage4_pipeline.py <unicorn_pylib_dir> <cpapp-b.bin> <patch.cp.a6700.json> <cp_hooks_a6700.bin>
"""
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[1])
import unicorn  # noqa: E402
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_ALL, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC, UC_HOOK_CODE  # noqa: E402
from unicorn import arm_const as A  # noqa: E402
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB  # noqa: E402

STOCK_BIN = Path(sys.argv[2]).read_bytes()
CP_BASE_SPEC = json.loads(Path(sys.argv[3]).read_text(encoding="utf-8-sig"))
HOOKS_BLOB = Path(sys.argv[4]).read_bytes()

# --- Exact Sony ILCE-6700 (Ver.2.00) CP Memory Map ---
BASE = 0x00108000
IMG_SZ = (len(STOCK_BIN) + 0xFFF) & ~0xFFF
BSS_START = (BASE + IMG_SZ + 0xFFF) & ~0xFFF
BSS_END = 0x01B00000

STACK_BASE = 0x02000000
STACK_SIZE = 0x00100000
SP0 = 0x02080000

ARENA_BASE = 0x03000000
ARENA_SIZE = 0x01000000  # frame objects, work items, UIPC messages, list nodes, vtables

TRAP_LR = 0x01FF0000     # return trap sentinel
VDF_CB_ADDR = 0x01FE0010 # synthetic vtable[+0x1C] target (Thumb)

# Stock CP key addresses
ADDR_UIPC_HOOK = 0x004A7E52
ADDR_UIPC_STATUS = 0x00C12FA0
UIPC_STOPS = {0x004A7E56: "nonzero-cmd", 0x004A7E5E: "zero-cmd", 0x004A7E78: "free-msg"}

ADDR_STAGE5_INIT = 0x00AF89E2
ADDR_STAGE5_SEL = 0x00476114
ADDR_STAGE5_HOOK_SITE = 0x004761B2
ADDR_STAGE6_INIT = 0x00AF8C92
ADDR_STAGE6_SEL = 0x00AF7496
ADDR_AF98C2 = 0x00AF98C2
ADDR_VDF_HOOK_SITE = 0x00AF98CA
ADDR_AFAE44 = 0x00AFAE44
ADDR_AFAF62 = 0x00AFAF62
ADDR_AF9904 = 0x00AF9904
ADDR_AF97BA = 0x00AF97BA
ADDR_AF5590 = 0x00AF5590
ADDR_TS_DEQUE = 0x0046EC58
ADDR_TS_EVENT = 0x0046E904
ADDR_TS_PRUNE_SITE = 0x00AF5968
ADDR_CLASSIFIER_WRAP = 0x0047A568
ADDR_AF591E = 0x00AF591E

ADDR_CTRL = 0x0199176C
ADDR_TS_Q_CTX = 0x019917A0
ADDR_G_BASE = 0x0199EEA0
ADDR_RAW_POOL = 0x0198AE7C

import re as _re

_hdr_text = Path(sys.argv[4]).with_name("cp_hooks_a6700.h").read_text(encoding="utf-8")


def _hdr_u32(name: str, fallback: int) -> int:
    m = _re.search(rf"#define\s+{name}\s+0x([0-9A-Fa-f]+)u", _hdr_text)
    return int(m.group(1), 16) if m else fallback


ADDR_CAP_MGR_MODE = 0x01986608
RAW_FMT_WEIGHTS = {
    0x00050504: 1,
    0x00050505: 2,
    0x0000031E: 2,
    0x0005056E: 4,
    0x00000320: 4,
}

# Stage 4 hook addresses (strictly inside natively executable .text 0x00128000..0x00C13000, XN=0!)
HOOKS_CODE_BASE = _hdr_u32("CP_HOOKS_CODE_BASE", 0x00551200)
HOOK_PREQUEUE_VA = _hdr_u32("CP_HOOK_PREQUEUE_TARGET", 0x00551200)
HOOK_VDF_TOKEN_VA = _hdr_u32("CP_HOOK_VDF_TOKEN_TARGET", 0x0055124C)
HOOK_RAW_PRESSURE_VA = _hdr_u32("CP_HOOK_RAW_PRESSURE_TARGET", 0x00551458)
HOOK_LAMP_FILTER_VA = _hdr_u32("CP_HOOK_LAMP_FILTER_TARGET", 0x0055161C)
OLD_XN_RODATA_VA = 0x00C46F00  # .rodata (XN=1 on real CP MMU!)
STATE_BASE = _hdr_u32("CP_HOOKS_STATE_BASE", 0x01ABD800)
TOKEN_RING_BASE = STATE_BASE + 0x40
STATE_MAGIC = 0x50524334

assert STATE_BASE == 0x01ABD800 and (STATE_BASE & 0x7) == 0 and (TOKEN_RING_BASE & 0x7) == 0
assert 0x011DA000 <= STATE_BASE and STATE_BASE + 0x200 <= 0x01ACF674
assert not (0x012066E8 <= STATE_BASE < 0x0121B5D8)

STOCK_BYTES = {
    ADDR_STAGE5_HOOK_SITE: bytes.fromhex("d5f8bc0b"),
    ADDR_VDF_HOOK_SITE: bytes.fromhex("d7f752f1"),
    ADDR_TS_PRUNE_SITE: bytes.fromhex("79f5e8b0"),
    ADDR_AFAE44: bytes.fromhex("f0b503af"),
}

# Privileged / barrier instructions inside UIPC v4 handler (0x00C12D68) AND cp_vdf_token_hook
CP15_UIPC = {
    0xC12EA8: "mrs_cpsr_r9", 0xC12EAC: "cpsid_i", 0xC12EAE: "mrc_dacr_r8",
    0xC12EB2: "mcr_dacr_r2", 0xC12EB6: "isb",
    0xC12F18: "dccmvac", 0xC12F28: "dsb", 0xC12F2C: "icalluis",
    0xC12F30: "bpiallis", 0xC12F34: "dsb", 0xC12F38: "isb",
    0xC12F3C: "mcr_dacr_r8", 0xC12F40: "isb", 0xC12F44: "msr_cpsr_r9",
}


def encode_thumb2_bw(src_va: int, dst_va: int) -> bytes:
    diff = dst_va - (src_va + 4)
    assert (diff & 1) == 0 and -(1 << 24) <= diff < (1 << 24)
    S = (diff >> 24) & 1
    I1 = (diff >> 23) & 1
    I2 = (diff >> 22) & 1
    imm10 = (diff >> 12) & 0x3FF
    imm11 = (diff >> 1) & 0x7FF
    J1 = (~I1 ^ S) & 1
    J2 = (~I2 ^ S) & 1
    hw1 = 0xF000 | (S << 10) | imm10
    hw2 = 0x9000 | (J1 << 13) | (J2 << 11) | imm11
    return struct.pack("<HH", hw1, hw2)


PATCH_BYTES = {
    ADDR_STAGE5_HOOK_SITE: encode_thumb2_bw(ADDR_STAGE5_HOOK_SITE, HOOK_PREQUEUE_VA),
    ADDR_VDF_HOOK_SITE: encode_thumb2_bw(ADDR_VDF_HOOK_SITE, HOOK_VDF_TOKEN_VA),
    ADDR_TS_PRUNE_SITE: encode_thumb2_bw(ADDR_TS_PRUNE_SITE, HOOK_RAW_PRESSURE_VA),
    ADDR_AFAE44: encode_thumb2_bw(ADDR_AFAE44, HOOK_LAMP_FILTER_VA),
}

for site, name, stock in (
    (0x00AF559E, "CP_HOOK_DRIVE_START_TARGET", "b0b502af"),
    (0x0046A0EE, "CP_HOOK_DRIVE_KIND_TARGET", "95f8370d"),
    (0x003497A0, "CP_HOOK_DRIVE_CHANGE_TARGET", "90f83200"),
    (0x004A964C, "CP_HOOK_SHUTTER_SWITCH_TARGET", "9af8f120"),
    (0x0047A740, "CP_HOOK_TS_CLASS_TARGET", "b0b502af"),
    (0x0046A74E, "CP_HOOK_CANCEL_COUNT_TARGET", "022901d3"),
    (0x00AFACA8, "CP_HOOK_START_ONCE_TARGET", "08f025fe"),
    (0x0046B332, "CP_HOOK_COUNT_SENT_TARGET", "41f20700"),
    (0x00AFDD5C, "CP_HOOK_END_MARKER_TARGET", "6bf5c0b5"),
):
    target = _hdr_u32(name, 0)
    if target:
        PATCH_BYTES[site] = encode_thumb2_bw(site, target)
        STOCK_BYTES[site] = bytes.fromhex(stock)


# Verify v5.7.1 hook blob uses ARMv7 SMP barriers/atomics (NO mrs/cpsid/msr!)
def find_hook_priv_insns(blob: bytes):
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    priv = {}
    barriers = set()
    for ins in md.disasm(blob, HOOKS_CODE_BASE):
        if ins.mnemonic == "mrs" and ("r12" in ins.op_str or "ip" in ins.op_str):
            priv[ins.address] = "mrs_cpsr_r12"
        elif ins.mnemonic == "cpsid":
            priv[ins.address] = "cpsid_i"
        elif ins.mnemonic == "msr" and ("r12" in ins.op_str or "ip" in ins.op_str):
            priv[ins.address] = "msr_cpsr_r12"
        elif ins.mnemonic in ("dmb", "ldrexd", "strexd", "clrex"):
            barriers.add(ins.mnemonic)
    return priv, barriers


CP15_HOOKS, HOOK_BARRIERS = find_hook_priv_insns(HOOKS_BLOB)
assert not CP15_HOOKS, f"Unexpected privileged IRQ insns in v5.7.1 hook blob: {CP15_HOOKS}"
for _req in ("dmb", "ldrexd", "strexd", "clrex"):
    assert _req in HOOK_BARRIERS, f"Missing ARMv7 SMP atomic/barrier `{_req}` in v5.7.1 hook blob: {sorted(HOOK_BARRIERS)}"

IRQ_ON = 0x00000053
IRQ_OFF = 0x000000D3
DACR0 = 0x55AA55AA


class A6700CpSim:
    """Real-binary Unicorn Cortex-A9 Thumb-2 simulator for α6700 CP pre-capture pipeline."""

    def __init__(self, with_uipc_base: bool = True):
        self.mu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        try:
            self.mu.ctl_set_cpu_model(A.UC_CPU_ARM_CORTEX_A9)
        except Exception:
            pass
        # Enforce REAL Sony ILCE-6700 CP Cortex-A9 MMU XN (Execute-Never) boundaries
        # verified from cpapp-b.bin boot MMU setup @ 0x00108464..0x00108520:
        #   0x00108000..0x00109000 (boot stub):  r3=0x2 -> XN=0 (EXEC)
        #   0x00109000..0x00128000 (gap):        default -> XN=1 (NO EXEC)
        #   0x00128000..0x00C13000 (.text):      r3=0xf -> XN=0 (EXEC; RW for UIPC v4 Manager writes)
        #   0x00C13000..0x01097000 (.rodata):    r3=0xd -> XN=1 (NO EXEC! includes old 0x00C46F00!)
        #   0x01097000..0x01B00000 (.data+.bss): r3=0xc -> XN=1 (NO EXEC!)
        RW = UC_PROT_READ | UC_PROT_WRITE
        self.mu.mem_map(0x00108000, 0x00001000, UC_PROT_READ | UC_PROT_EXEC)
        self.mu.mem_map(0x00109000, 0x0001F000, RW)
        self.mu.mem_map(0x00128000, 0x00C13000 - 0x00128000, UC_PROT_ALL)
        self.mu.mem_map(0x00C13000, 0x01097000 - 0x00C13000, RW)
        self.mu.mem_map(0x01097000, BSS_END - 0x01097000, RW)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, RW)
        self.mu.mem_map(ARENA_BASE, ARENA_SIZE, RW)
        self.mu.mem_map(0x01FE0000, 0x00020000, UC_PROT_ALL)  # stub/trap page

        img = bytearray(STOCK_BIN)
        if with_uipc_base:
            for p in CP_BASE_SPEC["patches"]:
                a = bytes.fromhex(p["after"])
                img[p["offset"]:p["offset"] + len(a)] = a
        self.mu.mem_write(BASE, bytes(img))

        # Place BX LR at synthetic VDF callback address so Unicorn executes cleanly
        self.mu.mem_write(VDF_CB_ADDR, b"\x70\x47")
        # Synthetic device_state object + vtable at ARENA_BASE + 0x100
        self.dev_state_addr = ARENA_BASE + 0x100
        self.dev_vtable_addr = ARENA_BASE + 0x200
        self.u32_w(self.dev_state_addr, self.dev_vtable_addr)
        self.u32_w(self.dev_vtable_addr + 0x1C, VDF_CB_ADDR | 1)

        # Arena allocator cursor (starts at ARENA_BASE + 0x1000)
        self.arena_cur = ARENA_BASE + 0x1000
        self.u32_w(0x015BF484, 1)  # Hi+ drive fixture
        self.u32_w(0x015BF488, 3)
        self.uipc_msg_addr = ARENA_BASE + 0x400
        self.uipc_seq = 1

        # Emulated CPU system state
        self.cpsr = IRQ_ON
        self.dacr = DACR0
        self.stop_addrs = set()
        self.hit_stop = None

        # Runtime pipeline instrumentation & OS service models
        self.events = []               # list of (tag, payload)
        self.posted_tasks = []         # tasks posted via 0x00503F14
        self.stage6_submissions = []   # frames submitted to Stage 6 via 0x00AF40EC or 0x0047C700
        self.per_frame = {}            # frame_id -> counters dict
        self.current_frame_obj = 0
        self.frame_obj_to_id = {}
        self.node_free_list = []
        self.ap_owns_saved_raw = False  # True models real a6700: saved RAW freed on AP without CP pool.free++

        # External stock OS/RT-kernel/hardware stubs (only functions outside our tested logic)
        self.stubs = {
            0x006D0B72: self._stub_device_state_getter,
            0x00AF127E: self._stub_ret_const(0x03000300),
            0x00503F14: self._stub_task_post,
            0x00AFD9FA: self._stub_ret_const(0),      # not error/cancel frame
            0x00AFE360: self._stub_noop_ret0,         # trace stage/seq
            0x00AFE31E: self._stub_noop_ret0,         # trace milestone
            0x0049AEB8: self._stub_noop_ret0,         # debug stage recorder
            0x00B287B4: self._stub_noop_ret0,         # FW debug printf
            0x00B27856: self._stub_noop_ret0,         # event logger
            0x00AF43D6: self._stub_noop_ret0,         # stage5 seq9 post-enqueue helper
            0x00AF06CE: self._stub_af06ce,            # called inside 0x00AF9904
            0x00AFE926: self._stub_ret_const(0),      # Stage 6 seq 4/6 selector (0 -> seq 4 / seq 6)
            0x00AF40EC: self._stub_stage6_submit_ts,  # Timeshift_Deque -> Stage 6 submission
            0x0047C700: self._stub_stage6_submit_norm,# Normal Stage 5 -> Stage 6 submission
            0x00AED616: self._stub_list_push_back,    # std::list::push_back in 0x0046E9A8
            0x00AED5CA: self._stub_list_node_free,    # node pool free in 0x0046EC58
            0x005DA9C4: self._stub_noop_ret0,         # mutex lock
            0x005DB44C: self._stub_noop_ret0,         # mutex unlock
            # Stage 5 / Stage 6 sub-step hardware/codec stubs (recorded per frame!)
            0x0048F9B4: self._stub_step("s5_48f9b4"),
            0x0048BCC4: self._stub_step("step_48bcc4"),
            0x0048B57C: self._stub_step("s5_48b57c"),
            0x00AFC192: self._stub_step("s5_afc192"),
            0x00490BAC: self._stub_step("s5_490bac"),
            0x0048D444: self._stub_step("s5_48d444"),
            0x00AFB1EC: self._stub_step("s5_afb1ec"),
            0x0048D324: self._stub_step("s5_48d324"),
            0x0048CB50: self._stub_step("s5_48cb50"),
            0x00AF9810: self._stub_step("s5_af9810"),
            0x00AFAC26: self._stub_step("s6_afac26"),
            0x0048BAE0: self._stub_step("s6_48bae0"),
            0x0048BB3C: self._stub_step("s6_48bb3c"),
            ADDR_AFAF62: self._stub_lamp_0x1002,       # leaf UIPC 0x1002 emitter inside real 0x00AFAE44
            0x00490CA0: self._stub_step("s6_arw_save_490ca0"),
            0x00AFBFB8: self._stub_step("s6_afbfb8"),
            0x0047C6A0: self._stub_step("s6_arw_finish_47c6a0"),
            0x00490068: self._stub_step("s6_490068"),
            0x00AFC588: self._stub_step("s6_discard_afc588"),
            0x00490D70: self._stub_step("s6_discard_490d70"),
            0x0047C800: self._stub_step("s6_discard_free_47c800"),
            VDF_CB_ADDR: self._stub_vdf_display_cb,
        }

        self.mu.hook_add(UC_HOOK_CODE, self._on_code)

        # Initialize real stock Stage 5 & Stage 6 sequence tables in CP BSS!
        self.call_thumb(ADDR_STAGE5_INIT, r0=0, r1=0)
        self.call_thumb(ADDR_STAGE6_INIT, r0=0, r1=0)

        # Verify Stage 5 seq 9 table entry (0x0199B934 + 9*20 + 8 = 0x0199B9F0) == 0x00476459
        s5_seq9_fn = self.u32_r(0x0199B934 + 9 * 20 + 8)
        assert s5_seq9_fn == 0x00476459, f"Stage 5 seq 9 table init mismatch: 0x{s5_seq9_fn:08X}"

        # Initialize real TimeshiftQueueController at 0x0199176C
        self.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)

    def u32_r(self, addr: int) -> int:
        return struct.unpack("<I", self.mu.mem_read(addr, 4))[0]

    def u32_w(self, addr: int, val: int) -> None:
        self.mu.mem_write(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def u8_w(self, addr: int, val: int) -> None:
        self.mu.mem_write(addr, bytes([val & 0xFF]))

    def alloc(self, size: int, align: int = 16) -> int:
        self.arena_cur = (self.arena_cur + align - 1) & ~(align - 1)
        addr = self.arena_cur
        self.arena_cur += size
        assert self.arena_cur < ARENA_BASE + ARENA_SIZE, "Arena exhausted"
        self.mu.mem_write(addr, b"\x00" * size)
        return addr

    def reset_timeshift_ctrl(self, mode: int = 1, limit: int = 5, pool_lim: int = 24) -> None:
        self.mu.mem_write(ADDR_CTRL, b"\x00" * 0x40)
        # Sentinel circular doubly-linked list at ctrl+4: next = prev = ctrl+4
        sentinel = ADDR_CTRL + 4
        self.u32_w(ADDR_CTRL + 0x04, sentinel)
        self.u32_w(ADDR_CTRL + 0x08, sentinel)
        self.u32_w(ADDR_CTRL + 0x0C, 0)         # q_count = 0
        self.u32_w(ADDR_CTRL + 0x10, ARENA_BASE + 0x800)  # node_pool
        self.u32_w(ADDR_CTRL + 0x14, mode)      # 0=time, 1=count
        self.u32_w(ADDR_CTRL + 0x18, limit)
        self.u32_w(ADDR_CTRL + 0x1C, 0)         # state = 0 (idle)
        self.u32_w(ADDR_TS_Q_CTX, 0x03000310)
        # G+0xF0..0xF3: bit4=enable(0x10), S1(0x11), mode, limit
        self.u8_w(ADDR_G_BASE + 0xF0, 0x10)
        self.u8_w(ADDR_G_BASE + 0xF1, 0x11)
        self.u8_w(ADDR_G_BASE + 0xF2, 1 if mode == 0 else 0)
        self.u8_w(ADDR_G_BASE + 0xF3, limit)
        # CaptureManager mode = 3 (active capture); G+0x73 bit0 = 0
        self.u32_w(ADDR_CAP_MGR_MODE, 3)
        self.u8_w(ADDR_G_BASE + 0x73, 0)
        # RAW pool at 0x0198AE7C: [0x1C]=alloc_u, [0x20]=free_u, [0x24]=cap_u, [0x2C]=session_ref
        self.mu.mem_write(ADDR_RAW_POOL, b"\x00" * 0x40)
        self.u32_w(ADDR_RAW_POOL + 0x1C, 0)
        self.u32_w(ADDR_RAW_POOL + 0x20, 0)
        self.u32_w(ADDR_RAW_POOL + 0x24, pool_lim)
        self.u32_w(ADDR_RAW_POOL + 0x2C, 0)

    def init_hook_state(self, flags: int = 0xF, headroom: int = 6, min_keep: int = 2) -> None:
        self.mu.mem_write(STATE_BASE, b"\x00" * 0x180)
        self.u32_w(STATE_BASE + 0x00, STATE_MAGIC)
        self.u32_w(STATE_BASE + 0x04, flags)
        self.u32_w(STATE_BASE + 0x08, headroom)
        self.u32_w(STATE_BASE + 0x0C, min_keep)
        self.u32_w(STATE_BASE + 0x1C0, 1)  # default armed Hi+ drive fixture

    def read_hook_state(self) -> dict:
        names = [
            "magic", "flags", "raw_headroom", "raw_min_keep",
            "preq_reroute", "preq_pass", "vdf_pub", "vdf_hit",
            "vdf_pass", "vdf_overwrite", "raw_prune", "raw_peak_ref",
            "raw_peak_q", "ring_cursor", "last_fid", "last_pool_lim",
        ]
        vals = struct.unpack("<16I", self.mu.mem_read(STATE_BASE, 64))
        d = dict(zip(names, vals))
        active_tokens = 0
        for i in range(32):
            fobj, fid = struct.unpack("<II", self.mu.mem_read(TOKEN_RING_BASE + i * 8, 8))
            if fobj != 0:
                active_tokens += 1
        d["active_tokens"] = active_tokens
        d["lamp_filtered"] = self.u32_r(STATE_BASE + 0x140)
        d["raw_u_base"] = self.u32_r(STATE_BASE + 0x144)
        return d

    def _return_from_stub(self, mu, ret_val: int = 0) -> None:
        mu.reg_write(A.UC_ARM_REG_R0, ret_val & 0xFFFFFFFF)
        lr = mu.reg_read(A.UC_ARM_REG_LR)
        mu.reg_write(A.UC_ARM_REG_PC, lr)

    def _rec_frame(self, work_item: int, key: str) -> None:
        fobj = self.u32_r(work_item) if work_item else self.current_frame_obj
        fid = self.frame_obj_to_id.get(fobj, -1)
        if fid in self.per_frame:
            self.per_frame[fid][key] = self.per_frame[fid].get(key, 0) + 1
        self.events.append((key, fid))

    def _stub_ret_const(self, val: int):
        def fn(mu):
            self._return_from_stub(mu, val)
        return fn

    def _stub_noop_ret0(self, mu):
        self._return_from_stub(mu, 0)

    def _stub_device_state_getter(self, mu):
        self._return_from_stub(mu, self.dev_state_addr)

    def _stub_vdf_display_cb(self, mu):
        # Record VDF display complete (vtable[+0x1C]) against current frame_obj
        fid = self.frame_obj_to_id.get(self.current_frame_obj, -1)
        if fid in self.per_frame:
            self.per_frame[fid]["vdf_display"] += 1
        self.events.append(("vdf_display", fid))
        self._return_from_stub(mu, 0)

    def _stub_task_post(self, mu):
        # 0x00503F14(ctx, desc_ptr, arg, 0); desc_ptr+8 = callback fn (Thumb)
        desc_ptr = mu.reg_read(A.UC_ARM_REG_R1)
        arg = mu.reg_read(A.UC_ARM_REG_R2)
        cb = self.u32_r(desc_ptr + 8)
        self.posted_tasks.append((cb & ~1, arg))
        if (cb & ~1) == 0x0046A5D8:
            self._rec_frame(arg, "capture_complete_46a5d9")
        elif (cb & ~1) == ADDR_AF5590:
            self._rec_frame(arg, "ts_enqueue_posted")
        self._return_from_stub(mu, 0)

    def _stub_af06ce(self, mu):
        # Called inside 0x00AF9904(work_item) with r0 = frame_obj, r1 = 1
        fobj = mu.reg_read(A.UC_ARM_REG_R0)
        fid = self.frame_obj_to_id.get(fobj, -1)
        if fid in self.per_frame:
            self.per_frame[fid]["af9904"] += 1
        self.events.append(("af9904", fid))
        self._return_from_stub(mu, 0)

    def _stub_lamp_0x1002(self, mu):
        # Leaf emitter inside real 0x00AFAE44: sends UIPC 0x1002 NID_END_EXPOSURE_NOTIFY
        fid = self.frame_obj_to_id.get(self.current_frame_obj, -1)
        if fid in self.per_frame:
            self.per_frame[fid]["s6_afae44"] = self.per_frame[fid].get("s6_afae44", 0) + 1
            self.per_frame[fid]["lamp_0x1002"] = self.per_frame[fid].get("lamp_0x1002", 0) + 1
        self.events.append(("lamp_0x1002", fid))
        self._return_from_stub(mu, 0)

    def _stub_stage6_submit_ts(self, mu):
        # 0x00AF40EC(work_item, stage=6, 0)
        wi = mu.reg_read(A.UC_ARM_REG_R0)
        self.u32_w(wi + 0x20, mu.reg_read(A.UC_ARM_REG_R1))
        self.stage6_submissions.append(("timeshift", wi))
        self._rec_frame(wi, "submitted_stage6")
        self._return_from_stub(mu, 1)

    def _stub_stage6_submit_norm(self, mu):
        # 0x0047C700(work_item)
        wi = mu.reg_read(A.UC_ARM_REG_R0)
        self.stage6_submissions.append(("normal", wi))
        self._rec_frame(wi, "submitted_stage6")
        self._return_from_stub(mu, 0)

    def _stub_list_push_back(self, mu):
        # 0x00AED616(list_head_ptr=ctrl+4, iter_ptr_to_sentinel, val_ptr=&work_item)
        # Real std::list layout: ctrl+4 = sentinel.next, ctrl+8 = sentinel.prev, ctrl+0xC = q_count
        # Node layout: [0]=next, [4]=prev, [8]=work_item
        sentinel = mu.reg_read(A.UC_ARM_REG_R0)
        val_ptr = mu.reg_read(A.UC_ARM_REG_R2)
        work_item = self.u32_r(val_ptr)
        ctrl = sentinel - 4
        node = self.node_free_list.pop() if self.node_free_list else self.alloc(16)
        old_tail = self.u32_r(sentinel + 4)
        self.u32_w(node + 0, sentinel)
        self.u32_w(node + 4, old_tail)
        self.u32_w(node + 8, work_item)
        self.u32_w(old_tail + 0, node)
        self.u32_w(sentinel + 4, node)
        q = self.u32_r(ctrl + 0x0C) + 1
        self.u32_w(ctrl + 0x0C, q)
        self._return_from_stub(mu, 0)

    def _stub_list_node_free(self, mu):
        node = mu.reg_read(A.UC_ARM_REG_R1)
        self.node_free_list.append(node)
        self._return_from_stub(mu, 0)

    def _stub_step(self, name: str):
        def fn(mu):
            wi = mu.reg_read(A.UC_ARM_REG_R0)
            self._rec_frame(wi, name)
            fobj = self.u32_r(wi) if wi else self.current_frame_obj
            fid = self.frame_obj_to_id.get(fobj, -1)
            pf = self.per_frame.get(fid)
            if pf is not None:
                if name == "s5_48b57c":
                    # Real Stage_BranchForLvRead spawns Stage 0x12 -> 0x13 (SIG_4000) -> 0x14 (SIG_8000)
                    pf["lv_branch_spawned"] += 1
                elif name == "s5_48d444":
                    # Real Stage_WaitCallback_PreReviewBranch waits 10,000 ms for 0x4000
                    if pf["lv_branch_spawned"] == 0:
                        pf["wait_4000_timeout"] += 1
                elif name == "s5_48cb50":
                    # Real Stage_WaitCallback_OpdBranch waits 10,000 ms for 0x8000
                    if pf["lv_branch_spawned"] == 0:
                        pf["wait_8000_timeout"] += 1
            if name in ("s6_arw_finish_47c6a0", "s6_discard_free_47c800"):
                # Release 1 active RAW buffer slot; when ap_owns_saved_raw is True (real a6700
                # firmware behavior proven on v5.7.3), only CP-discarded frames increment CP
                # pool.free (+0x20) while saved frames hand RAW ownership to AP.
                ref = self.u32_r(ADDR_RAW_POOL + 0x2C)
                if ref > 0:
                    self.u32_w(ADDR_RAW_POOL + 0x2C, ref - 1)
                w = pf.get("raw_weight", 0) if pf is not None else 0
                if w and not (self.ap_owns_saved_raw and name == "s6_arw_finish_47c6a0"):
                    self.u32_w(ADDR_RAW_POOL + 0x20, self.u32_r(ADDR_RAW_POOL + 0x20) + w)
            self._return_from_stub(mu, 0)
        return fn

    def _on_code(self, mu, address, size, _user_data):
        if address in self.stop_addrs:
            self.hit_stop = address
            mu.emu_stop()
            return
        if address == TRAP_LR:
            self.hit_stop = TRAP_LR
            mu.emu_stop()
            return

        # Model CP15 / CPSR / DACR instructions in UIPC v4 handler and cp_vdf_token_hook
        kind = CP15_UIPC.get(address) or CP15_HOOKS.get(address)
        if kind is not None:
            if kind == "mrs_cpsr_r9":
                mu.reg_write(A.UC_ARM_REG_R9, self.cpsr)
            elif kind == "mrs_cpsr_r12":
                mu.reg_write(A.UC_ARM_REG_R12, self.cpsr)
            elif kind == "cpsid_i":
                self.cpsr |= 0x80
            elif kind == "msr_cpsr_r9":
                v = mu.reg_read(A.UC_ARM_REG_R9)
                self.cpsr = (self.cpsr & ~0xFF) | (v & 0xFF)
            elif kind == "msr_cpsr_r12":
                v = mu.reg_read(A.UC_ARM_REG_R12)
                self.cpsr = (self.cpsr & ~0xFF) | (v & 0xFF)
            elif kind == "mrc_dacr_r8":
                mu.reg_write(A.UC_ARM_REG_R8, self.dacr)
            elif kind == "mcr_dacr_r2":
                self.dacr = mu.reg_read(A.UC_ARM_REG_R2)
            elif kind == "mcr_dacr_r8":
                self.dacr = mu.reg_read(A.UC_ARM_REG_R8)
            mu.reg_write(A.UC_ARM_REG_PC, (address + size) | 1)
            return

        stub = self.stubs.get(address)
        if stub is not None:
            stub(mu)

    def call_thumb(self, addr: int, r0=0, r1=0, r2=0, r3=0,
                   init_cpsr=IRQ_ON, check_callee_saved=False) -> dict:
        sentinels = {
            A.UC_ARM_REG_R4: 0x44444444, A.UC_ARM_REG_R5: 0x55555555,
            A.UC_ARM_REG_R6: 0x66666666, A.UC_ARM_REG_R7: 0x77777777,
            A.UC_ARM_REG_R8: 0x88888888, A.UC_ARM_REG_R9: 0x99999999,
            A.UC_ARM_REG_R10: 0xAAAAAAAA, A.UC_ARM_REG_R11: 0xBBBBBBBB,
        }
        self.cpsr = init_cpsr
        self.mu.reg_write(A.UC_ARM_REG_CPSR, init_cpsr | 0x20)  # Thumb bit
        self.mu.reg_write(A.UC_ARM_REG_SP, SP0)
        self.mu.reg_write(A.UC_ARM_REG_LR, TRAP_LR | 1)
        self.mu.reg_write(A.UC_ARM_REG_R0, r0 & 0xFFFFFFFF)
        self.mu.reg_write(A.UC_ARM_REG_R1, r1 & 0xFFFFFFFF)
        self.mu.reg_write(A.UC_ARM_REG_R2, r2 & 0xFFFFFFFF)
        self.mu.reg_write(A.UC_ARM_REG_R3, r3 & 0xFFFFFFFF)
        for reg, val in sentinels.items():
            self.mu.reg_write(reg, val)

        self.stop_addrs = {TRAP_LR}
        self.hit_stop = None
        self.mu.emu_start(addr | 1, TRAP_LR, count=200000)
        end_pc = self.mu.reg_read(A.UC_ARM_REG_PC) & ~1
        assert end_pc == TRAP_LR or self.hit_stop == TRAP_LR, (
            f"Did not return cleanly from 0x{addr:08X}; pc=0x{end_pc:08X}"
        )

        if check_callee_saved:
            assert self.mu.reg_read(A.UC_ARM_REG_SP) == SP0, "SP corrupted!"
            for reg, val in sentinels.items():
                got = self.mu.reg_read(reg)
                assert got == val, f"Callee-saved reg {reg} clobbered: 0x{got:08X} != 0x{val:08X}"
            assert (self.cpsr & 0xFF) == (init_cpsr & 0xFF), f"CPSR mode/IRQ corrupted: 0x{self.cpsr:X} != 0x{init_cpsr:X}"

        return {
            "r0": self.mu.reg_read(A.UC_ARM_REG_R0),
            "cpsr": self.cpsr,
            "sp": self.mu.reg_read(A.UC_ARM_REG_SP),
        }

    def send_uipc_v4_batch(self, entries: list) -> int:
        """Send a real Pilot CP UIPC v4 batch message through 0x004A7E52 -> 0x00C12D68!"""
        # Pilot v0.2.1 UIPC v4 wire format:
        #   Header (8 B): cmd=0x7E, ver=4, flags=0, reserved=0, seq(u32)
        #   Entry (6 B + len): addr(u32), len(u16), data[len]
        body = bytearray()
        for addr, data in entries:
            body += struct.pack("<IH", addr, len(data)) + bytes(data)
        msg = bytes([0x7E, 4, 0, 0]) + struct.pack("<I", self.uipc_seq) + bytes(body)
        self.uipc_seq += 1

        # Stock receive loop stores UIPC payload length at [r6 - 8]
        self.u32_w(self.uipc_msg_addr - 8, len(msg))
        self.mu.mem_write(self.uipc_msg_addr, msg)
        self.cpsr = IRQ_ON
        self.dacr = DACR0
        self.mu.reg_write(A.UC_ARM_REG_CPSR, IRQ_ON | 0x20)
        self.mu.reg_write(A.UC_ARM_REG_SP, SP0)
        self.mu.reg_write(A.UC_ARM_REG_LR, TRAP_LR | 1)
        self.mu.reg_write(A.UC_ARM_REG_R6, self.uipc_msg_addr)
        self.stop_addrs = set(UIPC_STOPS.keys())
        self.hit_stop = None
        self.mu.emu_start(ADDR_UIPC_HOOK | 1, TRAP_LR, count=2000000)
        assert self.hit_stop == 0x004A7E78, f"UIPC v4 did not hit free-msg path: {self.hit_stop}"
        assert self.dacr == DACR0, f"DACR not restored: 0x{self.dacr:08X}"
        assert (self.cpsr & 0xFF) == (IRQ_ON & 0xFF), f"CPSR not restored: 0x{self.cpsr:X}"
        r0 = self.mu.reg_read(A.UC_ARM_REG_R0)
        magic, seq, res, _ = struct.unpack("<4I", self.mu.mem_read(ADDR_UIPC_STATUS, 16))
        assert magic == 0x50544348 and res == 0 and r0 == 0, (
            f"UIPC v4 failed: magic=0x{magic:08X} r0={r0} res={res}"
        )
        return r0

    def deploy_hooks_via_uipc_v4(self) -> None:
        """Deploy cp_hooks_a6700.bin (<=2648 B) and arm all 4 hooks purely through UIPC v4!"""
        # Chunk blob into 128 B v4 entries (well within UIPC buffer limit)
        off = 0
        while off < len(HOOKS_BLOB):
            chunk = HOOKS_BLOB[off:off + 128]
            self.send_uipc_v4_batch([(HOOKS_CODE_BASE + off, chunk)])
            off += len(chunk)
        # Verify exact bytes landed in CP RAM cave
        assert bytes(self.mu.mem_read(HOOKS_CODE_BASE, len(HOOKS_BLOB))) == HOOKS_BLOB
        # Atomically arm all 4 x 4-byte branch hooks in a SINGLE v4 batch!
        self.send_uipc_v4_batch(list(PATCH_BYTES.items()))


    def disarm_hooks_via_uipc_v4(self) -> None:
        """Atomically restore original 4 x 4-byte instructions via UIPC v4!"""
        self.send_uipc_v4_batch(list(STOCK_BYTES.items()))


    def make_frame(self, frame_id: int, kind: int = 2, bbc: int = 0,
                   ts_ticks: int = 100000, raw_fmt: int = 0x00050504) -> tuple:
        """Allocate a realistic CP frame_obj (0x6800 B) + work_item (0x40 B)."""
        fobj = self.alloc(0x6800, align=64)
        wi = self.alloc(0x40, align=16)
        self.u32_w(wi + 0x00, fobj)
        self.u32_w(fobj + 0x210, frame_id)
        self.u32_w(fobj + 0x218, 1)         # continuous Hi+ capture type (tbb[1] -> 0x47a7d0 Timeshift branch!)
        self.u8_w(fobj + 0x9F5, 0)          # valid capture flag byte (guard requires 0)
        self.u32_w(fobj + 0xBA0, ts_ticks)  # capture timestamp
        self.u32_w(fobj + 0xBBC, bbc)       # 0 = α6700 non-stacked; 4 = stacked AsyncLV
        self.u32_w(fobj + 0x5C18, 0)        # normal capture
        self.u32_w(fobj + 0x5ECC, raw_fmt)  # RAW format code (0x50504=cRAW w1, 0x50505/0x31E=w2, 0x5056E/0x320=w4, 0=JPEG)
        self.u32_w(fobj + 0x6080, 1)        # 1 for mode==1 via 0x0046A2C2 -> 0x00AF1C0E(1) -> stock Stage 5 seq 6 (0x00476371)
        self.u32_w(fobj + 0x6184, 0)        # error/abort status mask (& 0xBF == 0)
        self.u32_w(fobj + 0x66F0, kind)     # 2 = Timeshift, 0 = normal
        self.u32_w(fobj + 0x66F4, 0xFFFFFFFF)  # -1 = pre-S2 buffered frame (until rec_start)
        self.u32_w(fobj + 0x66FC, ts_ticks)
        self.frame_obj_to_id[fobj] = frame_id
        self.per_frame[frame_id] = {
            "fobj": fobj, "wi": wi, "kind": kind, "bbc": bbc,
            "raw_fmt": raw_fmt, "raw_weight": RAW_FMT_WEIGHTS.get(raw_fmt, 0),
            "vdf_display": 0, "capture_complete_46a5d9": 0, "af9904": 0,
            "lamp_0x1002": 0,
            "lv_branch_spawned": 0, "wait_4000_timeout": 0, "wait_8000_timeout": 0,
            "stage5_seq_fn": 0, "stage6_seq_fn": 0, "class": -1,
        }
        return fobj, wi

    def run_sequence_stepper(self, seq_fn: int, wi: int, max_steps: int = 20) -> list:
        """Execute every step of a stock Stage 5 or Stage 6 TBB sequence function."""
        fobj = self.u32_r(wi)
        self.current_frame_obj = fobj
        step_rcs = []
        for step in range(max_steps):
            self.u8_w(wi + 0x27, step)
            res = self.call_thumb(seq_fn & ~1, r0=wi, check_callee_saved=True)
            rc = res["r0"]
            step_rcs.append(rc)
            if rc in (3, 5):  # 3 = paused/enqueued (seq 9 0xAF97BA), 5 = end of sequence
                break
        return step_rcs

    def process_frame_stage4_and_stage5(self, fobj: int, wi: int,
                                        init_cpsr: int = IRQ_ON,
                                        alloc_raw_slot: bool = True) -> dict:
        """Run a frame through Stage 4 (0x00AF98C2) -> Stage 5 selector -> Stage 5 seq -> (enqueue if seq 9)."""
        self.process_frame_stage4(fobj, wi, init_cpsr, alloc_raw_slot)
        return self.process_frame_stage5(fobj, wi, init_cpsr)

    def process_frame_stage4(self, fobj: int, wi: int,
                             init_cpsr: int = IRQ_ON, alloc_raw_slot: bool = True) -> None:
        fid = self.frame_obj_to_id[fobj]
        self.current_frame_obj = fobj
        if alloc_raw_slot:
            self.u32_w(ADDR_RAW_POOL + 0x2C, self.u32_r(ADDR_RAW_POOL + 0x2C) + 1)
            w = self.per_frame.get(fid, {}).get("raw_weight", 0)
            if w:
                self.u32_w(ADDR_RAW_POOL + 0x1C, self.u32_r(ADDR_RAW_POOL + 0x1C) + w)

        # 1. Stage 4: real 0x0046E374 sets [work_item+0x20] = 4 before running Stage 4.
        #    - On stacked sensor (bbc==4), Stage 4 S4[20/21/34/35/50/51] runs 0x0048B720
        #      (spawning Stage 0x12 -> 0x13 SIG_4000 -> 0x14 SIG_8000) and omits 0xAF98C2 when kind==2.
        #    - On α6700 (bbc!=4), Stage 4 S4[2/3/4] runs 0xAF98C2 and does NOT run 0x0048B720
        #      (so Stage 5 MUST run 0x0048B57C Stage_BranchForLvRead!).
        self.u32_w(wi + 0x20, 4)
        if self.u32_r(fobj + 0xBBC) == 4:
            self.per_frame[fid]["lv_branch_spawned"] += 1
        if not (self.u32_r(fobj + 0xBBC) == 4 and self.u32_r(fobj + 0x66F0) == 2):
            self.call_thumb(ADDR_AFAE44, r0=wi, init_cpsr=init_cpsr, check_callee_saved=True)
            self.call_thumb(ADDR_AF98C2, r0=wi, init_cpsr=init_cpsr, check_callee_saved=True)

    def process_frame_stage5(self, fobj: int, wi: int, init_cpsr: int = IRQ_ON) -> dict:
        fid = self.frame_obj_to_id[fobj]
        self.current_frame_obj = fobj
        # 2. Stage 5 selector: real 0x0046E374 sets [work_item+0x20] = 5 before Stage 5!
        self.u32_w(wi + 0x20, 5)
        out_desc = self.alloc(32)
        self.call_thumb(ADDR_STAGE5_SEL, r0=out_desc, r1=wi, init_cpsr=init_cpsr, check_callee_saved=True)
        s5_fn = self.u32_r(out_desc + 8)
        self.per_frame[fid]["stage5_seq_fn"] = s5_fn

        # 3. Execute selected Stage 5 sequence (e.g. 0x004762DD seq 4 OR 0x00476459 / custom a6700 seq 9)
        self.posted_tasks.clear()
        self.stage6_submissions.clear()
        step_rcs = self.run_sequence_stepper(s5_fn, wi)

        # 4. Drain any posted Timeshift enqueue callbacks (0x00AF5590 -> 0x0046E808 -> FSM -> prune!)
        for cb, arg in list(self.posted_tasks):
            if cb == ADDR_AF5590:
                self.current_frame_obj = self.u32_r(arg)
                self.call_thumb(ADDR_AF5590, r0=arg, init_cpsr=init_cpsr, check_callee_saved=True)

        # 5. Drain any immediate Stage 6 submissions (from normal Stage 5 OR from prune during enqueue!)
        self.drain_stage6(init_cpsr=init_cpsr)
        return {"s5_fn": s5_fn, "step_rcs": step_rcs}

    def drain_stage6(self, init_cpsr: int = IRQ_ON) -> None:
        while self.stage6_submissions:
            _origin, wi = self.stage6_submissions.pop(0)
            fobj = self.u32_r(wi)
            fid = self.frame_obj_to_id[fobj]
            self.current_frame_obj = fobj
            # Real 0x00AF40EC writes stage_idx = 6 to [work_item + 0x20]!
            self.u32_w(wi + 0x20, 6)
            cls_val = self.u32_r(fobj + 0x5AA0)
            self.per_frame[fid]["class"] = cls_val
            out_desc = self.alloc(32)
            self.call_thumb(ADDR_STAGE6_SEL, r0=out_desc, r1=wi, init_cpsr=init_cpsr, check_callee_saved=True)
            s6_fn = self.u32_r(out_desc + 8)
            self.per_frame[fid]["stage6_seq_fn"] = s6_fn
            self.run_sequence_stepper(s6_fn, wi)

    def dequeue_all(self, discard: int, init_cpsr: int = IRQ_ON) -> int:
        """Drain all frames from TimeshiftQueueController via real stock 0x0046EC58."""
        cnt = 0
        while self.u32_r(ADDR_CTRL + 0x0C) > 0:
            self.call_thumb(ADDR_TS_DEQUE, r0=ADDR_CTRL, r1=discard, init_cpsr=init_cpsr, check_callee_saved=True)
            self.drain_stage6(init_cpsr=init_cpsr)
            cnt += 1
        # Reset first-saved flag like stock 0x00AF5950
        if discard == 1 or self.u32_r(ADDR_CTRL + 0x0C) == 0:
            self.u8_w(ADDR_CTRL + 0x2D, 0)
            self.u32_w(ADDR_CTRL + 0x1C, 0)
        return cnt


def main():
    passed = 0
    total = 0

    def check(cond: bool, msg: str):
        nonlocal passed, total
        total += 1
        if not cond:
            print(f"  [FAIL] {msg}")
            sys.exit(1)
        passed += 1
        print(f"  [PASS] {msg}")

    print(f"=== A6700 Stage 4 CP Hooks Full-Pipeline Unicorn {unicorn.__version__} Emulation ===")
    print(f"Stock cpapp-b.bin: {len(STOCK_BIN)} B | Hook blob: {len(HOOKS_BLOB)} B @ 0x{HOOKS_CODE_BASE:08X}\n")

    # ------------------------------------------------------------------
    # TEST 1: Reproduce Stage 3 Live-Camera Crash on UNHOOKED Stock CP!
    # ------------------------------------------------------------------
    print("[Test 1] Reproduce Stage 3 crash on STOCK α6700 CP (kind=2, obj[0xBBC]=0, no Stage 4 hooks)")
    sim_stock = A6700CpSim(with_uipc_base=True)
    fobj, wi = sim_stock.make_frame(frame_id=1, kind=2, bbc=0)
    sim_stock.process_frame_stage4_and_stage5(fobj, wi)
    pf = sim_stock.per_frame[1]
    check(pf["stage5_seq_fn"] == 0x00476371, f"Stock Stage 5 picked normal seq 6 (0x{pf['stage5_seq_fn']:08X}), NOT seq 9")
    check(sim_stock.u32_r(ADDR_CTRL + 0x0C) == 0, "Stock Timeshift queue stayed EMPTY (ctrl.q == 0)")
    check(pf["class"] == 6 and pf["stage6_seq_fn"] == 0x00476679, f"Classifier returned class={pf['class']} -> Stage 6 seq 8 (0x{pf['stage6_seq_fn']:08X})")
    check(pf["vdf_display"] == 2, f"REPRODUCED LIVE BUG: double VDF vtable[+0x1C] ({pf['vdf_display']}x -> LCD vertical stripes!)")
    check(pf["capture_complete_46a5d9"] == 2 and pf["af9904"] == 2,
          f"REPRODUCED LIVE BUG: double 0x46A5D9 ({pf['capture_complete_46a5d9']}x) & double 0xAF9904 ({pf['af9904']}x -> CP reboot!)")

    # ------------------------------------------------------------------
    # TEST 2: Deploy Stage 4 Hooks via REAL CP UIPC v4 Base Handler!
    # ------------------------------------------------------------------
    print("\n[Test 2] End-to-end deployment of <=2648 B hooks + 4 x 4B branches through real CP UIPC v4 (0x004A7E52)")
    sim = A6700CpSim(with_uipc_base=True)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    sim.deploy_hooks_via_uipc_v4()
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    for site, expected_dst in [
        (ADDR_STAGE5_HOOK_SITE, HOOK_PREQUEUE_VA),
        (ADDR_VDF_HOOK_SITE, HOOK_VDF_TOKEN_VA),
        (ADDR_TS_PRUNE_SITE, HOOK_RAW_PRESSURE_VA),
        (ADDR_AFAE44, HOOK_LAMP_FILTER_VA),
    ]:
        ins = next(md.disasm(bytes(sim.mu.mem_read(site, 4)), site))
        check(ins.mnemonic == "b.w" and ins.op_str == f"#0x{expected_dst:x}",
              f"UIPC v4 armed 0x{site:08X}: {ins.mnemonic} {ins.op_str}")

    # ------------------------------------------------------------------
    # TEST 3: Normal Non-Timeshift Shooting (kind=0) Untouched Passthrough
    # ------------------------------------------------------------------
    print("\n[Test 3] Normal single/burst photo (kind=0) passthrough (both IRQ_ON and IRQ_OFF)")
    for idx, cpsr_in in enumerate([IRQ_ON, IRQ_OFF], start=10):
        fobj, wi = sim.make_frame(frame_id=idx, kind=0, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi, init_cpsr=cpsr_in)
        pf = sim.per_frame[idx]
        check(pf["stage5_seq_fn"] == 0x00476371, f"Normal fid={idx} cpsr=0x{cpsr_in:x} -> normal Stage 5 seq 6")
        check(pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1 and pf["lamp_0x1002"] == 1,
              f"Normal fid={idx}: VDF=1, 46A5D9=1, AF9904=1, 0x1002=1 (exact stock)")
    st = sim.read_hook_state()
    check(st["active_tokens"] == 0 and st["vdf_pass"] == 2 and st["preq_pass"] == 2 and st["lamp_filtered"] == 0,
          f"Zero tokens leaked; vdf_pass={st['vdf_pass']} preq_pass={st['preq_pass']} lamp_filtered={st['lamp_filtered']}")

    # ------------------------------------------------------------------
    # TEST 4: Stacked Sensor Compatibility (kind=2, obj[0xBBC]=4)
    # ------------------------------------------------------------------
    print("\n[Test 4] Stacked sensor compatibility (kind=2, obj[0xBBC]=4): VDF hook passthrough")
    fobj, wi = sim.make_frame(frame_id=20, kind=2, bbc=4)
    sim.process_frame_stage4_and_stage5(fobj, wi)
    sim.dequeue_all(discard=1)
    pf = sim.per_frame[20]
    check(pf["stage5_seq_fn"] == 0x00476459 and pf.get("s5_48b57c", 0) == 0 and pf["wait_4000_timeout"] == 0 and pf["wait_8000_timeout"] == 0 and pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1,
          "Stacked bbc=4 path ran stock Stage 5 seq 9 (no double 0x48B57C), 0 wait timeouts, full 0xAF98C2 once in Stage 6")
    check(sim.read_hook_state()["active_tokens"] == 0, "Zero tokens used for bbc=4")

    # ------------------------------------------------------------------
    # TEST 5: α6700 S1 Half-Press (5 frames) -> S1 Release (ALL DISCARDED)
    # ------------------------------------------------------------------
    print("\n[Test 5] α6700 Compressed RAW Pre-Capture: S1 half-press (5 frames) -> S1 release (discard)")
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(100, 105):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    check(sim.u32_r(ADDR_CTRL + 0x0C) == 5, f"5 frames queued in real TimeshiftQueueController (q={sim.u32_r(ADDR_CTRL + 0x0C)})")
    check(sim.read_hook_state()["active_tokens"] == 5, "5 VDF tokens pending for Stage 6")
    # Regression guard for BOTH α6700 timing invariants (v5.7.0 a7c2 alignment):
    #   1) α6700 Stage 5 MUST execute 0x0048B57C (Stage_BranchForLvRead) so WAIT_4000/8000 don't hang.
    #   2) Stage 4 MUST run VDF ONLY, filter Stage-4 0x1002, and DEFER 0x0046A5D9 to Stage 6!
    for fid in range(100, 105):
        pf = sim.per_frame[fid]
        assert pf.get("s5_48b57c", 0) == 1, f"frame {fid} skipped 0x0048B57C Stage_BranchForLvRead!"
        assert pf["wait_4000_timeout"] == 0 and pf["wait_8000_timeout"] == 0, (
            f"frame {fid} timed out 10s+10s in Stage 5 (w4000={pf['wait_4000_timeout']}, w8000={pf['wait_8000_timeout']})"
        )
        assert pf["vdf_display"] == 1 and pf["af9904"] == 0
        assert pf["lamp_0x1002"] == 0, f"frame {fid} leaked Stage-4 0x1002 ({pf['lamp_0x1002']})!"
        assert pf["capture_complete_46a5d9"] == 0, f"frame {fid} prematurely posted 0x46A5D9 in Stage 4!"
    check(True, "All 5 queued frames ran 0x48B57C (0 wait timeouts), 1x early VDF, 0x Stage-4 0x1002, 0x Stage-4 46A5D9 (deferred!)")

    sim.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=4, check_callee_saved=True)
    sim.drain_stage6()
    check(sim.u32_r(ADDR_CTRL + 0x1C) == 0 and sim.u32_r(ADDR_CTRL + 0x0C) == 0,
          "Stock timeshift cancellation event returned the controller to idle and drained its queue")
    for fid in range(100, 105):
        pf = sim.per_frame[fid]
        assert (pf["stage5_seq_fn"] & ~1) >= HOOKS_CODE_BASE and (pf["stage5_seq_fn"] & ~1) < HOOKS_CODE_BASE + len(HOOKS_BLOB)
        assert pf["class"] == 6 and pf["stage6_seq_fn"] == 0x00476679
        assert pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1
        assert pf["lamp_0x1002"] == 0
        assert pf.get("s6_discard_free_47c800", 0) == 1 and pf.get("s6_arw_save_490ca0", 0) == 0
    st = sim.read_hook_state()
    check(st["active_tokens"] == 0 and st["vdf_pub"] == 5 and st["vdf_hit"] == 5 and st["lamp_filtered"] == 5 and sim.u32_r(ADDR_RAW_POOL + 0x2C) == 0,
          f"All 5 discarded cleanly: VDF=1, Stage6 46A5D9=1, AF9904=1, 0x1002=0 (lamp_filtered=5), ARW=0, tokens=0, RAW_ref=0")

    # ------------------------------------------------------------------
    # TEST 6: α6700 S1 Half-Press (6 frames) -> S2 Full-Press (SAVE ALL 6 ARW!)
    # ------------------------------------------------------------------
    print("\n[Test 6] α6700 Compressed RAW Pre-Capture: S1 half-press (6 frames) -> S2 full-press (SAVE ARW)")
    sim.reset_timeshift_ctrl(mode=1, limit=6, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(200, 206):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
        assert sim.per_frame[fid]["capture_complete_46a5d9"] == 0 and sim.per_frame[fid]["lamp_0x1002"] == 0
    dq = sim.dequeue_all(discard=0)
    check(dq == 6, f"S2 full-press dequeued all {dq}/6 buffered frames for saving")
    for idx, fid in enumerate(range(200, 206)):
        pf = sim.per_frame[fid]
        exp_cls = 4 if idx == 0 else 5
        exp_s6 = 0x00476541 if idx == 0 else 0x004765DD
        assert pf.get("s5_48b57c", 0) == 1 and pf["wait_4000_timeout"] == 0 and pf["wait_8000_timeout"] == 0
        assert pf["class"] == exp_cls, f"fid={fid} class={pf['class']} != {exp_cls}"
        assert pf["stage6_seq_fn"] == exp_s6, f"fid={fid} s6=0x{pf['stage6_seq_fn']:08X} != 0x{exp_s6:08X}"
        assert pf["vdf_display"] == 1, f"fid={fid} VDF={pf['vdf_display']}"
        assert pf["capture_complete_46a5d9"] == 1, f"fid={fid} 46A5D9={pf['capture_complete_46a5d9']}"
        assert pf["lamp_0x1002"] == 1, f"fid={fid} 0x1002={pf['lamp_0x1002']} != 1"
        assert pf["af9904"] == 1, f"fid={fid} AF9904={pf['af9904']}"
        assert pf.get("step_48bcc4", 0) == 1, f"fid={fid} 48BCC4={pf.get('step_48bcc4', 0)}"
        assert pf.get("s6_arw_save_490ca0", 0) == 1 and pf.get("s6_arw_finish_47c6a0", 0) == 1
    st = sim.read_hook_state()
    check(st["active_tokens"] == 0 and st["vdf_pub"] == 6 and st["vdf_hit"] == 6 and st["lamp_filtered"] == 6 and sim.u32_r(ADDR_RAW_POOL + 0x2C) == 0,
          "Frame 0 -> class=4 (seq 4), Frames 1..5 -> class=5 (seq 6); all 6 ARWs saved, VDF=1, Stage6 46A5D9=1, Stage6 0x1002=1 (filtered=6), AF9904=1, RAW_ref=0")

    # ------------------------------------------------------------------
    # TEST 7: Long S1 Hold (40 Continuous Frames, limit=5) -> Ring Wrap + Prune + S2 Save
    # ------------------------------------------------------------------
    print("\n[Test 7] Long S1 hold (40 frames > 32-slot ring, limit=5): prune oldest 35 + save newest 5")
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(300, 340):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    check(sim.u32_r(ADDR_CTRL + 0x0C) == 5, f"Queue held steady at 5 frames after 40 captures")
    sim.dequeue_all(discard=0)
    saved_fids = [fid for fid in range(300, 340) if sim.per_frame[fid].get("s6_arw_save_490ca0", 0) == 1]
    disc_fids = [fid for fid in range(300, 340) if sim.per_frame[fid].get("s6_discard_free_47c800", 0) == 1]
    check(saved_fids == list(range(335, 340)) and disc_fids == list(range(300, 335)),
          f"Exact FIFO: oldest 35 discarded (300..334), newest 5 saved (335..339)")
    for fid in range(300, 340):
        pf = sim.per_frame[fid]
        exp_lamp = 1 if fid >= 335 else 0
        assert pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1
        assert pf["lamp_0x1002"] == exp_lamp, f"fid={fid} lamp_0x1002={pf['lamp_0x1002']} != {exp_lamp}"
    st = sim.read_hook_state()
    check(st["vdf_overwrite"] == 0 and st["active_tokens"] == 0 and st["vdf_pub"] == 40 and st["vdf_hit"] == 40 and st["lamp_filtered"] == 40,
          f"Zero token overwrites across 40 frames (pub={st['vdf_pub']}, hit={st['vdf_hit']}, lamp_filtered={st['lamp_filtered']}, active=0)")

    # ------------------------------------------------------------------
    # TEST 8: RAW Pool Pressure Protection (Rule A Hard Cap + Rule B Async-Safe Reactive)
    # ------------------------------------------------------------------
    print("\n[Test 8] RAW pool pressure protection (pool_lim=24, headroom=6 -> safe_max_q=18)")
    # 8a: Rule A - user configures limit=22 (> safe_max_q=18), enqueues 22 frames -> capped at 18!
    sim.reset_timeshift_ctrl(mode=1, limit=22, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(400, 422):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    st = sim.read_hook_state()
    q_after = sim.u32_r(ADDR_CTRL + 0x0C)
    check(q_after <= 18 and st["raw_prune"] >= 4,
          f"Rule A capped queue at q={q_after} <= 18 (raw_prune={st['raw_prune']}, peak_ref={st['raw_peak_ref']})")
    sim.dequeue_all(discard=1)
    check(sim.read_hook_state()["active_tokens"] == 0 and sim.u32_r(ADDR_RAW_POOL + 0x2C) == 0,
          "Rule A post-drain clean: tokens=0, RAW_ref=0")

    # 8b: Rule B - async-safe reactive pruning (high pool used_u=[0x1C]-[0x20]=20 with q=5 -> prunes EXACTLY 1!)
    sim.reset_timeshift_ctrl(mode=1, limit=10, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(500, 505):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    # Simulate external/in-flight RAW buffers pushing used_u = [0x1C]-[0x20] to 20 (>= 18) WITHOUT dropping synchronously
    sim.u32_w(ADDR_RAW_POOL + 0x1C, sim.u32_r(ADDR_RAW_POOL + 0x20) + 20)
    # Call real 0x00AF591E(ctrl, 1) -> 0x00AF5968 -> cp_raw_pressure_hook directly (WITHOUT draining Stage 6 yet!)
    sim.stage6_submissions.clear()
    sim.call_thumb(ADDR_AF591E, r0=ADDR_CTRL, r1=1, check_callee_saved=True)
    q_mid = sim.u32_r(ADDR_CTRL + 0x0C)
    st_b = sim.read_hook_state()
    check(q_mid == 4 and st_b["raw_prune"] == 1 and len(sim.stage6_submissions) == 1,
          f"Rule B async-safe: pruned EXACTLY 1 frame (q 5->4), did NOT drain entire buffer!")
    # Repeated high pressure still never drops below min_keep=2!
    for _ in range(5):
        sim.u32_w(ADDR_RAW_POOL + 0x1C, sim.u32_r(ADDR_RAW_POOL + 0x20) + 22)
        sim.call_thumb(ADDR_AF591E, r0=ADDR_CTRL, r1=1, check_callee_saved=True)
    check(sim.u32_r(ADDR_CTRL + 0x0C) == 2, f"Rule B respected min_keep=2 floor (q={sim.u32_r(ADDR_CTRL + 0x0C)})")

    # A full pool must recover even when both cached frames are at the normal
    # retention floor. The injected occupancy represents RAW held outside S1.
    for headroom, free_units, discards in ((2, 0, 2), (6, 0, 2), (2, 2, 1), (6, 2, 1)):
        sim.reset_timeshift_ctrl(mode=1, limit=15, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=headroom, min_keep=2)
        for fid in (560, 561):
            frame, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0, raw_fmt=0x50505)
            sim.process_frame_stage4_and_stage5(frame, wi)
        sim.u32_w(ADDR_RAW_POOL + 0x1C, sim.u32_r(ADDR_RAW_POOL + 0x20) + 24 - free_units)
        sim.stage6_submissions.clear()
        sim.call_thumb(ADDR_AF591E, r0=ADDR_CTRL, r1=1, check_callee_saved=True)
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 2 - discards and
              len(sim.stage6_submissions) == discards,
              f"Reserve {headroom}, free units {free_units}: scheduled {discards} cached RAW discards")
        sim.drain_stage6()
        check(sim.u32_r(ADDR_RAW_POOL + 0x1C) - sim.u32_r(ADDR_RAW_POOL + 0x20) == 20,
              f"Reserve {headroom}, free units {free_units}: two RAW allocations fit after drain")
        sim.dequeue_all(discard=1)
        check(sim.read_hook_state()["active_tokens"] == 0,
              f"Reserve {headroom}, free units {free_units}: no residual VDF tokens")

    # 8c: Real 0x0046C638 RAW format weight sensitivity (incl. pool_cap > 64 without false clamp!)
    for fmt_i, (raw_fmt, exp_w, pool_cap) in enumerate([
        (0x00050504, 1, 24),   # cRAW
        (0x00050505, 2, 48),   # lossless S/M
        (0x0000031E, 2, 48),   # a6700-specific weight-2
        (0x0005056E, 4, 96),   # uncompressed RAW
        (0x00000320, 4, 96),   # a6700-specific weight-4 (>64 cap!)
    ]):
        sim.reset_timeshift_ctrl(mode=1, limit=22, pool_lim=pool_cap)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        for idx_f in range(22):
            fobj_w, wi_w = sim.make_frame(frame_id=5000 + fmt_i * 100 + idx_f,
                                          kind=2, bbc=0, raw_fmt=raw_fmt)
            sim.process_frame_stage4_and_stage5(fobj_w, wi_w)
        st_w = sim.read_hook_state()
        q_w = sim.u32_r(ADDR_CTRL + 0x0C)
        check(q_w <= 18 and st_w["raw_prune"] >= 4 and st_w["last_pool_lim"] == pool_cap,
              f"Weight={exp_w} fmt=0x{raw_fmt:X} cap={pool_cap} -> q={q_w}<=18 (prune={st_w['raw_prune']}, peak_u={st_w['raw_peak_ref']})")
        sim.dequeue_all(discard=1)
        check(sim.read_hook_state()["active_tokens"] == 0, f"Weight={exp_w} fmt=0x{raw_fmt:X} clean drain")

    # JPEG (raw_fmt=0) passes through cp_raw_pressure_hook without RAW pool pruning
    sim.reset_timeshift_ctrl(mode=1, limit=10, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for j in range(10):
        fj, wj = sim.make_frame(frame_id=9500 + j, kind=2, bbc=0, raw_fmt=0)
        sim.process_frame_stage4_and_stage5(fj, wj)
    check(sim.u32_r(ADDR_CTRL + 0x0C) == 10 and sim.read_hook_state()["raw_prune"] == 0,
          "JPEG (raw_fmt=0) skips RAW-weight pruning (q=10, raw_prune=0)")
    sim.dequeue_all(discard=1)
    sim.drain_stage6()
    sim.dequeue_all(discard=1)
    check(sim.read_hook_state()["active_tokens"] == 0, "Rule B post-drain tokens=0")

    # ------------------------------------------------------------------
    # TEST 9: Mid-Flight Disable Drain (User turns Pre-Capture OFF while 4 frames buffered)
    # ------------------------------------------------------------------
    print("\n[Test 9] Mid-flight disable drain (G+0xF0 cleared while 4 frames buffered)")
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid in range(600, 604):
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    # AP turns Pre-Capture OFF: clears G+0xF0..0xF3 (new frames get kind=0), keeps hook flags=0xF so in-flight drain safely!
    sim.u32_w(ADDR_G_BASE + 0xF0, 0)
    # Interleaved normal photo (kind=0) while 4 pre-capture frames still drain
    fobj_n, wi_n = sim.make_frame(frame_id=699, kind=0, bbc=0)
    sim.process_frame_stage4_and_stage5(fobj_n, wi_n)
    sim.dequeue_all(discard=1)
    for fid in [600, 601, 602, 603, 699]:
        pf = sim.per_frame[fid]
        assert pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1
    check(sim.read_hook_state()["active_tokens"] == 0,
          "All 4 in-flight kind=2 frames + 1 interleaved normal frame completed with VDF=1, 46A5D9=1, AF9904=1")

    # ------------------------------------------------------------------
    # TEST 10: Time Mode (mode=0, 0.5s = 50x10ms) with Real Stock Timestamp Pruning
    # ------------------------------------------------------------------
    print("\n[Test 10] Time mode (mode=0, limit=50 -> 500ms @ 200kHz ticks) + S2 save")
    # In stock 0x0046EB3C: cutoff = newest_ts + limit * (-2000) = newest_ts - 100000 ticks (500ms)
    # Feed 12 frames spaced 100ms (20000 ticks) apart -> ticks 100000..320000 -> newest 6 within 500ms!
    sim.reset_timeshift_ctrl(mode=0, limit=50, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for idx in range(12):
        fid = 800 + idx
        ts = 100000 + idx * 20000  # 100ms per frame (10 fps)
        fobj, wi = sim.make_frame(frame_id=fid, kind=2, bbc=0, ts_ticks=ts)
        sim.process_frame_stage4_and_stage5(fobj, wi)
    q_tm = sim.u32_r(ADDR_CTRL + 0x0C)
    check(q_tm == 6, f"Time mode 0.5s @ 10fps retained exact 6 frames within 500ms window (q={q_tm})")
    sim.dequeue_all(discard=0)
    saved_tm = [fid for fid in range(800, 812) if sim.per_frame[fid].get("s6_arw_save_490ca0", 0) == 1]
    disc_tm = [fid for fid in range(800, 812) if sim.per_frame[fid].get("s6_discard_free_47c800", 0) == 1]
    check(saved_tm == list(range(806, 812)) and disc_tm == list(range(800, 806)),
          f"Time mode FIFO exact: pruned 800..805, saved 806..811")
    for fid in range(800, 812):
        pf = sim.per_frame[fid]
        assert pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1
    check(sim.read_hook_state()["active_tokens"] == 0, "Time mode zero leaked tokens")

    # ------------------------------------------------------------------
    # TEST 11: Distinct work_item wrapper in Stage 6 + 32-Slot Ring Overflow Guard
    # ------------------------------------------------------------------
    print("\n[Test 11] Distinct Stage 6 work_item wrapper (same frame_obj+frame_id) + ring wrap safety")
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    fobj_w, wi_s4 = sim.make_frame(frame_id=900, kind=2, bbc=0)
    sim.current_frame_obj = fobj_w
    sim.u32_w(wi_s4 + 0x20, 4)
    sim.call_thumb(ADDR_AF98C2, r0=wi_s4, check_callee_saved=True)
    assert sim.per_frame[900]["vdf_display"] == 1 and sim.per_frame[900]["capture_complete_46a5d9"] == 0
    # Allocate a COMPLETELY DIFFERENT work_item pointing to the SAME frame_obj for Stage 6!
    wi_s6 = sim.alloc(0x40, align=16)
    sim.u32_w(wi_s6, fobj_w)
    sim.u32_w(wi_s6 + 0x20, 6)
    sim.call_thumb(ADDR_AF98C2, r0=wi_s6, check_callee_saved=True)
    pf_w = sim.per_frame[900]
    check(pf_w["vdf_display"] == 1 and pf_w["capture_complete_46a5d9"] == 1 and sim.read_hook_state()["active_tokens"] == 0,
          "Token keyed on (frame_obj, frame_id) matched across distinct Stage 4 / Stage 6 work_item structs!")

    # Fill the 32-slot ring without consuming: extra frames use stock completion.
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for k in range(34):
        fobj_o, wi_o = sim.make_frame(frame_id=950 + k, kind=2, bbc=0)
        sim.current_frame_obj = fobj_o
        sim.u32_w(wi_o + 0x20, 4)
        sim.call_thumb(ADDR_AF98C2, r0=wi_o, check_callee_saved=True)
    st_o = sim.read_hook_state()
    check(st_o["vdf_pub"] == 32 and st_o["vdf_overwrite"] == 0 and st_o["active_tokens"] == 32,
          f"32-slot ring preserves older owners: pub={st_o['vdf_pub']} overwrite={st_o['vdf_overwrite']} active={st_o['active_tokens']}")

    # ------------------------------------------------------------------
    # TEST 12: Fault Safety (NULL pointers) + Live UIPC v4 Disarm Revert!
    # ------------------------------------------------------------------
    print("\n[Test 12] NULL safety + atomic live disarm back to 100% stock via UIPC v4")
    # NULL work_item[0] -> VDF hook falls back safely to stock passthrough
    null_wi = sim.alloc(16)
    sim.u32_w(null_wi, 0)
    sim.current_frame_obj = 0
    sim.call_thumb(ADDR_AF98C2, r0=null_wi, check_callee_saved=True)
    check(True, "NULL frame_obj in 0x00AF98C2 passed through safely without crash")

    # Atomically disarm all 3 hooks via UIPC v4 -> stock bytes restored!
    sim.disarm_hooks_via_uipc_v4()
    for site, stock_b in STOCK_BYTES.items():
        check(bytes(sim.mu.mem_read(site, 4)) == stock_b,
              f"UIPC v4 disarmed 0x{site:08X} back to exact stock {stock_b.hex()}")
    # Verify normal photo still works cleanly after disarm
    fobj_post, wi_post = sim.make_frame(frame_id=700, kind=0, bbc=0)
    sim.process_frame_stage4_and_stage5(fobj_post, wi_post)
    pf = sim.per_frame[700]
    check(pf["vdf_display"] == 1 and pf["capture_complete_46a5d9"] == 1 and pf["af9904"] == 1,
          "Post-disarm normal photo runs 100% stock cleanly")

    # ------------------------------------------------------------------
    # TEST 13: In-Flight Frame During Hook Mount (ZCode REPORT-2-runtime note 1)
    # ------------------------------------------------------------------
    print("\n[Test 13] In-flight normal frame (kind=0) crosses Stage 4 BEFORE hook mount -> Stage 5 AFTER mount")
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    # Hooks are currently DISARMED (stock); frame 1000 runs Stage 4 BEFORE mount!
    fobj_if, wi_if = sim.make_frame(frame_id=1000, kind=0, bbc=0)
    sim.current_frame_obj = fobj_if
    sim.u32_w(wi_if + 0x20, 4)
    sim.call_thumb(ADDR_AF98C2, r0=wi_if, check_callee_saved=True)
    # NOW mount all 4 Stage 4 hooks via UIPC v4 while frame 1000 is between Stage 4 and Stage 5!
    sim.deploy_hooks_via_uipc_v4()
    # Frame 1000 now enters Stage 5 (hooked!) -> must pass cleanly to normal seq 6 & Stage 6!
    sim.u32_w(wi_if + 0x20, 5)
    out_desc = sim.alloc(32)
    sim.call_thumb(ADDR_STAGE5_SEL, r0=out_desc, r1=wi_if, check_callee_saved=True)
    s5_fn = sim.u32_r(out_desc + 8)
    sim.stage6_submissions.clear()
    sim.run_sequence_stepper(s5_fn, wi_if)
    sim.drain_stage6()
    pf_if = sim.per_frame[1000]
    check(s5_fn == 0x00476371 and pf_if["vdf_display"] == 1 and pf_if["capture_complete_46a5d9"] == 1 and pf_if["af9904"] == 1,
          "In-flight kind=0 frame during mount finished with exact stock VDF=1, 46A5D9=1, AF9904=1")
    check(sim.read_hook_state()["active_tokens"] == 0, "Zero tokens created/leaked for in-flight kind=0 frame")

    # ------------------------------------------------------------------
    # TEST 14: In-Flight Frame During Hook Unmount (ZCode REPORT-2-runtime note 2)
    # ------------------------------------------------------------------
    print("\n[Test 14] In-flight kind=2 frame safe drain BEFORE unmount vs unsafe premature unmount contrast")
    # 14a: Safe AP protocol (clear G+0xF0 first, wait until q==0 & active_tokens==0, THEN unhook)
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    fobj_d, wi_d = sim.make_frame(frame_id=1001, kind=2, bbc=0)
    sim.process_frame_stage4_and_stage5(fobj_d, wi_d)
    assert sim.read_hook_state()["active_tokens"] == 1
    sim.dequeue_all(discard=1)
    assert sim.read_hook_state()["active_tokens"] == 0
    sim.disarm_hooks_via_uipc_v4()
    pf_d = sim.per_frame[1001]
    check(pf_d["vdf_display"] == 1 and pf_d["capture_complete_46a5d9"] == 1 and pf_d["af9904"] == 1,
          "Safe drain before unmount: VDF=1, 46A5D9=1, AF9904=1, then clean unmount to stock")

    # 14b: Contrast — prove why AP controller's active_tokens==0 gate is ESSENTIAL:
    # if hooks were prematurely disarmed while a kind=2 frame still had a pending token, Stage 6 would double-VDF!
    sim.deploy_hooks_via_uipc_v4()
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    fobj_u, wi_u = sim.make_frame(frame_id=1002, kind=2, bbc=0)
    sim.process_frame_stage4_and_stage5(fobj_u, wi_u)
    assert sim.read_hook_state()["active_tokens"] == 1
    # Prematurely unhook (bypassing AP guard!) -> Stage 6 runs unhooked stock 0xAF98C2 -> double VDF!
    sim.disarm_hooks_via_uipc_v4()
    sim.dequeue_all(discard=1)
    pf_u = sim.per_frame[1002]
    check(pf_u["vdf_display"] == 2 and pf_u["capture_complete_46a5d9"] == 1,
          "Confirmed why AP Unhook guard (q==0 & active_tokens==0 & pool_ref==0) is mandatory: premature unhook causes 2x VDF")

    # ------------------------------------------------------------------
    # TEST 15: Real CP MMU XN=1 Regression Check (.rodata 0x00C46F00 faults, .text 0x00551200 executes)
    # ------------------------------------------------------------------
    print("\n[Test 15] Real CP MMU XN=1 regression: .rodata 0x00C46F00 raises FETCH_PROT while .text 0x00551200 runs")
    sim_xn = A6700CpSim(with_uipc_base=True)
    sim_xn.mu.mem_write(OLD_XN_RODATA_VA, b"\x70\x47")  # bx lr in .rodata (XN=1)
    xn_faulted = False
    try:
        sim_xn.call_thumb(OLD_XN_RODATA_VA)
    except UcError as exc:
        xn_faulted = (exc.errno == unicorn.UC_ERR_FETCH_PROT)
    check(xn_faulted, "Executing in .rodata 0x00C46F00 triggers UC_ERR_FETCH_PROT (reproduces 11-28 live XN crash!)")
    sim_xn.deploy_hooks_via_uipc_v4()
    sim_xn.send_uipc_v4_batch([(STATE_BASE, struct.pack("<IIII", STATE_MAGIC, 0xF, 6, 2))])
    check(struct.unpack("<IIII", bytes(sim_xn.mu.mem_read(STATE_BASE, 16))) == (STATE_MAGIC, 0xF, 6, 2),
          f"UIPC v4 handler 0x00C12D68 RW bounds accepted safe .bss cave 0x{STATE_BASE:08X}")
    sim_xn.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    f_xn, wi_xn = sim_xn.make_frame(frame_id=2001, kind=2, bbc=0)
    sim_xn.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim_xn.process_frame_stage4_and_stage5(f_xn, wi_xn)
    st_xn = sim_xn.read_hook_state()
    check(st_xn["preq_reroute"] == 1 and st_xn["vdf_pub"] == 1,
          "Relocated .text slot 0x00551200 executes cleanly under strict CP MMU XN enforcement")

    # ------------------------------------------------------------------
    # TEST 16: v5.7.2 Safety Guards & Stage-6 Guard-Bypass Invariant
    # ------------------------------------------------------------------
    print("\n[Test 16] v5.7.2 7x frame + 2x global guards + non-0xBF mask + Stage-6 guard-bypass claim")
    sim.deploy_hooks_via_uipc_v4()
    guard_cases = [
        ("fobj+0x218 != 1", lambda f: sim.u32_w(f + 0x218, 0), lambda: None),
        ("fobj+0x9F5 != 0", lambda f: sim.u8_w(f + 0x9F5, 1), lambda: None),
        ("fobj+0x5C18 != 0", lambda f: sim.u32_w(f + 0x5C18, 1), lambda: None),
        ("fobj+0x6080 != 1", lambda f: sim.u32_w(f + 0x6080, 0), lambda: None),
        ("(fobj+0x6184)&0xBF != 0", lambda f: sim.u32_w(f + 0x6184, 0x01), lambda: None),
        ("G+0x73 bit0 == 1", lambda f: sim.u8_w(ADDR_G_BASE + 0x73, 1), lambda: sim.u8_w(ADDR_G_BASE + 0x73, 0)),
        ("CAP_MGR_MODE == 0", lambda f: sim.u32_w(ADDR_CAP_MGR_MODE, 0), lambda: sim.u32_w(ADDR_CAP_MGR_MODE, 3)),
    ]
    for idx_g, (gname, setup_bad, restore_g) in enumerate(guard_cases):
        sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        fg, wig = sim.make_frame(frame_id=3000 + idx_g, kind=2, bbc=0)
        setup_bad(fg)
        sim.process_frame_stage4(fg, wig)
        restore_g()
        st_g = sim.read_hook_state()
        pf_g = sim.per_frame[3000 + idx_g]
        check(st_g["active_tokens"] == 0 and st_g["vdf_pub"] == 0 and st_g["vdf_pass"] == 1 and pf_g["capture_complete_46a5d9"] == 1,
              f"Guard `{gname}` passed through stock Stage 4 (no token published)")

    # Non-0xBF bit (0x40) in +0x6184 must still pass, and Stage 6 MUST claim tokens even if guards flip mid-flight!
    sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
    for fid_m in (3100, 3101):
        fm, wim = sim.make_frame(frame_id=fid_m, kind=2, bbc=0)
        sim.u32_w(fm + 0x6184, 0x40)  # bit 6 excluded by 0xBF mask -> still valid pre-capture!
        sim.process_frame_stage4_and_stage5(fm, wim)
    check(sim.read_hook_state()["active_tokens"] == 2 and sim.read_hook_state()["vdf_pub"] == 2,
          "Mask (fobj+0x6184)&0xBF==0 allows benign bit6=0x40 and publishes 2 tokens")
    # Now mutate CaptureManager mode -> 0 and +0x6184 -> 0x01 BEFORE Stage 6 drains!
    sim.u32_w(ADDR_CAP_MGR_MODE, 0)
    for fid_m in (3100, 3101):
        sim.u32_w(sim.per_frame[fid_m]["fobj"] + 0x6184, 0x01)
    sim.dequeue_all(discard=1)
    st_end = sim.read_hook_state()
    check(st_end["active_tokens"] == 0 and st_end["vdf_hit"] == 2,
          "Stage 6 bypassed mutable Stage-4 guards and claimed both tokens cleanly (active=0)")
    for fid_m in (3100, 3101):
        pf_m = sim.per_frame[fid_m]
        check(pf_m["vdf_display"] == 1 and pf_m["capture_complete_46a5d9"] == 1 and pf_m["af9904"] == 1,
              f"Mid-flight guard transition fid={fid_m}: VDF=1, 46A5D9=1, AF9904=1")

    # ------------------------------------------------------------------
    # TEST 17: v5.7.4 raw_u_base Baseline Reconciliation & Live Pool Protection
    # ------------------------------------------------------------------
    print("\n[Test 17] v5.7.4 raw_u_base reconciliation across 3 weight-2 RAW batches + live pool protection")
    sim.ap_owns_saved_raw = True
    try:
        # 17a: Reproduce v5.7.3 live multi-batch drift WITHOUT raw_u_base reconciliation.
        # Weight-2 RAW (0x00050505), pool_lim=24, headroom=6 (headroom_u=12), min_keep=2, limit=5.
        sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        for i in range(8):
            f_b1, wi_b1 = sim.make_frame(frame_id=4000 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_b1, wi_b1)
        st_b1 = sim.read_hook_state()
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 5 and st_b1["raw_prune"] == 0,
              f"17a Batch 1 S1: full q=5 retained with 0 false prunes (q={sim.u32_r(ADDR_CTRL + 0x0C)}, prune={st_b1['raw_prune']})")
        # S2 saves 5 buffered frames + 3 S2 frames -> CP alloc climbs by 16 without CP free++
        saved_b1 = sim.dequeue_all(discard=0)
        check(saved_b1 == 5 and sim.read_hook_state()["active_tokens"] == 0,
              f"17a Batch 1 S2 saved all 5 pre-capture frames (saved={saved_b1})")
        sim.u32_w(ADDR_RAW_POOL + 0x1C, sim.u32_r(ADDR_RAW_POOL + 0x1C) + 6)  # 3 x weight-2 S2 frames
        raw_u_after_b1 = sim.u32_r(ADDR_RAW_POOL + 0x1C) - sim.u32_r(ADDR_RAW_POOL + 0x20)
        check(raw_u_after_b1 == 16 and sim.u32_r(ADDR_RAW_POOL + 0x2C) == 0,
              f"17a Post-Batch-1 drifted CP raw_u={raw_u_after_b1} (ref=0, matching live v5.7.3 log)")
        # Batch 2 WITHOUT raw_u_base reconciliation -> Rule B clamps q down to min_keep=2!
        for i in range(8):
            f_b2n, wi_b2n = sim.make_frame(frame_id=4100 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_b2n, wi_b2n)
        st_b2n = sim.read_hook_state()
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 2 and st_b2n["raw_prune"] == 6,
              f"17a Repro without reconcile: Batch 2 clamped to q={sim.u32_r(ADDR_CTRL + 0x0C)} (raw_prune={st_b2n['raw_prune']})")
        sim.dequeue_all(discard=1)

        # 17b: With v5.7.4 reconciliation via UIPC v4 (raw_u_base = raw_u_after_b1 = 16)
        sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        sim.u32_w(ADDR_RAW_POOL + 0x1C, 22)
        sim.u32_w(ADDR_RAW_POOL + 0x20, 6)  # raw_u = 16 from Batch 1
        sim.send_uipc_v4_batch([(STATE_BASE + 0x144, struct.pack("<I", 16))])
        check(sim.read_hook_state()["raw_u_base"] == 16,
              "17b UIPC v4 wrote raw_u_base=16 to CP_VA_RAW_U_BASE (0x01ABD944)")
        for i in range(10):
            f_b2, wi_b2 = sim.make_frame(frame_id=4200 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_b2, wi_b2)
        st_b2 = sim.read_hook_state()
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 5 and st_b2["raw_prune"] == 0 and st_b2["raw_peak_ref"] == 12,
              f"17b Batch 2 reconciled: full q=5 retained, raw_prune=0, peak_eff_u={st_b2['raw_peak_ref']}")
        saved_b2 = sim.dequeue_all(discard=0)
        sim.u32_w(ADDR_RAW_POOL + 0x1C, sim.u32_r(ADDR_RAW_POOL + 0x1C) + 6)  # 3 x weight-2 S2 frames
        st_b2_end = sim.read_hook_state()
        raw_u_after_b2 = sim.u32_r(ADDR_RAW_POOL + 0x1C) - sim.u32_r(ADDR_RAW_POOL + 0x20)
        check(saved_b2 == 5 and st_b2_end["active_tokens"] == 0 and st_b2_end["vdf_overwrite"] == 0 and raw_u_after_b2 == 32,
              f"17b Batch 2 saved 5 frames cleanly; post-Batch-2 raw_u={raw_u_after_b2} (> pool_lim=24)")
        for fid_s in range(4205, 4210):
            pf_s = sim.per_frame[fid_s]
            check(pf_s["vdf_display"] == 1 and pf_s["capture_complete_46a5d9"] == 1 and pf_s["af9904"] == 1,
                  f"17b Batch 2 saved fid={fid_s}: VDF=1, 46A5D9=1, AF9904=1")

        # 17c: Batch 3 when drifted raw_u=32 EXCEEDS pool_lim=24, reconciled to raw_u_base=32
        sim.send_uipc_v4_batch([(STATE_BASE + 0x144, struct.pack("<I", raw_u_after_b2))])
        for i in range(10):
            f_b3, wi_b3 = sim.make_frame(frame_id=4300 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_b3, wi_b3)
        st_b3 = sim.read_hook_state()
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 5 and st_b3["raw_prune"] == 0,
              f"17c Batch 3 reconciled (raw_u>cap): full q=5 retained, raw_prune={st_b3['raw_prune']}")
        saved_b3 = sim.dequeue_all(discard=0)
        check(saved_b3 == 5 and sim.read_hook_state()["active_tokens"] == 0 and sim.read_hook_state()["vdf_overwrite"] == 0,
              f"17c Batch 3 saved all 5 pre-capture frames cleanly (saved={saved_b3})")

        # 17d: Back-to-back shooting while SD write is STILL active (raw_u_base held at 16,
        # 5 previously saved frames still unfreed on AP -> eff_u starts at 10 -> Rule B MUST still protect!)
        sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        sim.u32_w(ADDR_RAW_POOL + 0x1C, 26)
        sim.u32_w(ADDR_RAW_POOL + 0x20, 0)  # raw_u=26: 16 reconciled + 10 genuinely still in SD write buffer
        sim.send_uipc_v4_batch([(STATE_BASE + 0x144, struct.pack("<I", 16))])
        for i in range(5):
            f_bb, wi_bb = sim.make_frame(frame_id=4400 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_bb, wi_bb)
        st_bb = sim.read_hook_state()
        check(st_bb["raw_prune"] >= 3 and sim.u32_r(ADDR_CTRL + 0x0C) == 2,
              f"17d Back-to-back during active SD write: Rule B still protected live pool (prune={st_bb['raw_prune']}, q={sim.u32_r(ADDR_CTRL + 0x0C)})")
        sim.dequeue_all(discard=1)

        # 17e: Underflow safety when raw_u_base > raw_u (must saturate to 0, never wrap uint32!)
        sim.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        sim.init_hook_state(flags=0xF, headroom=6, min_keep=2)
        sim.send_uipc_v4_batch([(STATE_BASE + 0x144, struct.pack("<I", 100))])
        for i in range(6):
            f_uf, wi_uf = sim.make_frame(frame_id=4500 + i, kind=2, bbc=0, raw_fmt=0x00050505)
            sim.process_frame_stage4_and_stage5(f_uf, wi_uf)
        st_uf = sim.read_hook_state()
        check(sim.u32_r(ADDR_CTRL + 0x0C) == 5 and st_uf["raw_prune"] == 0 and st_uf["raw_peak_ref"] == 0,
              f"17e Underflow guard (raw_u_base=100 > raw_u): saturated to 0, q=5, prune=0, peak={st_uf['raw_peak_ref']}")
        sim.dequeue_all(discard=1)
    finally:
        sim.ap_owns_saved_raw = False

    print(f"\n=== ALL {passed}/{total} A6700 STAGE 4 UNICORN PIPELINE CHECKS PASSED! ===")


if __name__ == "__main__":
    main()
