"""Exercise the original BK write, notification and next-start frame paths.

Arguments match emu_stage4_pipeline.py. Only OS services and the BK storage
descriptor are fixtures. The stock ARM memcpy and both call sites execute.
"""
from pathlib import Path
import re
import struct

from emu_stage4_pipeline import A, ADDR_G_BASE, A6700CpSim


HEADER = Path(__file__).with_name("cp_backup_guard_a6700.h").read_text(encoding="ascii")
G_KEY = 0x00030072
MEMCPY = 0x00612240


def constant(name):
    return int(re.search(rf"^#define {name} (0x[0-9A-F]+)u$", HEADER, re.MULTILINE)[1], 16)


def install_guard(cp):
    blob = HEADER.split("CP_BACKUP_GUARD_BLOB[] = {", 1)[1].split("};", 1)[0]
    code = bytes(int(word, 16) for word in re.findall(r"0x([0-9A-F]{2})\b", blob))
    cp.send_uipc_v4_batch([(constant("CP_BACKUP_GUARD_BASE"), code)])
    for name in ("CP_BACKUP_RAM", "CP_BACKUP_NOTIFY"):
        address = constant(name + "_SITE")
        assert cp.u32_r(address) == constant(name + "_STOCK")
        patch = constant(name + "_PATCH")
        cp.send_uipc_v4_batch([(address, struct.pack("<I", patch))])
        assert cp.u32_r(address) == patch


def make_record(enable=True):
    data = bytearray((i * 17 + 3) & 255 for i in range(256))
    data[0xF0:0xF4] = bytes.fromhex("10110005" if enable else "00110005")
    return data


def first_frame(saved):
    cp = A6700CpSim(with_uipc_base=True)
    cp.mu.mem_write(ADDR_G_BASE, bytes(saved))
    # Same stock predicate used to publish the capture-mode Timeshift flag.
    gate = cp.call_thumb(0xB1B378, r0=1, check_callee_saved=True)["r0"]
    frame, item = cp.make_frame(1, kind=2 if gate else 0, bbc=0)
    cp.process_frame_stage4_and_stage5(frame, item)
    frame = cp.per_frame[1]
    return gate, frame["vdf_display"], frame["capture_complete_46a5d9"], frame["af9904"]


def copy_record(guarded, source_addr=None, key=G_KEY, size=256, enable=True, bulk=False):
    cp = A6700CpSim(with_uipc_base=True)
    if guarded:
        install_guard(cp)
    source = ADDR_G_BASE if source_addr is None else cp.alloc(256)
    backup, packet, descriptor = cp.alloc(256), cp.alloc(288), cp.alloc(16)
    data = make_record(enable)
    cp.mu.mem_write(source, bytes(data))
    notifications = []

    def alloc_notification(mu):
        assert mu.reg_read(A.UC_ARM_REG_R2) == size + 13
        cp.u32_w(mu.reg_read(A.UC_ARM_REG_R1), packet)
        cp._return_from_stub(mu, 0)

    def send_notification(mu):
        start = mu.reg_read(A.UC_ARM_REG_R1)
        assert start == packet and cp.u32_r(start) == key
        notifications.append(bytes(mu.mem_read(start + 12, size)))
        cp._return_from_stub(mu, 0)

    cp.stubs.update({
        0xBCD726: cp._stub_ret_const(0),
        0x5E8E80: cp._stub_noop_ret0,
        0x5E8FBC: cp._stub_noop_ret0,
        0xBCCB64: cp._stub_ret_const(size),
        0xBCD466: cp._stub_ret_const(descriptor),
        0xBCD56E: cp._stub_ret_const(8),  # Record also publishes a notification.
        0xBCD578: cp._stub_ret_const(0),
        0xBCD4FC: cp._stub_ret_const(size),
        0xBCD530: cp._stub_ret_const(backup),
        0x559190: alloc_notification,
        0xBCFBC4: cp._stub_noop_ret0,
        0x558AC4: send_notification,
    })
    if bulk:
        keys, addresses = cp.alloc(8), cp.alloc(4)
        cp.u32_w(keys, key)
        cp.u32_w(addresses, source)
        cp.call_thumb(0x5503F8, r0=3, r1=keys, r2=addresses, check_callee_saved=True)
    else:
        cp.call_thumb(0xBCCF2E, r0=3, r1=key, r2=source, check_callee_saved=True)
    assert cp.mu.mem_read(source, 256) == bytes(data)
    if guarded and source_addr is None and key == G_KEY and size == 256:
        data[0xF0] &= ~0x10
    expected = bytes(data[:size])
    assert cp.mu.mem_read(backup, size) == expected
    assert notifications == [expected]
    return expected


if __name__ == "__main__":
    for bulk in (True, False):
        stock = first_frame(copy_record(False, bulk=bulk))
        fixed = first_frame(copy_record(True, bulk=bulk))
        assert stock == (1, 2, 2, 2) and fixed == (0, 1, 1, 1), (stock, fixed)
        name = "bulk flush" if bulk else "individual save"
        print(f"PASS {name}: persisted gate/VDF/complete/release {stock} -> {fixed}")
    copy_record(True, source_addr=1)
    copy_record(True, key=0x30074)
    copy_record(True, size=250)
    copy_record(True, enable=False)
    print("PASS both copies match byte-for-byte for foreign sources, keys, lengths, and an off record")
