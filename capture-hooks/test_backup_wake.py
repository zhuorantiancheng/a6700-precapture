"""Exercise the original BK write, notification, restore and shutter paths.

Arguments match emu_stage4_pipeline.py. Only OS services and the BK storage
descriptor are fixtures. The stock ARM memcpy and both call sites execute.
"""
from pathlib import Path
import re
import struct

from emu_stage4_pipeline import A, ADDR_G_BASE, IRQ_ON, SP0, A6700CpSim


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


def make_record(enable=True, trigger=0x11):
    data = bytearray((i * 17 + 3) & 255 for i in range(256))
    data[0xF0:0xF4] = bytes.fromhex("10110005" if enable else "00110005")
    data[0xF1] = trigger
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


def halfpress_messages(saved, release_gate=None):
    cp = A6700CpSim(with_uipc_base=True)
    cp.mu.mem_write(ADDR_G_BASE, bytes(saved))
    event, state, target, packet = (cp.alloc(64) for _ in range(4))
    cp.u32_w(event + 0x10, 1)  # S1
    cp.u32_w(state + 0x14, target)
    # Execute the original dispatcher and request packing. Substitute only
    # the queue, message allocation, send and cleanup boundaries.
    sent = []

    def allocate(mu):
        ctx = mu.reg_read(A.UC_ARM_REG_R0)
        assert mu.reg_read(A.UC_ARM_REG_R1) == 0x90030001
        assert mu.reg_read(A.UC_ARM_REG_R2) == 0x90040193
        assert mu.reg_read(A.UC_ARM_REG_R3) == 16
        cp.u32_w(ctx + 0x00, 0x1234)
        cp.u32_w(ctx + 0x08, 0x90030001)
        cp.u32_w(ctx + 0x10, packet)
        cp._return_from_stub(mu, 0)

    def send(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == 0x90030001
        assert mu.reg_read(A.UC_ARM_REG_R1) == 0x1234
        sent.append(bytes(mu.mem_read(packet, 16)))
        cp._return_from_stub(mu, 0)

    cp.stubs.update({
        0xB04B72: cp._stub_noop_ret0,
        0x62BDAA: allocate,
        0x558AC4: send,
        0x62BDEE: cp._stub_noop_ret0,
    })
    cp.stop_addrs = {0x4A9936}
    for pressed in (1, 0):
        if not pressed and release_gate is not None:
            cp.mu.mem_write(ADDR_G_BASE + 0xF0, release_gate)
        cp.u32_w(event + 0x0C, pressed)
        cp.mu.reg_write(A.UC_ARM_REG_CPSR, IRQ_ON | 0x20)
        cp.mu.reg_write(A.UC_ARM_REG_SP, SP0)
        cp.mu.reg_write(A.UC_ARM_REG_R4, event)
        cp.mu.reg_write(A.UC_ARM_REG_R5, state)
        cp.hit_stop = None
        cp.mu.emu_start(0x4A9503, 0, count=1000)
        assert cp.hit_stop in cp.stop_addrs
        assert cp.u32_r(state + 0x24) == 2 * pressed
    assert all(message[0] == 5 and message[8] == 13 for message in sent)
    return [int.from_bytes(message[2:4], "little") for message in sent]


def copy_record(guarded, source_addr=None, key=G_KEY, size=256, enable=True,
                bulk=False, trigger=0x11):
    cp = A6700CpSim(with_uipc_base=True)
    if guarded:
        install_guard(cp)
    source = ADDR_G_BASE if source_addr is None else cp.alloc(256)
    backup, packet, descriptor = cp.alloc(256), cp.alloc(288), cp.alloc(16)
    data = make_record(enable, trigger)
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
        if trigger in (0x11, 0x21, 0x41):
            data[0xF1] &= ~1
    expected = bytes(data[:size])
    assert cp.mu.mem_read(backup, size) == expected
    assert notifications == [expected]
    return expected


def restore_at_boot(saved, cp=None):
    if cp is None:
        cp = A6700CpSim(with_uipc_base=True)
    keys, destinations, sizes = (
        struct.unpack("<15I", cp.mu.mem_read(address, 60))
        for address in (0x010DF678, 0x010DF5F0, 0x010DF6B8)
    )
    assert (keys[0], destinations[0], sizes[0]) == (G_KEY, ADDR_G_BASE, len(saved))
    records = {}
    for index, (key, size) in enumerate(zip(keys, sizes)):
        descriptor, payload = cp.alloc(16), cp.alloc(size)
        cp.mu.mem_write(payload, bytes(saved) if index == 0 else bytes(size))
        records[key] = descriptor, size, payload
    descriptors = {desc: (size, payload) for desc, size, payload in records.values()}

    def lookup(mu):
        key = mu.reg_read(A.UC_ARM_REG_R0)
        cp._return_from_stub(mu, records[key][0])

    def record_size(mu):
        desc = mu.reg_read(A.UC_ARM_REG_R0)
        cp._return_from_stub(mu, descriptors[desc][0])

    def record_data(mu):
        desc = mu.reg_read(A.UC_ARM_REG_R0)
        cp._return_from_stub(mu, descriptors[desc][1])

    cp.stubs.update({0xBCD466: lookup, 0xBCD4FC: record_size, 0xBCD530: record_data,
                     0x5E8C74: cp._stub_noop_ret0, 0x5E8FBC: cp._stub_noop_ret0})
    # The cold-load call at 0x4ACEDE selects these exact ROM tables. Execute
    # its native group reader, record checks, and memcpy against fixture BK RAM.
    result = cp.call_thumb(0x5047F8, r0=0x010DF678, r1=0x010DF5F0, r2=0x010DF6B8, r3=15,
                           check_callee_saved=True)
    assert result["r0"] == 15
    return bytes(cp.mu.mem_read(ADDR_G_BASE, len(saved)))


if __name__ == "__main__":
    for bulk in (True, False):
        saved_stock = copy_record(False, bulk=bulk)
        saved_fixed = copy_record(True, bulk=bulk)
        stock = first_frame(saved_stock)
        fixed = first_frame(saved_fixed)
        assert stock == (1, 2, 2, 2) and fixed == (0, 1, 1, 1), (stock, fixed)
        assert halfpress_messages(saved_stock) == [0x4038, 0x4039]
        assert halfpress_messages(saved_fixed) == [], saved_fixed[0xF0:0xF4].hex()
        name = "bulk flush" if bulk else "individual save"
        print(f"PASS {name}: no saved S1 trigger, gate/VDF/complete/release {stock} -> {fixed}")
    field = make_record()
    field[0xF0:0xF4] = bytes.fromhex("00110150")
    field = bytearray(restore_at_boot(field))
    assert first_frame(field)[0] == 0 and halfpress_messages(field) == [0x4038, 0x4039]
    assert halfpress_messages(field, bytes.fromhex("00000000")) == [0x4038]
    assert halfpress_messages(field, bytes.fromhex("00100150")) == [0x4038]
    print("PASS clearing G+F1 trigger between S1 edges drops the paired native 0x4039 release")
    field[0xF1] &= ~1
    clean = restore_at_boot(field)
    assert clean == field
    assert first_frame(clean)[0] == 0 and halfpress_messages(clean) == []
    print("PASS native boot reader copies the stale or corrected BK record into G before the shutter path")
    print("PASS field G=00110150 emits native S1 request 0x90040193; G=00100150 emits none")
    copy_record(True, source_addr=1)
    copy_record(True, key=0x30074)
    copy_record(True, size=250)
    copy_record(True, enable=False)
    copy_record(True, enable=False, trigger=0x10)
    copy_record(True, enable=False, trigger=0xFF)
    for trigger in (0x21, 0x41):
        copy_record(True, trigger=trigger)
    print("PASS selected trigger bits cleared; foreign sources, keys, lengths and selectors preserved")
