"""Exercise CP hook timing and the AP count decision on firmware v2.00.

Usage: python -B test_playback_completion.py <unicorn_pylib_dir>
            <cpapp-b.bin> <patch.cp.a6700.json> <cp_hooks_a6700.bin> <appFw.so>

The OS callback scheduling and AP sequence descriptors are fixtures. Stage 6
records save/finish calls through the existing simulator's codec stubs. The AP
test executes the 0x011C setter with a stub for its property service.
"""

from collections import deque
import hashlib
from pathlib import Path
import struct
import sys

from emu_stage4_pipeline import (
    A,
    ADDR_CTRL,
    ADDR_G_BASE,
    ADDR_RAW_POOL,
    ADDR_TS_DEQUE,
    ADDR_TS_EVENT,
    SP0,
    STOCK_BIN,
    VDF_CB_ADDR,
    A6700CpSim,
)
from unicorn import Uc, UC_ARCH_ARM64, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_ARM
from unicorn.arm64_const import (
    UC_ARM64_REG_SP,
    UC_ARM64_REG_PC,
    UC_ARM64_REG_LR,
    UC_ARM64_REG_X0,
    UC_ARM64_REG_X1,
    UC_ARM64_REG_X2,
    UC_ARM64_REG_X3,
    UC_ARM64_REG_X4,
    UC_ARM64_REG_X19,
    UC_ARM64_REG_X20,
    UC_ARM64_REG_X23,
    UC_ARM64_REG_X29,
)


CAPTURE_COMPLETE = 0x46A5D8
SEQUENCE_ID = 0x01986604
CAPTURE_MANAGER_MODE = 0x01986608
IN_FLIGHT = 0x01986610
CAPTURE_PLAN_COUNT = 0x01986614
FRAME_ORDINAL = 0x01986618
SHARED_CAPTURE_CONTEXT = 0x0198661C
CAPTURE_CREDITS = 0x01986648
DEFERRED_STATE = 0x0198AEDC
DEFERRED_CAPTURE_HOLD = 0xAF3844
DEFERRED_FRAME_HOLD = 0xAF385E
DEFERRED_NOTIFY = 0x00AF1563
CAPTURE_RELEASE_CALLBACK = 0x469DFC
FRAME_SEQUENCE_ID = 0x5C0C
FRAME_DATA_ID = 0x5BF4
SAVE_SELECTED = 0x6718
ENTER_CAPTURING = 0x46269C
EXIT_CAPTURING = 0x4626DC
READ_CAPTURING = 0xAEC270
SUBMIT_CAPTURE_WORK = 0xAF3F3A
RUN_CAPTURE_WORK = 0xAF3C86
CAP_INIT = 0x48ECB8
CAP_INIT_AFTER_TIMESHIFT_STAMP = 0x48EDD0
CAP_INIT_EPILOGUE = 0x48EF00
TIMESHIFT_REC_START = 0x46981C
TIMESHIFT_REC_STOP = 0x469884
TIMESHIFT_READ_RECORDING = 0xAF5684
TIMESHIFT_COPY_EVENTS = 0xAF56C6
TIMESHIFT_WORK = 0xAF5590
RELEASE_COMMAND = 0x4AA3AC
RELEASE_DISPATCH = 0x4A9038
CAPTURE_TASK = 0x019865E0
S2_INFO = 0x3026
CAPTURE_START_COMMAND = 0x300C
CAPTURE_END_COMMAND = 0x300D
LAST_DETECTION_END = 0x46B0D4
CAPTURE_EVENT_DISPATCH = 0x4A83A8
EE_START_ENABLE_NOTIFY = 0x1016
CAPTURE_START = 0x469958
CAPTURE_CONTINUATION = 0xAF157C
CONFIGURE_CAPTURE_MANAGER = 0xAF1398
CAPTURE_SEQUENCES_INIT = 0xAF7E8C
STAGE2_SELECTOR = 0x4772EC
STAGE2_SEQUENCES = 0x0199B038
STAGE3_SELECTOR = 0x478A94
STAGE3_ENABLE_CAPTURE = 0x46AAA0
POWER_OFF_DETECT = 0x469E70
POWER_OFF_REQUESTED = 0x01986624
POWER_OFF_CALLBACK = 0x01684338
CAPTURE_START_NOTIFY_STEP = 0xAFAC26
CAPTURE_START_NOTIFY = 0x1000
FRAME_DATA_STEP = 0x48BCC4
FRAME_DATA_NOTIFY = 0x1017
STILL_INFO_NOTIFY = 0x1006
STILL_INFO_PACKET_SIZE = 900
DISCARD_FRAME_STEP = 0x47C800
COUNT_NOTIFY = 0x1007
COUNT_BRANCH = 0x46B2F6
COUNT_LOADED = 0x46B26E
COUNT_FINISH = 0x46B24C
RELEASE_RAW_SEQUENCE = 0x46C700
EXPOSURE_JOB_QUEUES = 0x010DE604
EXPOSURE_JOB_POOL_READY = 0x010DE5CC
QUEUE_EXPOSURE_JOB = 0xAF343A
EXPOSURE_QUEUES_IDLE = 0xAF3588
RETIRE_EXPOSURE_JOB = 0xAF2BE2
COUNT_SEND_SITE = 0x46B346
COUNT_SEND_RETURN = 0x46B34A
SEND_TO_AP = 0xB038F6
COUNT_PACKET = struct.Struct("<HHIII")
AP_DISPATCH = 0x34EE118
AP_RECEIVE_DONE = 0x34EE184
AP_ALLOC_COUNT = 0x34EF6DC
AP_COPY_COUNT = 0x34EF6E8
AP_HANDLE_COUNT = 0x3489380
AP_SKIP_COUNT = 0x34893C8
AP_AFTER_REG_CLEAR = 0x3488800
AP_KEEP_ACTIVITY = 0x3488810
AP_CAPTURE_DISPATCH = 0x3489650
AP_DISPATCHED = 0x348967C
AP_COUNT_EVENT = 2
AP_FRAME_DATA_EVENT = 7
AP_STILL_INFO_EVENT = 9
AP_FRAME_INFO_COUNTED = 0x3484F78
AP_STILL_INFO_UNDERFLOW = 0x3488460
AP_STILL_INFO_BALANCED = 0x34885E0
AP_WRITE_FINISHED_EVENT = 10
AP_RELEASE_MEDIA_EVENT = 24
AP_DATA_ENTRY_OPEN = 0x3483794
AP_DATA_ENTRY_CLOSED = 0x3483784
AP_REG_SET = 0x08D2D3A4
AP_REG_ACT = AP_REG_SET + 4
AP_PROP_SERVICE = 0x361810C
AP_COUNT_OBSERVER = 0x1416AA90
AP_STILL_INFO_OBSERVER = 0x1416AA98
AP_FRAME_DATA_OBSERVER = 0x1416ABF0
AP_OBSERVER_VTABLE = 0x4E39E98
AP_OBSERVER_INVOKE = 0x3289560
AP_ENQUEUE_COUNT = 0x3486AC4
AP_ENQUEUE_FRAME_DATA = 0x3486AD0
AP_ENQUEUE_STILL_INFO = 0x3486B0C
AP_PUSH_CAPTURE_DESCRIPTOR = 0x347E24C
AP_CAPTURE_SEQUENCE_ALLOCATOR = 0x34ED634
AP_CAPTURE_SEQUENCE_COUNTER = 0x05381558


class CaptureCompletion(A6700CpSim):
    def __init__(self, native_mode=1):
        super().__init__()
        self.native_mode = native_mode
        self.callbacks = []
        self.notifications = []
        self.signals = []
        self.selected_count = None
        del self.stubs[0xAFD9FA]
        for address in (0xAF23A0, 0xAC6304, 0xAC6074, 0x855892):
            self.stubs[address] = self._stub_noop_ret0
        self.stubs[0xAC5FC4] = self._record_signal
        self.stubs[SEND_TO_AP] = self._record_notification
        self.stubs[0xB287B4] = self._reject_firmware_assert
        self.init_hook_state()
        self.deploy_hooks_via_uipc_v4()
        self.mu.hook_add(UC_HOOK_CODE, self._use_selected_count,
                         begin=COUNT_LOADED, end=COUNT_LOADED)

    def _use_selected_count(self, mu, _address, _size, _user_data):
        # Offline feasibility case only: replace the notifier's local value
        # after the stock load, leaving the CP frame accounting untouched.
        if self.selected_count is not None:
            mu.reg_write(A.UC_ARM_REG_R9, self.selected_count)

    def _stub_task_post(self, mu):
        super()._stub_task_post(mu)
        callback, work = self.posted_tasks[-1]
        if callback == CAPTURE_COMPLETE:
            self.callbacks.append(work)

    def _record_signal(self, mu):
        self.signals.append(mu.reg_read(A.UC_ARM_REG_R0))
        self._return_from_stub(mu)

    def _record_notification(self, mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        size = mu.reg_read(A.UC_ARM_REG_R1)
        payload = bytes(mu.mem_read(address, size))
        if struct.unpack_from("<H", payload, 2)[0] == COUNT_NOTIFY:
            self.notifications.append(payload)
        self._return_from_stub(mu)

    def _reject_firmware_assert(self, mu):
        raise AssertionError(f"Firmware diagnostic at LR={mu.reg_read(A.UC_ARM_REG_LR):#x}")

    def _clear_bytes(self, mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        length = mu.reg_read(A.UC_ARM_REG_R1)
        mu.mem_write(address, bytes(length))
        self._return_from_stub(mu)

    def make_frame(self, *args, **kwargs):
        frame, work = super().make_frame(*args, **kwargs)
        if self.native_mode == 1:
            return frame, work
        self.u32_w(frame + 0x218, self.native_mode)
        flag = self.call_thumb(0xAF1C0E, r0=self.native_mode, check_callee_saved=True)["r0"]
        self.u32_w(frame + 0x6080, flag)
        return frame, work

    def prepare_capture(self, timestamps):
        frame_count = len(timestamps)
        self.u32_w(SEQUENCE_ID, 15)
        self.u32_w(CAPTURE_MANAGER_MODE, 3)
        self.u32_w(IN_FLIGHT, frame_count)
        self.u32_w(0x01986634, self.native_mode)
        self.u32_w(CAPTURE_CREDITS, frame_count + 1)
        self.u32_w(0x01684340, 15)  # capture-context key
        self.u8_w(ADDR_G_BASE + 0xF0, 0x10)

        frames = []
        for frame_id, timestamp in enumerate(timestamps, start=2):
            frame, work = self.make_frame(frame_id=frame_id, ts_ticks=timestamp)
            self.u32_w(frame + FRAME_SEQUENCE_ID, self.u32_r(SEQUENCE_ID))
            self.u32_w(frame + 0x5C10, frame_count + 2)
            self.process_frame_stage4_and_stage5(frame, work)
            frames.append((frame, work))
        assert self.callbacks == []
        assert self.u32_r(ADDR_CTRL + 0x0C) == frame_count
        return frames

    def finish_capture(self, frames, selection):
        self.drain_stage6()
        assert self.callbacks == [work for _, work in frames], (
            "Stage 6 must not post a second CP completion"
        )
        assert self.u32_r(ADDR_CTRL + 0x0C) == 0
        assert self.read_hook_state()["active_tokens"] == 0
        for (frame, _), saved in zip(frames, selection):
            assert self.mu.mem_read(frame + SAVE_SELECTED, 1)[0] == saved
            record = self.per_frame[self.frame_obj_to_id[frame]]
            assert record.get("s6_arw_save_490ca0", 0) == saved
            assert record.get("s6_arw_finish_47c6a0", 0) == saved
            assert record.get("s6_discard_free_47c800", 0) == (not saved)

    def run_capture(self, *, select_before_completion, bypass=False):
        assert bytes(self.mu.mem_read(COUNT_BRANCH, 2)) == b"\x32\xd0"
        if bypass:
            self.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")
        frames = self.prepare_capture((100000,))
        frame, work = frames[0]
        self.u8_w(ADDR_CTRL + 0x2C, 1)
        self.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        if select_before_completion:
            self.call_thumb(ADDR_TS_DEQUE, r0=ADDR_CTRL, r1=0, check_callee_saved=True)
        assert self.mu.mem_read(frame + SAVE_SELECTED, 1)[0] == select_before_completion
        self.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
        assert self.u32_r(CAPTURE_CREDITS) == (2 if select_before_completion else 1)
        assert self.u32_r(IN_FLIGHT) == int(select_before_completion)
        if not select_before_completion:
            self.call_thumb(ADDR_TS_DEQUE, r0=ADDR_CTRL, r1=0, check_callee_saved=True)
        self.finish_capture(frames, (True,))

    def release_capture(self):
        self.call_thumb(CAPTURE_RELEASE_CALLBACK, check_callee_saved=True)
        assert self.u32_r(DEFERRED_STATE + 0x10) == 0
        assert self.u32_r(DEFERRED_STATE) == 0
        assert self.u32_r(IN_FLIGHT) == 0
        assert self.u32_r(CAPTURE_CREDITS) == 1

    def run_deferred_capture(self, selection, *, shutter_ticks, use_selected_count,
                             release_before_selection=False, count_mode=False):
        frame_count = len(selection)
        if count_mode:
            self.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
            timestamps = (100000, 130000, 160000, 190000, 220000)
        else:
            self.reset_timeshift_ctrl(mode=0, limit=50, pool_lim=24)
            timestamps = (100000, 160000, 190000)
        frames = self.prepare_capture(timestamps[:frame_count])
        # Use the firmware's capture/individual frame holds and capture release.
        # The test schedules their order relative to timeshift dequeue.
        self.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        for _ in frames:
            self.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        for frame, work in frames:
            assert self.mu.mem_read(frame + SAVE_SELECTED, 1)[0] == 0
            self.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
        assert self.u32_r(CAPTURE_CREDITS) == 1
        assert self.u32_r(IN_FLIGHT) == 0
        assert self.u32_r(DEFERRED_STATE) >> 16 == 1
        assert self.u32_r(DEFERRED_STATE + 0x10) == DEFERRED_NOTIFY
        assert not self.notifications and not self.signals
        if release_before_selection:
            self.release_capture()

        if shutter_ticks is None:
            _, control_work = self.make_frame(frame_id=frame_count + 2, kind=3)
            # The cancellation control item has no captured RAW buffer. Stub
            # its own destructor/pool return, leaving the buffered frames'
            # original discard path to run through the controller.
            self.stubs[0x468794] = self._stub_noop_ret0
            self.stubs[0xAED2F0] = self._stub_noop_ret0
            self.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=4, r2=control_work,
                            check_callee_saved=True)
        else:
            # Firmware event 2 uses the full-press frame ID and clock tick
            # to select frames using the configured count or time window.
            self.u32_w(SP0, shutter_ticks)
            self.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=2, r3=frame_count + 2,
                            check_callee_saved=True)
        if not release_before_selection:
            assert self.u32_r(ADDR_RAW_POOL + 0x2C) == frame_count
            if use_selected_count:
                self.selected_count = sum(
                    self.mu.mem_read(frame + SAVE_SELECTED, 1)[0] for frame, _ in frames
                )
            self.release_capture()
            self.selected_count = None
        assert self.u32_r(ADDR_RAW_POOL + 0x2C) == frame_count - 1
        self.finish_capture(frames, selection)
        assert self.u32_r(ADDR_RAW_POOL + 0x2C) == 0


def executable_page(image, address):
    offset = struct.unpack_from("<Q", image, 32)[0]
    stride, count = struct.unpack_from("<HH", image, 54)
    for i in range(count):
        kind, flags, file_offset, va, _, size = struct.unpack_from(
            "<IIQQQQ", image, offset + i * stride
        )
        if kind == 1 and flags & 1 and va <= address and address + 0x1000 <= va + size:
            start = file_offset + address - va
            return image[start : start + 0x1000]
    raise ValueError(f"No executable page at {address:#x}")


def map_ap_pages(ap, image, pages):
    mapped = tuple(ap.mem_regions())
    for page in pages:
        if not any(first <= page <= last for first, last, _ in mapped):
            ap.mem_map(page, 0x1000)
            ap.mem_write(page, executable_page(image, page))


def enqueue_ap_capture_packets(ap, image, context, message, packets):
    """Run the stock receivers through insertion into the same AP work queue."""
    # Observer instances follow the stock constructor and subscriptions.
    # IPC buffers and locks are fixtures.
    allocator = 0x310CD1C
    services = {0x1907DEC, 0x1907E18, 0x26CF458, 0x194302C, 0x176A6E0, 0x361758C}
    copy = 0x176A1C0
    pages = {0x3289000, 0x3486000, 0x3493000, 0x40B6000}
    pages.update(address & ~0xFFF for address in services | {allocator})
    map_ap_pages(ap, image, pages)
    for address in (AP_FRAME_DATA_OBSERVER, AP_OBSERVER_VTABLE):
        ap.mem_map(address & ~0xFFF, 0x1000)
    ap.mem_write(AP_OBSERVER_VTABLE, struct.pack("<Q", AP_OBSERVER_INVOKE))
    ap.mem_write(AP_COUNT_OBSERVER, struct.pack("<Q", context + 0x210))
    ap.mem_write(context + 0x210, struct.pack(
        "<QQQQQ", AP_OBSERVER_VTABLE, context, AP_ENQUEUE_COUNT, 0, 0x3493A40,
    ))
    ap.mem_write(AP_FRAME_DATA_OBSERVER, struct.pack("<Q", context + 0x2D8))
    ap.mem_write(context + 0x2D8, struct.pack(
        "<QQQQQ", AP_OBSERVER_VTABLE, context, AP_ENQUEUE_FRAME_DATA, 0, 0x3493A7C,
    ))
    ap.mem_write(AP_STILL_INFO_OBSERVER, struct.pack("<Q", context + 0x328))
    ap.mem_write(context + 0x328, struct.pack(
        "<QQQQQ", AP_OBSERVER_VTABLE, context, AP_ENQUEUE_STILL_INFO, 0, 0x3493A94,
    ))

    queue = context + 0x5000
    ap.mem_write(context + 0x4A8, struct.pack("<Q", queue))
    ap.mem_write(context + 0x4B8, struct.pack("<Q", queue + 0x200))
    stack = context + 0xFE00
    payload_address = context + 0x6000

    def ipc_services(mu, address, _size, _data):
        if address == allocator:
            assert mu.reg_read(UC_ARM64_REG_X0) == payload_size
            mu.reg_write(UC_ARM64_REG_X0, payload_address)
        elif address == copy:
            dest = mu.reg_read(UC_ARM64_REG_X0)
            src = mu.reg_read(UC_ARM64_REG_X1)
            size = mu.reg_read(UC_ARM64_REG_X2)
            mu.mem_write(dest, bytes(mu.mem_read(src, size)))
        elif address not in services:
            return
        mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))

    queued_items = []
    hook = ap.hook_add(UC_HOOK_CODE, ipc_services)
    try:
        for i, packet in enumerate(packets):
            nid, = struct.unpack_from("<H", packet, 2)
            if nid == FRAME_DATA_NOTIFY:
                assert len(packet) == 52
                payload_size = 0x24
                expected_event = AP_FRAME_DATA_EVENT
            elif nid == STILL_INFO_NOTIFY:
                assert len(packet) == STILL_INFO_PACKET_SIZE
                payload_size = 0x68C
                expected_event = AP_STILL_INFO_EVENT
            else:
                assert nid == COUNT_NOTIFY and len(packet) == COUNT_PACKET.size
                payload_size = 8
                expected_event = AP_COUNT_EVENT
            ap.mem_write(message, packet)
            ap.reg_write(UC_ARM64_REG_SP, stack)
            ap.reg_write(UC_ARM64_REG_X29, stack)
            ap.reg_write(UC_ARM64_REG_X19, message)
            ap.reg_write(UC_ARM64_REG_X23, stack + 0xB0)
            ap.emu_start(AP_DISPATCH, AP_RECEIVE_DONE, count=360)
            assert ap.reg_read(UC_ARM64_REG_PC) == AP_RECEIVE_DONE
            event, payload = struct.unpack("<I4xQ", ap.mem_read(queue + i * 16, 16))
            assert event == expected_event and payload == payload_address
            if event == AP_FRAME_DATA_EVENT:
                assert ap.mem_read(payload + 0xC, 4) == packet[8:12]
            elif event == AP_STILL_INFO_EVENT:
                assert ap.mem_read(payload + 0x688, 4) == packet[12:16]
            else:
                assert ap.mem_read(payload, 8) == packet[12:16] + bytes(4)
            queued_items.append((event, payload))
            payload_address += (payload_size + 0x3F) & ~0x3F
    finally:
        ap.hook_del(hook)
    return queued_items


def exercise_ap_write_result(ap, image, context, descriptor, payload, *,
                             submit_failed, error_code):
    """Run media submission failure or write completion in the same AP worker."""
    # Media I/O, property backing stores and unrelated metadata are fixtures.
    auxiliary = {
        0x347B994, 0x347B9B8, 0x34817E4, 0x347D8FC, 0x347D870, 0x2D0D52C,
        0x349EA24, 0x34A5404, 0x34A7C64, 0x3480A10, 0x2D1B0BC, 0x2E512DC,
        0x2D1B0CC, 0x2CE6510, 0x2E176B8, 0x34A7C24, 0x2D4F18C, 0x3487F10,
    }
    property_stores = {
        0x2F92508, 0x2F9251C, 0x2F81938, 0x2F8194C, 0x2F734A8,
        0x2F734BC, 0x2F81000, 0x2F81014, 0x2F716FC, 0x2F71710,
    }
    memset = 0x176A070
    submit = 0x349FF84
    property_set = 0x347B514
    pages = {0x3481000, 0x3487000, 0x3485000}
    pages.update(address & ~0xFFF for address in (
        auxiliary | property_stores | {memset, submit, property_set}
    ))
    map_ap_pages(ap, image, pages)

    def u32(value):
        return struct.pack("<I", value)

    medium = 1
    ap.mem_write(context + 0xF78, u32(medium))
    ap.mem_write(context + 0x568, u32(1))  # The last pending photo write.
    ap.mem_write(context + 0x5C8, u32(1))  # One still-info work item.
    ap.mem_write(context + 0xDF8, struct.pack("<Q", context + 0x4B00))
    ap.mem_write(context + 0x4B00, struct.pack("<III", 0, 1, medium))
    properties = []
    descriptor_writes = []

    def media_services(mu, address, _size, _data):
        if address == memset:
            dest = mu.reg_read(UC_ARM64_REG_X0)
            value = mu.reg_read(UC_ARM64_REG_X1)
            size = mu.reg_read(UC_ARM64_REG_X2)
            mu.mem_write(dest, bytes([value]) * size)
        elif address == submit:
            assert submit_failed
            mu.mem_write(mu.reg_read(UC_ARM64_REG_X1), u32(error_code))
        elif address in (AP_PROP_SERVICE, property_set):
            prop = mu.reg_read(UC_ARM64_REG_X1)
            value = struct.unpack("<I", mu.mem_read(mu.reg_read(UC_ARM64_REG_X3), 4))[0]
            properties.append((prop, value))
        elif address in property_stores:
            mu.reg_write(UC_ARM64_REG_X0, context + 0x4100 + 4 * (address & 0xFF))
        elif address not in auxiliary:
            return
        mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))

    def observe_descriptor(_mu, _access, address, _size, _value, _data):
        descriptor_writes.append(address)

    code_hook = ap.hook_add(UC_HOOK_CODE, media_services)
    write_hook = ap.hook_add(UC_HOOK_MEM_WRITE, observe_descriptor,
                             begin=descriptor, end=descriptor + 0x17)
    try:
        events = (AP_STILL_INFO_EVENT,) if submit_failed else (
            AP_RELEASE_MEDIA_EVENT, AP_WRITE_FINISHED_EVENT,
        )
        for event in events:
            ap.mem_write(payload, struct.pack("<I12xI", medium, error_code))
            ap.reg_write(UC_ARM64_REG_SP, context + 0x10000)
            ap.reg_write(UC_ARM64_REG_X19, context)
            ap.reg_write(UC_ARM64_REG_X20, payload)
            ap.reg_write(UC_ARM64_REG_X23, event)
            ap.emu_start(AP_CAPTURE_DISPATCH, AP_DISPATCHED, count=650)
            assert ap.reg_read(UC_ARM64_REG_PC) == AP_DISPATCHED
    finally:
        ap.hook_del(write_hook)
        ap.hook_del(code_hook)
    assert not descriptor_writes, descriptor_writes
    assert ap.mem_read(context + 0x568, 4) == u32(0)
    assert (0x0998, 0) in properties
    assert ((0x0315, 1) in properties) == (error_code == 0)


def init_ap_capture_context(image, entries, *, special_mode=False):
    ap = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    map_ap_pages(ap, image, (
        0x34EE000, 0x34EF000, 0x3488000, 0x3489000, 0x347F000, 0x347B000,
        0x347E000, 0x2F6E000, 0x3483000, 0x3137000, 0x3618000, 0x3480000,
        0x347C000, 0x349F000, 0x3484000, 0x40A1000,
    ))
    ap.mem_map(AP_REG_SET & ~0xFFF, 0x1000)
    ap.mem_write(AP_REG_SET, struct.pack("<II", 1, 1))
    sequence = 0x100000
    descriptor = sequence + 0x2000
    message = sequence + 0x3000
    payload = message + 0x20
    segment_slot = sequence + 0x4000
    segment_end = descriptor + 0x1F8
    active = sequence + 0xD86
    ap.mem_map(sequence, 0x10000)
    ap.mem_write(active, b"\x01")
    ap.mem_write(sequence + 0x576, b"\x01")  # Capture-mode setup already ran.
    ap.mem_write(sequence + 0xE38, struct.pack("<I", int(special_mode)))
    ap.mem_write(segment_slot, struct.pack("<Q", descriptor))
    initial_iterator = struct.pack("<QQQQ", descriptor, descriptor, segment_end, segment_slot)
    ap.mem_write(sequence + 0x4D8, initial_iterator + initial_iterator)
    for registered in entries:
        ap.mem_write(payload, struct.pack("<I4xQq", 3, registered, -1))
        ap.reg_write(UC_ARM64_REG_X0, sequence + 0x4C8)
        ap.reg_write(UC_ARM64_REG_X1, payload)
        ap.reg_write(UC_ARM64_REG_LR, 0)
        ap.emu_start(AP_PUSH_CAPTURE_DESCRIPTOR, 0, count=20)
        assert ap.reg_read(UC_ARM64_REG_PC) == 0
    tail = descriptor + 0x18 * len(entries)
    assert struct.unpack("<Q", ap.mem_read(sequence + 0x4F8, 8))[0] == tail
    return ap, sequence


def ap_count_decision(image, notifications, entries, *, special_mode=False,
                      registrations_before_count=0, registrations=0, write_result=None,
                      frame_data_packets=(), ordered_packets=(), expected_descriptors=None):
    """Run the original AP receive, count and data-entry code on one queue segment."""
    ap, sequence = init_ap_capture_context(image, entries, special_mode=special_mode)
    descriptor = sequence + 0x2000
    message = sequence + 0x3000
    payload = message + 0x20
    active = sequence + 0xD86

    def stop_at_decision(mu, address, _size, _user_data):
        if address in (AP_AFTER_REG_CLEAR, AP_KEEP_ACTIVITY, AP_SKIP_COUNT,
                       AP_DATA_ENTRY_OPEN, AP_DATA_ENTRY_CLOSED):
            stop.append(address)
            mu.emu_stop()
        # The media metadata handlers and auxiliary synchronization do not
        # supply the descriptor counts being exercised here.
        elif address in (0x34834D0, 0x3137990, 0x349FF44, 0x349FFC4,
                         0x347C384, 0x3480D60, 0x347C9F0):
            mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))
        elif address == AP_PROP_SERVICE:
            prop = mu.reg_read(UC_ARM64_REG_X1)
            if write_result is not None and prop != 0x011C:
                return  # The write-result hook records the unrelated property.
            dest = mu.reg_read(UC_ARM64_REG_X2)
            assert dest == AP_REG_ACT
            assert mu.reg_read(UC_ARM64_REG_X4) == 4
            value = struct.unpack("<I", mu.mem_read(mu.reg_read(UC_ARM64_REG_X3), 4))[0]
            published.append((prop, value))
            mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))

    stop = []
    published = []
    ap.hook_add(UC_HOOK_CODE, stop_at_decision)

    def dispatch_event(event, event_payload):
        ap.reg_write(UC_ARM64_REG_SP, sequence + 0x10000)
        ap.reg_write(UC_ARM64_REG_X19, sequence)
        ap.reg_write(UC_ARM64_REG_X20, event_payload)
        ap.reg_write(UC_ARM64_REG_X23, event)
        ap.emu_start(AP_CAPTURE_DISPATCH, 0, count=280)

    def register_frame(frame_payload, expected):
        dispatch_event(AP_FRAME_DATA_EVENT, frame_payload)
        registered = struct.unpack("<Q", ap.mem_read(descriptor + 8, 8))[0]
        assert registered == expected

    if ordered_packets:
        assert not frame_data_packets and not notifications and not registrations
        assert not registrations_before_count and write_result is None
        for event, event_payload in enqueue_ap_capture_packets(
            ap, image, sequence, message, ordered_packets,
        ):
            dispatch_event(event, event_payload)
        assert len(stop) == len(ordered_packets), stop
    elif frame_data_packets:
        frame_items = enqueue_ap_capture_packets(ap, image, sequence, message, frame_data_packets)
        for i, (_, frame_payload) in enumerate(frame_items):
            register_frame(frame_payload, entries[0] + i + 1)
    before_count = len(frame_data_packets)
    for i in range(before_count, before_count + registrations_before_count):
        ap.mem_write(payload, bytes(0x28))
        register_frame(payload, entries[0] + i + 1)
    before_count += registrations_before_count
    if write_result is not None:
        submit_failed, error_code = write_result
        exercise_ap_write_result(ap, image, sequence, descriptor, payload,
                                 submit_failed=submit_failed, error_code=error_code)
    for notification in notifications:
        ap.mem_write(message, notification)
        ap.reg_write(UC_ARM64_REG_X19, message)
        ap.reg_write(UC_ARM64_REG_X20, payload)
        ap.emu_start(AP_DISPATCH, AP_ALLOC_COUNT, count=40)
        assert ap.reg_read(UC_ARM64_REG_PC) == AP_ALLOC_COUNT
        # Supply the scalar to the AP handler after the native payload copy.
        ap.emu_start(AP_COPY_COUNT, AP_COPY_COUNT + 8, count=2)
        ap.reg_write(UC_ARM64_REG_SP, sequence + 0x10000)
        ap.reg_write(UC_ARM64_REG_X0, sequence)
        ap.reg_write(UC_ARM64_REG_X1, payload)
        ap.emu_start(AP_HANDLE_COUNT, 0, count=240)
    expected_events = len(ordered_packets) + len(notifications) + before_count
    assert len(stop) == expected_events
    for i in range(before_count, before_count + registrations):
        ap.mem_write(payload, bytes(0x28))
        register_frame(payload, entries[0] + i + 1)
    assert len(stop) == expected_events + registrations, stop
    descriptors = tuple(
        struct.unpack("<Qq", ap.mem_read(descriptor + 0x18 * i + 8, 16))
        for i in range(len(entries))
    )
    if expected_descriptors is not None:
        assert descriptors == expected_descriptors, descriptors
    received = tuple(notified for _, notified in descriptors)
    activity = ap.mem_read(active, 1)[0]
    registration = struct.unpack("<II", ap.mem_read(AP_REG_SET, 8))
    return received, activity, registration, published


def observe_ap_still_info_order(image, ordered_packets, *, entries=(0,)):
    """Run frame registration and still-info work through their shared counter."""
    ap, context = init_ap_capture_context(image, entries)
    items = enqueue_ap_capture_packets(ap, image, context, context + 0x3000, ordered_packets)
    no_op_services = {
        0x34834D0, 0x3137990, 0x349FF44, 0x349FFC4, 0x347C384, 0x3480D60,
        0x347C9F0, 0x347B994, 0x347B9B8, 0x34809BC, 0x347D8C0, 0x3480A10,
        0x347D870, 0x34A7C24, 0x2D1B0BC, 0x2D4F18C, 0x2D1B0CC,
        0x3481620, 0x3487F10, AP_PROP_SERVICE,
    }
    property_accessors = {0x2F6EEB0, 0x2F6EEC4, 0x2F716FC, 0x2F71710}
    stop_addresses = {
        AP_FRAME_INFO_COUNTED, AP_STILL_INFO_UNDERFLOW, AP_STILL_INFO_BALANCED,
        AP_AFTER_REG_CLEAR, AP_KEEP_ACTIVITY, AP_SKIP_COUNT,
    }
    memset = 0x176A070
    submit_still = 0x349FF84
    map_ap_pages(ap, image, {
        address & ~0xFFF for address in (
            no_op_services | property_accessors | stop_addresses | {memset, submit_still, 0x3485C28}
        )
    })
    still_queue = context + 0x4B00
    ap.mem_write(context + 0xDF8, struct.pack("<QQ", still_queue, still_queue + 0x48))
    states = []
    submit_count = 0

    def observe_worker(mu, address, _size, _data):
        nonlocal submit_count
        if address in stop_addresses:
            pending, = struct.unpack("<i", mu.mem_read(context + 0x5C8, 4))
            states.append((address, pending))
            mu.emu_stop()
            return
        if address == memset:
            dest = mu.reg_read(UC_ARM64_REG_X0)
            value = mu.reg_read(UC_ARM64_REG_X1)
            size = mu.reg_read(UC_ARM64_REG_X2)
            mu.mem_write(dest, bytes([value]) * size)
        elif address == submit_still:
            submit_count += 1
        elif address in property_accessors:
            mu.reg_write(UC_ARM64_REG_X0, context + 0x4100)
        elif address not in no_op_services:
            return
        mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))

    ap.hook_add(UC_HOOK_CODE, observe_worker)
    for event, payload in items:
        assert event in (AP_FRAME_DATA_EVENT, AP_STILL_INFO_EVENT, AP_COUNT_EVENT)
        ap.reg_write(UC_ARM64_REG_SP, context + 0x10000)
        ap.reg_write(UC_ARM64_REG_X19, context)
        ap.reg_write(UC_ARM64_REG_X20, payload)
        ap.reg_write(UC_ARM64_REG_X23, event)
        ap.emu_start(AP_CAPTURE_DISPATCH, 0, count=750)
        assert ap.reg_read(UC_ARM64_REG_PC) in stop_addresses
        if states[-1][0] == AP_STILL_INFO_UNDERFLOW:
            break
    return states, submit_count


class LateFrameCompletion(CaptureCompletion):
    pending_completion = None

    def drain_stage6(self, **kwargs):
        if self.stage6_submissions and self.pending_completion is not None:
            work = self.pending_completion
            assert any(submission == work for _, submission in self.stage6_submissions)
            self.pending_completion = None
            self.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
        super().drain_stage6(**kwargs)


def stamp_timeshift_frame(cp, frame_id, sequence_id, ticks):
    frame, work = cp.make_frame(frame_id=frame_id, ts_ticks=ticks)
    cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
    cp.u32_w(frame + 0x5C10, 4)
    cp.u8_w(frame + 0xBD2, 1)
    cp.u32_w(frame + 0x5AA8, cp.alloc(0x5A94, align=4))
    cp.call_thumb(SUBMIT_CAPTURE_WORK, r0=work, check_callee_saved=True)
    assert cp.posted_tasks[-1] == (RUN_CAPTURE_WORK, work)
    assert cp.u32_r(work) == frame and cp.u32_r(frame + FRAME_SEQUENCE_ID) == sequence_id
    for service in (0xB1AFA2, 0xB027A2, 0xAFDD60, 0x46279C, 0x49DE48, 0xB027E2):
        cp.stubs[service] = cp._stub_noop_ret0
    cp.stubs[0x795800] = cp._stub_ret_const(ticks)

    def finish_after_timeshift_stamp(mu):
        mu.reg_write(A.UC_ARM_REG_PC, CAP_INIT_EPILOGUE | 1)

    cp.stubs[CAP_INIT_AFTER_TIMESHIFT_STAMP] = finish_after_timeshift_stamp
    cp.call_thumb(CAP_INIT, r0=work, check_callee_saved=True)
    assert cp.call_thumb(READ_CAPTURING)["r0"] == 1
    return frame, work


def run_late_frame_case(cp, after_first_drain, *, use_selected_count,
                        before_late_frame=None, stop_recording=None):
    shutter_ticks = 160000
    cp.run_deferred_capture((True, True), shutter_ticks=shutter_ticks,
                            use_selected_count=use_selected_count, count_mode=True)
    assert cp.u32_r(ADDR_CTRL + 0x0C) == cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert cp.u32_r(ADDR_CTRL + 0x1C) == 2  # The FSM still accepts post-shutter frames.
    after_first_drain()

    # Model an already issued frame reaching the native CapInit entry after
    # ExitCapturing. The timing and camera services are fixture inputs.
    sequence_id = cp.u32_r(SEQUENCE_ID)
    cp.call_thumb(TIMESHIFT_REC_START, r0=sequence_id, r1=shutter_ticks,
                  check_callee_saved=True)
    assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 1
    cp.call_thumb(ENTER_CAPTURING, check_callee_saved=True)
    assert cp.call_thumb(READ_CAPTURING)["r0"] == 1
    cp.call_thumb(EXIT_CAPTURING, check_callee_saved=True)
    assert cp.call_thumb(READ_CAPTURING)["r0"] == 0

    frame, work = stamp_timeshift_frame(cp, 4, sequence_id, 165000)
    assert cp.u32_r(frame + 0x66F4) == 0
    assert cp.u32_r(frame + 0x66F8) == shutter_ticks

    # Deliver the queued stop through the firmware's control work path.
    # The late frame still holds the earlier shutter stamp.
    if stop_recording is None:
        cp.call_thumb(TIMESHIFT_REC_STOP, r0=sequence_id, check_callee_saved=True)
    else:
        stop_recording(sequence_id)
    assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 0
    assert cp.u32_r(ADDR_CTRL + 0x1C) == 2
    control_frame, control_work = cp.make_frame(frame_id=5, kind=3)
    cp.call_thumb(TIMESHIFT_COPY_EVENTS, r0=control_frame + 0x6700,
                  check_callee_saved=True)
    assert cp.u32_r(control_frame + 0x6708) == 2  # Pending RecStop event.
    for destructor in (0x468794, 0xAED2F0):
        cp.stubs[destructor] = cp._stub_noop_ret0
    cp.call_thumb(TIMESHIFT_WORK, r0=control_work, check_callee_saved=True)
    assert cp.u32_r(ADDR_CTRL + 0x1C) == 0

    if before_late_frame is not None:
        before_late_frame()

    # Run native enqueue and completion before executing the Stage 6 work.
    cp.u32_w(IN_FLIGHT, 1)
    cp.u32_w(CAPTURE_CREDITS, 2)
    cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    cp.pending_completion = work
    cp.process_frame_stage4_and_stage5(frame, work)
    assert cp.pending_completion is None and cp.callbacks.count(work) == 1
    assert cp.mu.mem_read(frame + SAVE_SELECTED, 1)[0] == 1
    assert cp.per_frame[4]["s6_arw_save_490ca0"] == 1
    assert cp.u32_r(ADDR_CTRL + 0x0C) == cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert cp.read_hook_state()["active_tokens"] == 0
    return sequence_id


def check_late_frame_after_timeshift_drain(app_fw):
    cp = LateFrameCompletion()

    def prematurely_closed():
        assert ap_count_decision(app_fw, cp.notifications, (2,)) == (
            (2,), 0, (0, 0), [(0x011C, 0)],
        )

    sequence_id = run_late_frame_case(cp, prematurely_closed, use_selected_count=True)
    assert [struct.unpack_from("<III", packet, 4) for packet in cp.notifications] == [
        (sequence_id, 0xF000, 2), (sequence_id, 0xF000, 1),
    ]
    print("PASS late frame re-enters capture and saves after the native RecStop work")


def dispatch_release_command(cp, release_context, nid, sequence_id, expected_events):
    internal_packets = []

    def queue_release_event(mu):
        assert mu.reg_read(A.UC_ARM_REG_R1) == 0x900302D9
        address = mu.reg_read(A.UC_ARM_REG_R2)
        assert mu.reg_read(A.UC_ARM_REG_R3) == 0x20
        internal_packets.append(bytes(mu.mem_read(address, 0x20)))
        cp._return_from_stub(mu)

    packet = struct.pack("<HHIIII", 4, nid, sequence_id, 0, 0, 0)
    address = cp.alloc(len(packet))
    cp.mu.mem_write(address, packet)
    original_sender = cp.stubs.get(0x4AA32C)
    cp.stubs[0x4AA32C] = queue_release_event
    try:
        cp.call_thumb(RELEASE_COMMAND, r0=address, check_callee_saved=True)
    finally:
        if original_sender is None:
            del cp.stubs[0x4AA32C]
        else:
            cp.stubs[0x4AA32C] = original_sender
    assert tuple(struct.unpack_from("<II", event, 4) for event in internal_packets) == tuple(
        (event, sequence_id) for event in expected_events
    )
    for packet in internal_packets:
        event = packet[4:]
        address = cp.alloc(len(event))
        cp.mu.mem_write(address, event)
        cp.call_thumb(RELEASE_DISPATCH, r0=release_context, r1=address,
                      check_callee_saved=True)


def check_release_command_and_unstamped_frame(app_fw):
    cp = FrameDataCapture()
    release_context = cp.alloc(0x40)
    capture_context = cp.alloc(0x40)
    s2_status = cp.alloc(0x20)
    cp.u32_w(release_context + 0xC, capture_context)
    capture_jobs = []

    def queue_capture_job(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == CAPTURE_TASK
        cp._stub_task_post(mu)
        capture_jobs.append(cp.posted_tasks[-1])

    def stop_via_release_commands(sequence_id):
        cp.u8_w(capture_context + 0x2D, 1)
        cp.u8_w(s2_status + 0x14, 1)
        cp.u8_w(ADDR_G_BASE + 0xF1, 1)
        original_task_post = cp.stubs[0x503F14]
        original_get_capture_task = cp.stubs.pop(0xAF127E)
        cp.stubs.update({
            0x612934: cp._clear_bytes,
            0xB03BAA: cp._stub_noop_ret0,
            0x4A9A2C: cp._stub_noop_ret0,
            0xB04B5E: cp._stub_noop_ret0,
            0xB120B0: cp._stub_ret_const(s2_status),
            0x503F14: queue_capture_job,
        })
        for nid, event_type in ((S2_INFO, 0x8203), (CAPTURE_END_COMMAND, 0x101)):
            dispatch_release_command(cp, release_context, nid, sequence_id, (event_type,))
        assert capture_jobs == [
            (TIMESHIFT_REC_STOP, sequence_id), (CAPTURE_RELEASE_CALLBACK, sequence_id),
        ]
        assert cp.mu.mem_read(s2_status + 0x14, 1) == b"\0"
        assert cp.mu.mem_read(capture_context + 0x2D, 1) == b"\0"
        assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 1
        # Deliver the capture-task items after the release handler returns.
        cp.stubs[0x503F14] = original_task_post
        cp.stubs[0xAF127E] = original_get_capture_task
        cp.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        for callback, argument in capture_jobs:
            cp.call_thumb(callback, r0=argument, check_callee_saved=True)

    def enqueue_unstamped_frame():
        sequence_id = cp.u32_r(SEQUENCE_ID)
        frame, work = stamp_timeshift_frame(cp, 6, sequence_id, 170000)
        assert cp.u32_r(frame + 0x66F4) == 0xFFFFFFFF and cp.u32_r(frame + 0x66F8) == 0
        cp.u32_w(IN_FLIGHT, 1)
        cp.u32_w(CAPTURE_CREDITS, 2)
        cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        cp.process_frame_stage4_and_stage5(frame, work)
        assert cp.callbacks.count(work) == 0
        cp.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
        assert cp.u32_r(IN_FLIGHT) == 0
        assert cp.u32_r(ADDR_CTRL + 0x1C) == 1
        assert cp.u32_r(ADDR_CTRL + 0x0C) == 1
        assert cp.mu.mem_read(frame + SAVE_SELECTED, 1) == b"\0"

    sequence_id = run_late_frame_case(
        cp, lambda: None, use_selected_count=True, stop_recording=stop_via_release_commands,
        before_late_frame=enqueue_unstamped_frame,
    )
    assert cp.per_frame[6]["s6_arw_save_490ca0"] == 1
    frame_data_packets = tuple(cp.enqueued_frame_data)
    assert [struct.unpack_from("<II", packet, 4) for packet in frame_data_packets] == [
        (sequence_id, frame_id) for frame_id in (2, 3, 6, 4)
    ]
    for count, expected_active in ((3, 1), (4, 0)):
        packet = COUNT_PACKET.pack(4, COUNT_NOTIFY, sequence_id, 0xF000, count)
        result, delivered = native_playback_transport(cp, packet)
        assert result == 0
        assert ap_count_decision(app_fw, delivered, (0,), frame_data_packets=frame_data_packets) == (
            (count,), expected_active, (expected_active, expected_active),
            [] if expected_active else [(0x011C, 0)],
        )
    print("PASS native release still allows an unstamped save; AP needs all four registrations")


def check_release_can_post_same_sequence_start():
    cp = CaptureCompletion()
    sequence_id = 15
    cp.u32_w(SEQUENCE_ID, sequence_id)
    cp.u32_w(0x01684340, sequence_id)
    release_context = cp.alloc(0x40)
    capture_context = cp.alloc(0x40)
    s2_status = cp.alloc(0x20)
    cp.u32_w(release_context + 0xC, capture_context)
    cp.u32_w(capture_context + 0xC, 1)  # Release manager is already active.
    cp.u8_w(capture_context + 0x2D, 1)
    cp.u8_w(s2_status + 0x14, 1)
    cp.u8_w(ADDR_G_BASE + 0xF1, 1)

    def queue_capture_job(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == CAPTURE_TASK
        cp._stub_task_post(mu)

    del cp.stubs[0xAF127E]
    cp.stubs.update({
        0x612934: cp._clear_bytes,
        0xB03BAA: cp._stub_noop_ret0,
        0x4A9A2C: cp._stub_noop_ret0,
        0xB04B5E: cp._stub_noop_ret0,
        0xB120B0: cp._stub_ret_const(s2_status),
        0xAF1B5A: cp._stub_noop_ret0,
        0xB06A18: cp._stub_noop_ret0,
        0x503F14: queue_capture_job,
    })
    cp.call_thumb(TIMESHIFT_REC_START, r0=sequence_id, r1=160000, check_callee_saved=True)
    cp.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 1
    cp.posted_tasks.clear()
    dispatch_release_command(cp, release_context, S2_INFO, sequence_id, (0x8203,))
    dispatch_release_command(cp, release_context, CAPTURE_END_COMMAND, sequence_id, (0x101,))
    assert cp.posted_tasks == [
        (TIMESHIFT_REC_STOP, sequence_id), (CAPTURE_RELEASE_CALLBACK, sequence_id),
    ]
    for callback, argument in tuple(cp.posted_tasks):
        cp.call_thumb(callback, r0=argument, check_callee_saved=True)
    assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 0
    assert cp.u32_r(DEFERRED_STATE) == 0
    assert cp.mu.mem_read(capture_context + 0x22, 1) == b"\0"
    assert cp.mu.mem_read(capture_context + 0x2D, 1) == b"\0"
    assert cp.mu.mem_read(s2_status + 0x14, 1) == b"\0"

    previous_jobs = len(cp.posted_tasks)
    dispatch_release_command(cp, release_context, CAPTURE_START_COMMAND, sequence_id,
                             (0x8202, 0x100))
    assert cp.posted_tasks[previous_jobs:] == [(CAPTURE_START, sequence_id)]
    assert cp.mu.mem_read(capture_context + 0x22, 1) == b"\0"
    start, start_sequence = cp.posted_tasks[-1]
    frame, work = supply_capture_start_services(cp, sequence_id)
    exposure_requests = []

    def queue_exposure_request(mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        exposure_requests.append(struct.unpack("<IB", mu.mem_read(address, 5)))
        cp._return_from_stub(mu)

    def accept_exposure_plan(mu):
        assert (mu.reg_read(A.UC_ARM_REG_R0), mu.reg_read(A.UC_ARM_REG_R1)) == (1, 0)
        cp._return_from_stub(mu, 1)

    del cp.stubs[0xAF2834]
    cp.stubs[0xAF2880] = accept_exposure_plan
    cp.stubs[0x5DA9C4] = cp._stub_noop_ret0
    cp.stubs[0xAF23A0] = queue_exposure_request
    cp.stubs[0x503F14] = cp._stub_task_post
    cp.call_thumb(start, r0=start_sequence, check_callee_saved=True)
    assert cp.u32_r(CAPTURE_MANAGER_MODE) == 3
    assert cp.u32_r(CAPTURE_PLAN_COUNT) == 0
    assert cp.u32_r(DEFERRED_STATE) == (2 << 16) | 1
    assert cp.posted_tasks[-1] == (RUN_CAPTURE_WORK, work)
    assert cp.u32_r(work) == frame
    assert exposure_requests == [(0xE, 1)]
    assert cp.call_thumb(TIMESHIFT_READ_RECORDING)["r0"] == 0
    print("PASS native capture start reopens a same-sequence mode-3 frame after stop")


def check_ee_start_enable_with_late_frame():
    cp = LateFrameCompletion()
    internal_packets = []
    ee_packets = []

    def queue_capture_event(mu):
        assert mu.reg_read(A.UC_ARM_REG_R1) == 0x900302D9
        address = mu.reg_read(A.UC_ARM_REG_R2)
        assert mu.reg_read(A.UC_ARM_REG_R3) == 0x20
        internal_packets.append(bytes(mu.mem_read(address, 0x20)))
        cp._return_from_stub(mu)

    def queue_ap_message(mu):
        assert mu.reg_read(A.UC_ARM_REG_R3) == 0x80020002
        address = mu.reg_read(A.UC_ARM_REG_R1)
        size = mu.reg_read(A.UC_ARM_REG_R2)
        ee_packets.append(bytes(mu.mem_read(address, size)))
        cp._return_from_stub(mu)

    cp.stubs.update({
        0x612934: cp._clear_bytes,
        0x85B9BC: cp._stub_noop_ret0,
        0xB03BAA: cp._stub_noop_ret0,
        0x4AA32C: queue_capture_event,
        0x4A8D78: cp._stub_noop_ret0,
        0xB05F32: cp._stub_noop_ret0,
        0xB04130: cp._stub_noop_ret0,
        0x4AADB8: queue_ap_message,
    })

    def deliver_last_detection():
        sequence_id = cp.u32_r(SEQUENCE_ID)
        cp.call_thumb(LAST_DETECTION_END, check_callee_saved=True)
        capture_event, *_ = internal_packets
        assert struct.unpack_from("<IIII", capture_event, 4) == (
            0x8200, 0, 0, sequence_id,
        )
        assert struct.unpack_from("<II", capture_event, 0x14) == (1, 0)
        dispatch_context = cp.alloc(0x80)
        cp.u32_w(dispatch_context + 8, cp.alloc(0x80))
        event_address = cp.alloc(len(capture_event) - 4)
        cp.mu.mem_write(event_address, capture_event[4:])
        cp.call_thumb(CAPTURE_EVENT_DISPATCH, r0=dispatch_context, r1=event_address,
                      check_callee_saved=True)
        assert len(ee_packets) == 1
        packet, = ee_packets
        assert len(packet) == 8
        header, nid, message_sequence = struct.unpack("<HHI", packet)
        assert (header & 0xFF, nid, message_sequence) == (
            4, EE_START_ENABLE_NOTIFY, sequence_id,
        )

    sequence_id = run_late_frame_case(
        cp, lambda: None, use_selected_count=True, before_late_frame=deliver_last_detection,
    )
    assert [struct.unpack_from("<III", packet, 4) for packet in cp.notifications] == [
        (sequence_id, 0xF000, 2), (sequence_id, 0xF000, 1),
    ]
    print("PASS original last-detection event sends 0x1016 before an issued frame can save")


def check_power_off_callback():
    for outcome in ("acknowledged", "allocation rejected", "send rejected"):
        cp = CaptureCompletion()
        message = cp.alloc(16)
        cp.u32_w(POWER_OFF_CALLBACK, VDF_CB_ADDR | 1)
        calls = []

        def allocate(mu):
            assert mu.reg_read(A.UC_ARM_REG_R0) == 0x92A20845
            assert mu.reg_read(A.UC_ARM_REG_R2) == 16
            calls.append("allocate")
            if outcome == "allocation rejected":
                cp._return_from_stub(mu, 1)
                return
            cp.u32_w(mu.reg_read(A.UC_ARM_REG_R1), message)
            cp._return_from_stub(mu)

        def send(mu):
            assert mu.reg_read(A.UC_ARM_REG_R0) == 0x92A20845
            assert mu.reg_read(A.UC_ARM_REG_R1) == message
            assert struct.unpack("<IIII", mu.mem_read(message, 16)) == (0x920162, 0, 0, 0)
            calls.append("send")
            if outcome == "acknowledged":
                cp.u32_w(message + 4, 0x81)
            cp._return_from_stub(mu, int(outcome == "send rejected"))

        def wait_for_event(mu):
            assert mu.reg_read(A.UC_ARM_REG_R0) == 0x1000000
            calls.append("wait")
            cp._return_from_stub(mu)

        def complete(mu):
            assert cp.u32_r(POWER_OFF_CALLBACK) == 0
            assert mu.mem_read(POWER_OFF_REQUESTED, 1)[0] == 1
            calls.append("callback")
            cp._return_from_stub(mu)

        def log_off_factor(mu):
            assert mu.reg_read(A.UC_ARM_REG_LR) == 0x469EFD
            assert mu.reg_read(A.UC_ARM_REG_R1) == (0x81 if outcome == "acknowledged" else 0)
            cp._return_from_stub(mu)

        cp.stubs.update({
            0x559190: allocate,
            0xBCFBC4: cp._stub_noop_ret0,
            0xBCFBBC: send,
            0x55928C: cp._stub_noop_ret0,
            0xAC5F6C: wait_for_event,
            0xB287B4: log_off_factor,
            VDF_CB_ADDR: complete,
        })
        cp.call_thumb(POWER_OFF_DETECT, check_callee_saved=True)
        expected = {
            "acknowledged": ["allocate", "send", "wait", "callback"],
            "allocation rejected": ["allocate", "callback"],
            "send rejected": ["allocate", "send", "callback"],
        }
        assert calls == expected[outcome], (outcome, calls)
    print("PASS original power-off callback also runs without a successful request")


def check_capture_continuation_gate():
    for event_set, ordinal, expected_starts in ((0, 0, (15,)), (1, 0, ()), (0, 1, ())):
        cp = CaptureCompletion()
        frame, work = cp.make_frame(frame_id=ordinal)
        cp.u32_w(0x01684340, 15)
        cp.u32_w(SEQUENCE_ID + 4, 2)  # Stock continuation state.
        cp.u32_w(frame + FRAME_SEQUENCE_ID, 15)
        cp.u32_w(frame + 0x5C10, 2)
        starts = []
        queried = []

        def read_event(mu):
            queried.append(mu.reg_read(A.UC_ARM_REG_R0))
            cp._return_from_stub(mu, event_set)

        def start_capture(mu):
            starts.append(mu.reg_read(A.UC_ARM_REG_R0))
            cp._return_from_stub(mu)

        cp.stubs.update({
            0xAF389C: cp._stub_noop_ret0,
            0xAC60CC: read_event,
            0xAF1B5A: cp._stub_noop_ret0,
            0xAC67E0: cp._stub_noop_ret0,
            CAPTURE_START: start_capture,
        })
        cp.call_thumb(CAPTURE_CONTINUATION, r0=work, check_callee_saved=True)
        assert queried == [0xFFFFFEFF]
        assert tuple(starts) == expected_starts
        assert cp.signals == ([0x100] if event_set else [])
    print("PASS original continuation restarts the same sequence only on its allowed branch")


def supply_capture_start_services(cp, sequence_id):
    next_frame, next_work = cp.make_frame(frame_id=7)
    device_configuration = cp.alloc(0x20)
    cp.u32_w(device_configuration + 0xC, cp.alloc(0xC00))
    cp.u32_w(0x01684348 + 0x20 + 0x138, 1)

    def allocate_frame(mu):
        assert cp.u32_r(SEQUENCE_ID) == sequence_id
        assert cp.u32_r(DEFERRED_STATE) == (2 << 16) | 1
        assert cp.u32_r(mu.reg_read(A.UC_ARM_REG_R0) + 8) == 0xAEFE09
        cp._return_from_stub(mu, next_frame)

    def allocate_work(mu):
        assert mu.reg_read(A.UC_ARM_REG_R1) == next_frame
        cp._return_from_stub(mu, next_work)

    def supply_work_descriptor(mu):
        cp.mu.mem_write(mu.reg_read(A.UC_ARM_REG_R0), bytes(20))
        cp._return_from_stub(mu)

    # Supply RTOS, hardware and allocation services. CaptureStart's mode
    # selection, hold operations and final work submission remain native.
    for address in (0xAF389C, 0xAF1B5A, 0xAC67E0, 0xAF1DFC, 0x46B718,
                    0xAF2834, 0xAC5F6C, 0xAC601C, 0x46BD50):
        cp.stubs[address] = cp._stub_noop_ret0
    cp.stubs.update({
        0xAEC27C: cp._stub_ret_const(1),
        0x612934: cp._clear_bytes,
        0xB12030: cp._stub_ret_const(device_configuration),
        0xAF2880: cp._stub_ret_const(1),
        0x468294: allocate_frame,
        0x4630EC: allocate_work,
        0x477B9C: supply_work_descriptor,
    })
    return next_frame, next_work


def check_continuation_reopens_native_capture():
    cp = CaptureCompletion()
    cp.run_deferred_capture((True, True), shutter_ticks=160000,
                            use_selected_count=True, count_mode=True)
    sequence_id = cp.u32_r(SEQUENCE_ID)
    assert cp.u32_r(DEFERRED_STATE) == cp.u32_r(ADDR_CTRL + 0xC) == 0
    assert cp.signals == [0x100000]

    current_frame, current_work = cp.make_frame(frame_id=6)
    cp.u32_w(current_frame + FRAME_SEQUENCE_ID, sequence_id)
    cp.u32_w(current_frame + 0x210, 0)
    cp.u32_w(current_frame + 0x5C10, 2)
    cp.call_thumb(CAPTURE_SEQUENCES_INIT, check_callee_saved=True)
    descriptor = cp.alloc(20)

    stage_selections = []

    def log_stage_selection(mu):
        if (mu.reg_read(A.UC_ARM_REG_R0), mu.reg_read(A.UC_ARM_REG_R1)) == (2, 0x9A):
            stage_selections.append(mu.reg_read(A.UC_ARM_REG_R3) & 0xFFFF)
        cp._return_from_stub(mu)

    del cp.stubs[0xAFE360]
    cp.stubs[0xB27856] = log_stage_selection
    # Class 1 supplies the sequence seen in the field logs. The class-2
    # fixture uses frame input 0x16A0 to choose the continuation descriptor.
    for class_flag, property_value, frame_mode, expected_sequence in (
        (1, 1, 0, 10), (0, 0, 1, 18), (0, 1, 1, 20),
    ):
        cp.u8_w(0x011D6FA2, class_flag)
        cp.u32_w(current_frame + 0x16A0, property_value)
        cp.u32_w(current_frame + 0x9C8, frame_mode)
        cp.call_thumb(STAGE2_SELECTOR, r0=descriptor, r1=current_work,
                      check_callee_saved=True)
        sequence_function = cp.u32_r(descriptor + 8)
        assert sequence_function == cp.u32_r(STAGE2_SEQUENCES + expected_sequence * 20 + 8)
    assert stage_selections == [0x20A, 0x212, 0x214]
    assert sequence_function == 0x4778ED
    cp.stubs[0xB015BA] = cp._stub_noop_ret0
    cp.u8_w(current_work + 0x27, 3)
    cp.call_thumb(sequence_function, r0=current_work, check_callee_saved=True)
    continuation, continuation_work = cp.posted_tasks[-1]
    assert (continuation, continuation_work) == (CAPTURE_CONTINUATION, current_work)
    assert cp.u32_r(DEFERRED_STATE) == 0

    def allow_continuation(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == 0xFFFFFEFF
        cp._return_from_stub(mu)

    _, next_work = supply_capture_start_services(cp, sequence_id)
    cp.stubs[0xAC60CC] = allow_continuation
    cp.call_thumb(continuation, r0=continuation_work, check_callee_saved=True)
    assert cp.u32_r(SEQUENCE_ID) == sequence_id
    assert cp.u32_r(DEFERRED_STATE) == (2 << 16) | 1
    assert cp.posted_tasks[-1] == (RUN_CAPTURE_WORK, next_work)
    assert cp.signals == [0x100000, 0x40000]
    print("PASS Stage 2 continuation reopens native capture and posts work for the same sequence")


def check_stage3_enable_capture_after_release():
    for mode, plan, ordinal, frame_error, expects_frame in (
        (1, 2, 0, 0, True), (1, 2, 1, 0, False), (1, 2, 0, 1, False),
        (3, 0, 0, 0, False),
    ):
        cp = CaptureCompletion()
        sequence_id = 15
        cp.u32_w(SEQUENCE_ID, sequence_id)
        cp.u32_w(0x01684340, sequence_id)
        capture_config = cp.alloc(0x320)
        cp.u32_w(capture_config + 0x120, plan)
        cp.u32_w(capture_config + 0x138, 1)
        cp.u32_w(capture_config + 0x13C, 1)
        cp.call_thumb(CONFIGURE_CAPTURE_MANAGER, r0=capture_config,
                      check_callee_saved=True)
        assert cp.u32_r(CAPTURE_MANAGER_MODE) == mode
        assert cp.u32_r(CAPTURE_PLAN_COUNT) == plan

        frame, work = cp.make_frame(frame_id=6)
        cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        cp.u32_w(frame + 0x210, ordinal)
        cp.u32_w(frame + 0x5C10, plan)
        cp.u32_w(FRAME_ORDINAL, 1)
        cp.u32_w(SHARED_CAPTURE_CONTEXT, cp.alloc(0x54B4))
        cp.call_thumb(CAPTURE_SEQUENCES_INIT, check_callee_saved=True)
        descriptor = cp.alloc(20)
        cp.call_thumb(STAGE3_SELECTOR, r0=descriptor, r1=work, check_callee_saved=True)
        sequence_function = cp.u32_r(descriptor + 8)
        assert sequence_function == 0x478C65  # Stage 3 sequence 2.

        cp.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        cp.call_thumb(CAPTURE_RELEASE_CALLBACK, r0=sequence_id, check_callee_saved=True)
        assert cp.u32_r(DEFERRED_STATE) == cp.u32_r(ADDR_CTRL + 0xC) == 0
        assert cp.signals == [0x100000]
        cp.u8_w(work + 0x27, 1)
        cp.call_thumb(sequence_function, r0=work, check_callee_saved=True)
        callback, callback_work = cp.posted_tasks[-1]
        assert (callback, callback_work) == (STAGE3_ENABLE_CAPTURE, work)
        cp.u32_w(frame + 0x6184, frame_error)

        next_frame, next_work = cp.make_frame(frame_id=7)
        exposure_requests = []

        def queue_exposure_request(mu):
            address = mu.reg_read(A.UC_ARM_REG_R0)
            command, valid = struct.unpack("<IB", mu.mem_read(address, 5))
            exposure_requests.append((command, valid))
            cp._return_from_stub(mu)

        def allocate_frame(mu):
            assert cp.u32_r(DEFERRED_STATE) == 1 << 16
            cp._return_from_stub(mu, next_frame)

        def fill_bytes(mu):
            address = mu.reg_read(A.UC_ARM_REG_R0)
            size = mu.reg_read(A.UC_ARM_REG_R1)
            value = mu.reg_read(A.UC_ARM_REG_R2)
            mu.mem_write(address, bytes([value]) * size)
            cp._return_from_stub(mu)

        def supply_work_descriptor(mu):
            mu.mem_write(mu.reg_read(A.UC_ARM_REG_R0), bytes(20))
            cp._return_from_stub(mu)

        # Keep the Stage 3 dispatch, reference accounting, request construction,
        # frame initialization and final submission native.
        for address in (0x5DA9C4, 0xAC5F6C, 0xAED75C, 0x85B968, 0x4A1D48, 0xB0CC5C):
            cp.stubs[address] = cp._stub_noop_ret0
        cp.stubs.update({
            0xAF23A0: queue_exposure_request,
            0x468294: allocate_frame,
            0xAED26C: cp._stub_ret_const(next_work),
            0x612924: fill_bytes,
            0x477B9C: supply_work_descriptor,
        })
        previous_jobs = len(cp.posted_tasks)
        cp.call_thumb(callback, r0=callback_work, check_callee_saved=True)
        if mode == 3:
            assert cp.signals == [0x100000, 0x100, 0x80], cp.signals
        if expects_frame:
            assert exposure_requests == [(0xE, 1)]
            assert cp.posted_tasks[previous_jobs:] == [(RUN_CAPTURE_WORK, next_work)]
            assert cp.u32_r(next_work) == next_frame
            assert cp.u32_r(next_frame + FRAME_SEQUENCE_ID) == sequence_id
            assert cp.u32_r(DEFERRED_STATE) == 1 << 16
        else:
            assert not exposure_requests
            assert len(cp.posted_tasks) == previous_jobs
            assert cp.u32_r(DEFERRED_STATE) == 0
    print("PASS Stage 3 enables another same-sequence frame after release with a finite open plan")


class DeferredCountFixture(LateFrameCompletion):
    """Offline prototype with an explicit, fixture-supplied admission boundary."""

    def __init__(self, sequence_id, *, following_sequences=()):
        super().__init__()
        self.sequence_id = sequence_id
        self.following_sequences = following_sequences
        self.held_counts = []
        self.pending_packets = deque()
        self.final_attempted = False
        self.final_delivered = False
        self.stubs[COUNT_SEND_SITE] = self._hold_owned_count

    def _hold_owned_count(self, mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        size = mu.reg_read(A.UC_ARM_REG_R1)
        assert size == COUNT_PACKET.size
        packet = bytes(mu.mem_read(address, size))
        header, nid, sequence_id, tag, count = COUNT_PACKET.unpack(packet)
        assert (header & 0xFF, nid, tag) == (4, COUNT_NOTIFY, 0xF000)
        if sequence_id == self.sequence_id:
            self.held_counts.append(count)
        elif not self._hold_following_packet(sequence_id, packet):
            return
        mu.reg_write(A.UC_ARM_REG_R0, 0)
        mu.reg_write(A.UC_ARM_REG_PC, COUNT_SEND_RETURN | 1)

    def _hold_following_packet(self, sequence_id, packet):
        if self.final_delivered or sequence_id not in self.following_sequences:
            return False
        self.pending_packets.append(packet)
        return True

    def publish_if_ready(self, registered_by_frame, *, admission_closed, transport=None):
        if not admission_closed or self.final_delivered or None in registered_by_frame.values():
            return False
        if not self.final_attempted:
            registered = sum(registered_by_frame.values())
            if registered:
                packet = COUNT_PACKET.pack(4, COUNT_NOTIFY, self.sequence_id, 0xF000, registered)
                self.pending_packets.appendleft(packet)
            self.final_attempted = True
        if transport is None:
            transport = native_playback_transport
        while self.pending_packets:
            result, delivered = transport(self, self.pending_packets[0])
            if result:
                return False
            self.pending_packets.popleft()
            self.notifications.extend(delivered)
        self.final_delivered = True
        return True


def native_playback_transport(cp, packet, *, reject=False):
    """Execute the stock AP sender with an offline IPC allocator and queue."""
    destination = 0x80020002
    packet_size = len(packet)
    message_address = cp.alloc(packet_size)
    delivered = []
    freed = []

    def allocate(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == destination
        assert mu.reg_read(A.UC_ARM_REG_R2) == packet_size
        assert mu.reg_read(A.UC_ARM_REG_R3) == 1
        cp.u32_w(mu.reg_read(A.UC_ARM_REG_R1), message_address)
        cp._return_from_stub(mu)

    def source(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == message_address
        assert mu.reg_read(A.UC_ARM_REG_R1) == 0x90030001
        cp._return_from_stub(mu)

    def copy(mu):
        dest = mu.reg_read(A.UC_ARM_REG_R0)
        src = mu.reg_read(A.UC_ARM_REG_R1)
        size = mu.reg_read(A.UC_ARM_REG_R2)
        assert (dest, size) == (message_address, packet_size)
        mu.mem_write(dest, bytes(mu.mem_read(src, size)))
        cp._return_from_stub(mu, dest)

    def enqueue(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == destination
        assert mu.reg_read(A.UC_ARM_REG_R1) == message_address
        if not reject:
            delivered.append(bytes(mu.mem_read(message_address, packet_size)))
        cp._return_from_stub(mu, int(reject))

    def free(mu):
        assert mu.reg_read(A.UC_ARM_REG_R0) == destination
        assert mu.reg_read(A.UC_ARM_REG_R1) == message_address
        freed.append(message_address)
        cp._return_from_stub(mu)

    def diagnostic(mu):
        assert reject and mu.reg_read(A.UC_ARM_REG_LR) == 0x4A8007
        cp._return_from_stub(mu)

    original_stubs = cp.stubs.copy()
    del cp.stubs[SEND_TO_AP]
    cp.stubs.update({0x559190: allocate, 0xBCFBC4: source, 0x612240: copy,
                     0x558AC4: enqueue, 0x55928C: free, 0xB287B4: diagnostic})
    try:
        address = cp.alloc(packet_size)
        cp.mu.mem_write(address, packet)
        result = cp.call_thumb(SEND_TO_AP, r0=address, r1=packet_size,
                               check_callee_saved=True)["r0"]
    finally:
        cp.stubs = original_stubs
    assert delivered == ([] if reject else [packet])
    assert freed == ([message_address] if reject else [])
    return result, delivered


def check_deferred_count_publication(app_fw):
    cp = DeferredCountFixture(15, following_sequences=(16,))
    registered_frames = {2: True, 3: True, 4: None}

    def waiting_for_late_frame():
        assert not cp.publish_if_ready(registered_frames, admission_closed=False)
        assert not cp.publish_if_ready(registered_frames, admission_closed=True)
        assert not cp.notifications
        assert ap_count_decision(app_fw, cp.notifications, (2,)) == (
            (-1,), 1, (1, 1), [],
        )

    assert run_late_frame_case(cp, waiting_for_late_frame, use_selected_count=False) == 15
    assert cp.held_counts == [1] and not cp.notifications
    assert cp.signals == [0x1000, 0x100000]
    registered_frames[4] = True
    assert not cp.publish_if_ready(registered_frames, admission_closed=False)

    # Schedule another batch's stock notifier while the earlier one is held.
    # The earlier AP descriptor must consume the next count it sees.
    cp.u32_w(SEQUENCE_ID, 16)
    cp.u32_w(0x01684340, 16)  # Capture-context key for the later batch.
    cp.u32_w(IN_FLIGHT, 1)
    cp.u32_w(ADDR_RAW_POOL + 0x2C, 1)
    cp.call_thumb(COUNT_FINISH, check_callee_saved=True)
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert not cp.notifications and len(cp.pending_packets) == 1
    assert cp.publish_if_ready(registered_frames, admission_closed=True)
    assert not cp.publish_if_ready(registered_frames, admission_closed=True)
    earlier, later = cp.notifications
    assert COUNT_PACKET.unpack(earlier)[2:] == (15, 0xF000, 3)
    assert COUNT_PACKET.unpack(later)[2:] == (16, 0xF000, 1)
    final = ((3,), 0, (0, 0), [(0x011C, 0)])
    assert ap_count_decision(app_fw, (earlier,), (2,), registrations_before_count=1) == final
    assert ap_count_decision(app_fw, (earlier,), (2,), registrations=1) == final
    print("PASS hold only the batch count; three saves yield one native notification")

    assert ap_count_decision(app_fw, (later, earlier), (3, 1)) == (
        (1, 3), 1, (1, 1), [],
    )
    assert ap_count_decision(app_fw, cp.notifications, (3, 1)) == (
        (3, 1), 0, (0, 0), [(0x011C, 0), (0x011C, 0)],
    )
    print("PASS buffered later count follows the previous batch in AP descriptor order")

    outcome, messages = native_playback_transport(cp, cp.notifications[0], reject=True)
    assert outcome == 0xFFFFFFFF and not messages
    print("PASS original IPC sender frees the packet on a simulated enqueue rejection")

    mixed = DeferredCountFixture(15)
    mixed.run_deferred_capture((False, True, True), shutter_ticks=230000,
                               use_selected_count=False, release_before_selection=True)
    assert not mixed.notifications
    assert mixed.publish_if_ready({2: False, 3: True, 4: True}, admission_closed=True)
    assert len(mixed.notifications) == 1
    assert ap_count_decision(app_fw, mixed.notifications, (2,)) == (
        (2,), 0, (0, 0), [(0x011C, 0)],
    )
    print("PASS one discard and two saves yield a count of two")

    cancelled = DeferredCountFixture(15)
    cancelled.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")  # Reproduce the old zero packet.
    cancelled.run_deferred_capture((False, False, False), shutter_ticks=None,
                                   use_selected_count=False, release_before_selection=True)
    assert cancelled.held_counts == [0]
    assert cancelled.publish_if_ready(dict.fromkeys(registered_frames, False),
                                      admission_closed=True)
    assert not cancelled.notifications
    print("PASS cancellation drops the held zero and never publishes a count")

    ordinary = DeferredCountFixture(16)
    ordinary.run_capture(select_before_completion=True)
    assert not ordinary.held_counts
    assert ap_count_decision(app_fw, ordinary.notifications, (1,)) == (
        (1,), 0, (0, 0), [(0x011C, 0)],
    )
    print("PASS a different sequence keeps its stock count path")


def check_write_failure_preserves_registration(app_fw):
    correct = COUNT_PACKET.pack(4, COUNT_NOTIFY, 15, 0xF000, 3)
    undercount = COUNT_PACKET.pack(4, COUNT_NOTIFY, 15, 0xF000, 2)
    for submit_failed, error_code in ((False, 0), (False, 1), (True, 1)):
        write_result = (submit_failed, error_code)
        assert ap_count_decision(app_fw, (correct,), (0,), registrations_before_count=3,
                                 write_result=write_result) == (
            (3,), 0, (0, 0), [(0x011C, 0)],
        )
        assert ap_count_decision(app_fw, (undercount,), (0,), registrations_before_count=3,
                                 write_result=write_result) == (
            (2,), 1, (1, 1), [],
        )
    print("PASS both media failure paths preserve registrations; counting file successes undercounts")


class FrameDataCapture(LateFrameCompletion):
    def __init__(self):
        super().__init__()
        self.enqueued_starts = []
        self.enqueued_frame_data = []
        self.reject_frame_data = False
        del self.stubs[FRAME_DATA_STEP]
        for address in (0x44FBF8, 0x494F30, 0xAC62B2):
            self.stubs[address] = self._stub_noop_ret0
        self.stubs[0x612240] = self._copy_transport_bytes

    def make_frame(self, frame_id, **kwargs):
        frame, work = super().make_frame(frame_id, **kwargs)
        self.u32_w(frame + FRAME_DATA_ID, frame_id)
        return frame, work

    def _copy_transport_bytes(self, mu):
        dest = mu.reg_read(A.UC_ARM_REG_R0)
        src = mu.reg_read(A.UC_ARM_REG_R1)
        size = mu.reg_read(A.UC_ARM_REG_R2)
        mu.mem_write(dest, bytes(mu.mem_read(src, size)))
        self._return_from_stub(mu, dest)

    def _record_notification(self, mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        nid, = struct.unpack("<H", mu.mem_read(address + 2, 2))
        if nid == CAPTURE_START_NOTIFY:
            assert mu.reg_read(A.UC_ARM_REG_R1) == 24
            self.enqueued_starts.append(bytes(mu.mem_read(address, 24)))
            self._return_from_stub(mu)
            return
        if nid != FRAME_DATA_NOTIFY:
            super()._record_notification(mu)
            return
        assert mu.reg_read(A.UC_ARM_REG_R1) == 52
        if not self.reject_frame_data:
            self.enqueued_frame_data.append(bytes(mu.mem_read(address, 52)))
        self._return_from_stub(mu, int(self.reject_frame_data))


class ObservedDeferredCount(DeferredCountFixture, FrameDataCapture):
    """Track native frame submissions and dispositions in the offline prototype."""

    def __init__(self, sequence_id, *, following_sequences=()):
        super().__init__(sequence_id, following_sequences=following_sequences)
        self.registration_by_frame = {}
        self.frame_by_wire_id = {}
        self.held_frame_ids = set()
        self.frame_sending_data = None
        self.discard_step = self.stubs[DISCARD_FRAME_STEP]
        self.stubs[DISCARD_FRAME_STEP] = self._observe_discard
        self.mu.hook_add(UC_HOOK_CODE, self._observe_frame_data_step,
                         begin=FRAME_DATA_STEP, end=FRAME_DATA_STEP)

    def _stub_task_post(self, mu):
        super()._stub_task_post(mu)
        callback, work = self.posted_tasks[-1]
        if callback == RUN_CAPTURE_WORK:
            frame = self.u32_r(work)
            if self._owns_frame(frame) and self.u32_r(frame + 0x66F0) != 3:
                assert not self.final_attempted or frame in self.registration_by_frame
                self.registration_by_frame.setdefault(frame, None)

    def _owns_frame(self, frame):
        return self.u32_r(frame + FRAME_SEQUENCE_ID) == self.sequence_id

    def process_frame_stage4(self, frame, work, *args, **kwargs):
        # The stage fixture skips the sensor. Supply the initial native post
        # where the fixture has not already reached it through CaptureStart.
        if self._owns_frame(frame) and frame not in self.registration_by_frame:
            self.call_thumb(SUBMIT_CAPTURE_WORK, r0=work, check_callee_saved=True)
        super().process_frame_stage4(frame, work, *args, **kwargs)

    def _observe_frame_data_step(self, mu, _address, _size, _data):
        self.frame_sending_data = self.u32_r(mu.reg_read(A.UC_ARM_REG_R0))

    def _observe_discard(self, mu):
        frame = self.u32_r(mu.reg_read(A.UC_ARM_REG_R0))
        if self._owns_frame(frame):
            assert self.registration_by_frame[frame] is not True
            self.registration_by_frame[frame] = False
        self.discard_step(mu)

    def _record_notification(self, mu):
        address = mu.reg_read(A.UC_ARM_REG_R0)
        _, nid = struct.unpack("<HH", mu.mem_read(address, 4))
        if nid == STILL_INFO_NOTIFY:
            size = mu.reg_read(A.UC_ARM_REG_R1)
            packet = bytes(mu.mem_read(address, size))
            frame_id, = struct.unpack_from("<I", packet, 12)
            if not self.final_delivered and frame_id in self.held_frame_ids:
                self.pending_packets.append(packet)
                self._return_from_stub(mu)
                return
        elif nid == FRAME_DATA_NOTIFY and not self.reject_frame_data:
            size = mu.reg_read(A.UC_ARM_REG_R1)
            packet = bytes(mu.mem_read(address, size))
            sequence_id, frame_id = struct.unpack_from("<II", packet, 4)
            if sequence_id == self.sequence_id:
                frame = self.frame_sending_data
                assert frame is not None
                assert self._owns_frame(frame)
                assert self.registration_by_frame[frame] is not False
                assert self.u32_r(frame + FRAME_DATA_ID) == frame_id
                assert self.frame_by_wire_id.setdefault(frame_id, frame) == frame
                assert frame_id not in self.held_frame_ids
                if self.registration_by_frame[frame] is True:
                    self._return_from_stub(mu)
                    return
                self.registration_by_frame[frame] = True
            elif self._hold_following_packet(sequence_id, packet):
                assert frame_id not in self.frame_by_wire_id
                assert frame_id not in self.held_frame_ids
                self.held_frame_ids.add(frame_id)
                self._return_from_stub(mu)
                return
        super()._record_notification(mu)

    def publish_observed_if_ready(self, *, admission_closed, transport=None):
        return self.publish_if_ready(self.registration_by_frame, admission_closed=admission_closed,
                                     transport=transport)


def check_observed_completion_across_batches(app_fw):
    earlier_sequence, later_sequence = 15, 0x1000F
    cp = ObservedDeferredCount(earlier_sequence, following_sequences=(later_sequence,))

    def check_in_flight_frame():
        assert list(cp.registration_by_frame.values()) == [True, True, None]
        assert not cp.publish_observed_if_ready(admission_closed=True)
        assert not cp.notifications

    assert run_late_frame_case(cp, lambda: None, use_selected_count=False,
                               before_late_frame=check_in_flight_frame) == earlier_sequence
    assert list(cp.registration_by_frame.values()) == [True, True, True]
    assert not cp.publish_observed_if_ready(admission_closed=False)
    assert len(cp.enqueued_frame_data) == 3
    assert not cp.notifications

    cp.u32_w(SEQUENCE_ID, later_sequence)
    cp.u32_w(0x01684340, later_sequence)
    later_frame, later_work = cp.make_frame(frame_id=7, kind=0)
    cp.u32_w(later_frame + FRAME_SEQUENCE_ID, later_sequence)
    assert cp.call_thumb(FRAME_DATA_STEP, r0=later_work, check_callee_saved=True)["r0"] == 0
    cp.u32_w(IN_FLIGHT, 1)
    cp.u32_w(ADDR_RAW_POOL + 0x2C, 1)
    cp.call_thumb(COUNT_FINISH, check_callee_saved=True)
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    # The still-info producer's header is not in the archived AP record.
    # Associate the still-info work by frame ID even with another header word.
    later_still_info = still_info_fixture(0, frame_id=7)
    own_still_info = still_info_fixture(later_sequence, frame_id=3)
    packet_address = cp.alloc(len(later_still_info))
    cp.mu.mem_write(packet_address, own_still_info)
    cp.call_thumb(SEND_TO_AP, r0=packet_address, r1=len(own_still_info),
                  check_callee_saved=True)
    cp.mu.mem_write(packet_address, later_still_info)
    cp.call_thumb(SEND_TO_AP, r0=packet_address, r1=len(later_still_info),
                  check_callee_saved=True)
    assert len(cp.enqueued_frame_data) == 3 and not cp.notifications
    assert [struct.unpack_from("<HI", packet, 2) for packet in cp.pending_packets] == [
        (FRAME_DATA_NOTIFY, later_sequence), (COUNT_NOTIFY, later_sequence),
        (STILL_INFO_NOTIFY, 0),
    ]

    def reject_later_data(sender, packet):
        nid, = struct.unpack_from("<H", packet, 2)
        return native_playback_transport(sender, packet, reject=nid == FRAME_DATA_NOTIFY)

    assert not cp.publish_observed_if_ready(admission_closed=True, transport=reject_later_data)
    assert len(cp.notifications) == 1 and len(cp.pending_packets) == 3
    assert cp.publish_observed_if_ready(admission_closed=True)
    assert not cp.publish_observed_if_ready(admission_closed=True)
    assert len(cp.notifications) == 4
    earlier_count, later_data, later_count, later_info = cp.notifications
    assert later_info == later_still_info
    assert COUNT_PACKET.unpack(earlier_count)[2:] == (earlier_sequence, 0xF000, 3)
    ordered = (*cp.enqueued_frame_data, earlier_count, later_data, later_count)
    assert ap_count_decision(app_fw, (), (0, 0), ordered_packets=ordered,
                             expected_descriptors=((3, 3), (1, 1))) == (
        (3, 1), 0, (0, 0), [(0x011C, 0), (0x011C, 0)],
    )

    interleaved = (*cp.enqueued_frame_data, later_data, earlier_count, later_count)
    assert ap_count_decision(app_fw, (), (0, 0), ordered_packets=interleaved,
                             expected_descriptors=((4, 3), (0, 1))) == (
        (3, 1), 1, (1, 1), [],
    )
    earlier_data_and_info = []
    for packet in cp.enqueued_frame_data:
        frame_id, = struct.unpack_from("<I", packet, 8)
        earlier_data_and_info.extend((packet, still_info_fixture(0, frame_id)))
    expected_early_work = [(AP_FRAME_INFO_COUNTED, 1), (AP_STILL_INFO_BALANCED, 0)] * 3
    assert observe_ap_still_info_order(
        app_fw, (*earlier_data_and_info, *cp.notifications), entries=(0, 0),
    ) == (
        [*expected_early_work, (AP_AFTER_REG_CLEAR, 0), (AP_FRAME_INFO_COUNTED, 1),
         (AP_AFTER_REG_CLEAR, 1), (AP_STILL_INFO_BALANCED, 0)], 4,
    )
    assert observe_ap_still_info_order(
        app_fw, (*earlier_data_and_info, later_info, earlier_count, later_data, later_count),
        entries=(0, 0),
    ) == (
        [*expected_early_work, (AP_STILL_INFO_UNDERFLOW, -1)], 4,
    )
    print("PASS observed admissions delay the count and keep later frames with their AP batch")


def check_observed_completion_discards(app_fw):
    for selection, shutter_ticks in (((False, True, True), 230000),
                                     ((False, False, False), None)):
        cp = ObservedDeferredCount(15)
        cp.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")
        cp.run_deferred_capture(selection, shutter_ticks=shutter_ticks,
                               use_selected_count=False, release_before_selection=True)
        assert tuple(cp.registration_by_frame.values()) == selection
        assert cp.held_counts == [0]
        assert cp.publish_observed_if_ready(admission_closed=True)
        selected_count = sum(selection)
        assert len(cp.enqueued_frame_data) == selected_count
        if not selected_count:
            assert not cp.notifications
            continue
        assert ap_count_decision(app_fw, cp.notifications, (0,),
                                 frame_data_packets=cp.enqueued_frame_data) == (
            (selected_count,), 0, (0, 0), [(0x011C, 0)],
        )
    print("PASS observed discards keep mixed and cancelled batch counts accurate")


def check_observed_completion_seven_frame_replay(app_fw):
    sequence_id = 0x8000000F
    cp = ObservedDeferredCount(sequence_id)
    cp.u32_w(SEQUENCE_ID, sequence_id)
    cp.u32_w(0x01684340, sequence_id)
    cp.u32_w(0x01986634, 1)
    cp.u32_w(ADDR_RAW_POOL + 0x2C, 1)
    cp.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")
    works = []
    for frame_id in range(7):
        frame, work = cp.make_frame(frame_id, kind=0)
        cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        cp.call_thumb(SUBMIT_CAPTURE_WORK, r0=work, check_callee_saved=True)
        works.append(work)

    for work in works[:-1]:
        assert cp.call_thumb(FRAME_DATA_STEP, r0=work, check_callee_saved=True)["r0"] == 0
    cp.call_thumb(COUNT_FINISH, check_callee_saved=True)
    assert cp.held_counts == [0] and cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert not cp.publish_observed_if_ready(admission_closed=True)

    cp.reject_frame_data = True
    assert cp.call_thumb(FRAME_DATA_STEP, r0=works[-1], check_callee_saved=True)["r0"] == 2
    assert len(cp.enqueued_frame_data) == 6
    assert not cp.publish_observed_if_ready(admission_closed=True)

    cp.reject_frame_data = False
    for _ in range(2):
        assert cp.call_thumb(FRAME_DATA_STEP, r0=works[-1], check_callee_saved=True)["r0"] == 0
    assert len(cp.enqueued_frame_data) == 7
    assert list(cp.frame_by_wire_id) == list(range(7))
    assert not cp.publish_observed_if_ready(admission_closed=False)
    assert cp.publish_observed_if_ready(admission_closed=True)
    assert len(cp.notifications) == 1

    repaired = (*cp.enqueued_frame_data, cp.notifications[0])
    assert ap_count_decision(app_fw, (), (0,), ordered_packets=repaired,
                             expected_descriptors=((7, 7),)) == (
        (7,), 0, (0, 0), [(0x011C, 0)],
    )
    old_count = COUNT_PACKET.pack(4, COUNT_NOTIFY, sequence_id, 0xF000, 0)
    original = (*cp.enqueued_frame_data[:6], old_count, cp.enqueued_frame_data[6])
    assert ap_count_decision(app_fw, (), (0,), ordered_packets=original,
                             expected_descriptors=((7, 0),)) == (
        (0,), 1, (1, 1), [],
    )
    print("PASS observed seven-frame replay waits for accepted data and clears AP registration")


def still_info_fixture(sequence_id, frame_id):
    still_info = bytearray(STILL_INFO_PACKET_SIZE)
    struct.pack_into("<HHIII", still_info, 0, 4, STILL_INFO_NOTIFY, sequence_id, 0, frame_id)
    for block in (0xB8, 0x218):
        struct.pack_into("<I", still_info, block, 3)  # Unused write descriptor.
    return bytes(still_info)


def check_ap_still_info_requires_registration(app_fw):
    cp = FrameDataCapture()
    sequence_id, frame_id = 15, 7
    frame, work = cp.make_frame(frame_id, kind=0)
    cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
    assert cp.call_thumb(FRAME_DATA_STEP, r0=work, check_callee_saved=True)["r0"] == 0
    frame_data, = cp.enqueued_frame_data
    still_info = still_info_fixture(sequence_id, frame_id)
    assert observe_ap_still_info_order(app_fw, (frame_data, still_info)) == (
        [(AP_FRAME_INFO_COUNTED, 1), (AP_STILL_INFO_BALANCED, 0)], 1,
    )
    assert observe_ap_still_info_order(app_fw, (still_info, frame_data)) == (
        [(AP_STILL_INFO_UNDERFLOW, -1)], 1,
    )
    print("PASS native still-info before frame registration reaches AP counter-underflow fatal path")


def check_native_frame_data_notification(app_fw):
    cp = FrameDataCapture()
    cp.run_deferred_capture((False, True, True), shutter_ticks=230000,
                            use_selected_count=False)
    frame_data_packets = tuple(cp.enqueued_frame_data)
    assert [struct.unpack_from("<II", packet, 4) for packet in frame_data_packets] == [
        (15, 3), (15, 4),
    ]
    print("PASS native frame-data sender reports the selected RAW frames and their sequence")

    frame, work = cp.make_frame(5, kind=0)
    cp.u32_w(frame + FRAME_SEQUENCE_ID, 16)
    cp.reject_frame_data = True
    result = cp.call_thumb(FRAME_DATA_STEP, r0=work, check_callee_saved=True)["r0"]
    assert result == 2 and tuple(cp.enqueued_frame_data) == frame_data_packets
    print("PASS a rejected frame-data enqueue returns the native stage error")

    count = COUNT_PACKET.pack(4, COUNT_NOTIFY, 15, 0xF000, 2)
    assert ap_count_decision(app_fw, (count,), (0,), frame_data_packets=frame_data_packets,
                             write_result=(True, 1)) == (
        (2,), 0, (0, 0), [(0x011C, 0)],
    )
    print("PASS native frame-data packets register both frames despite a later media failure")


def check_capture_hold_before_timeshift_selection(app_fw, *, bypass_count_gate):
    class DeferredFrameDataCapture(DeferredCountFixture, FrameDataCapture):
        pass

    sequence_id = 15
    cp = DeferredFrameDataCapture(sequence_id)
    raw_releases = []

    def record_raw_release(_mu, _address, _size, _data):
        raw_releases.append(len(cp.enqueued_frame_data))

    cp.mu.hook_add(UC_HOOK_CODE, record_raw_release,
                   begin=RELEASE_RAW_SEQUENCE, end=RELEASE_RAW_SEQUENCE)
    assert bytes(cp.mu.mem_read(COUNT_BRANCH, 2)) == b"\x32\xd0"
    if bypass_count_gate:
        cp.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")  # Match the v5.3.0 field build.
    cp.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
    early = cp.prepare_capture((100000, 130000))

    shutter_ticks = 160000
    cp.call_thumb(TIMESHIFT_REC_START, r0=sequence_id, r1=shutter_ticks,
                  check_callee_saved=True)
    cp.u32_w(IN_FLIGHT, 3)
    cp.u32_w(CAPTURE_CREDITS, 4)
    cp.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    for _ in early:
        cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    # The original CaptureStart takes the last frame's hold before posting work.
    cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    late, late_work = stamp_timeshift_frame(cp, 4, sequence_id, 165000)
    cp.call_thumb(TIMESHIFT_COPY_EVENTS, r0=late + 0x6700, check_callee_saved=True)

    for _, work in early:
        cp.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
    assert cp.u32_r(DEFERRED_STATE) >> 16 == 2
    assert cp.u32_r(IN_FLIGHT) == 1
    cp.u32_w(SP0, shutter_ticks)
    cp.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=2, r3=4, check_callee_saved=True)
    cp.drain_stage6()
    assert len(cp.enqueued_frame_data) == 2

    cp.call_thumb(CAPTURE_RELEASE_CALLBACK, r0=sequence_id, check_callee_saved=True)
    assert cp.u32_r(DEFERRED_STATE) == 1 << 16
    assert not cp.held_counts and not raw_releases

    cp.process_frame_stage4(late, late_work)
    assert late_work not in cp.callbacks
    cp.call_thumb(CAPTURE_COMPLETE, r0=late_work, check_callee_saved=True)
    assert cp.u32_r(DEFERRED_STATE) == cp.u32_r(IN_FLIGHT) == 0
    assert cp.held_counts == ([0] if bypass_count_gate else [])
    assert (0x1000 in cp.signals) == (not bypass_count_gate)
    assert not cp.notifications and len(cp.enqueued_frame_data) == 2
    assert raw_releases == [2]
    frames = (*early, (late, late_work))
    assert cp.mu.mem_read(late + SAVE_SELECTED, 1) == b"\0"

    registered = {2: True, 3: True, 4: None}
    assert not cp.publish_if_ready(registered, admission_closed=True)
    cp.process_frame_stage5(late, late_work)
    cp.finish_capture(frames, (True, True, True))
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    actual_packets = tuple(cp.enqueued_frame_data)
    observed_frames = [struct.unpack_from("<II", packet, 4) for packet in actual_packets]
    assert observed_frames == [(sequence_id, frame_id) for frame_id in registered]
    original_packets = actual_packets
    if bypass_count_gate:
        zero_count = COUNT_PACKET.pack(4, COUNT_NOTIFY, sequence_id, 0xF000, 0)
        original_packets = (*actual_packets[:2], zero_count, actual_packets[2])
    expected_count = 0 if bypass_count_gate else -1
    assert ap_count_decision(
        app_fw, (), (0,), ordered_packets=original_packets,
        expected_descriptors=((3, expected_count),),
    ) == ((expected_count,), 1, (1, 1), [])

    assert cp.publish_if_ready(dict.fromkeys(registered, True), admission_closed=True)
    assert ap_count_decision(
        app_fw, (), (0,), ordered_packets=actual_packets + tuple(cp.notifications),
        expected_descriptors=((3, 3),),
    ) == ((3,), 0, (0, 0), [(0x011C, 0)])
    assert raw_releases == [2]
    gate = "v5.3.0 bypass" if bypass_count_gate else "stock gate"
    print(f"PASS {gate}: native capture hold drains before late registration; delayed count closes AP")


def check_count_published_before_exposure_drain():
    cp = CaptureCompletion()
    sequence_id, last_ordinal = 0x8000000F, 1
    cp.u32_w(SEQUENCE_ID, sequence_id)
    cp.u32_w(0x01684340, sequence_id)
    cp.u32_w(0x01986634, 1)
    cp.u32_w(IN_FLIGHT, 2)
    cp.u32_w(ADDR_RAW_POOL + 0x2C, 2)
    queue = cp.alloc(0x14)
    other_queue = cp.alloc(0x14)
    node = cp.alloc(0x10)
    pool = cp.alloc(0xC)
    sentinel = queue + 4
    cp.u32_w(EXPOSURE_JOB_QUEUES, queue)
    cp.u32_w(EXPOSURE_JOB_QUEUES + 4, other_queue)
    cp.u32_w(EXPOSURE_JOB_POOL_READY, 1)
    cp.mu.mem_write(sentinel, struct.pack("<IIII", sentinel, sentinel, 0, pool))
    cp.mu.mem_write(pool, struct.pack("<III", node, 0, 1))

    logs = []

    def record_capture_log(mu):
        logs.append(tuple(mu.reg_read(register) for register in (
            A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3,
        )))
        cp._return_from_stub(mu)

    cp.stubs[0xB27856] = record_capture_log
    for service in (0x5E62B4, 0x5E2088, 0x5E24E0):
        cp.stubs[service] = cp._stub_noop_ret0
    result = cp.call_thumb(QUEUE_EXPOSURE_JOB, r0=0, r2=sequence_id,
                           r3=last_ordinal, check_callee_saved=True)
    assert result["r0"] == 1
    assert cp.u32_r(queue + 0xC) == 1 and cp.u32_r(pool + 8) == 0
    cp.call_thumb(COUNT_FINISH, r0=last_ordinal, check_callee_saved=True)
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 1
    assert cp.notifications == [COUNT_PACKET.pack(4, COUNT_NOTIFY, sequence_id, 0xF000, 2)]
    assert logs[-2:] == [(4, 0x6016, 2, 0), (2, 0x22, 0x0F000100, 2)]

    cp.call_thumb(RELEASE_RAW_SEQUENCE, check_callee_saved=True)
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert logs[-3:] == [(4, 0x6016, 1, 0), (4, 0x6015, 0, 0),
                         (4, 0x6018, 0, last_ordinal << 16 | 0xF)]
    assert cp.call_thumb(EXPOSURE_QUEUES_IDLE)["r0"] == 0

    # Neither a matching truncated sequence nor a different frame can retire it.
    cp.u32_w(SP0, 0)  # Retire the head only, using the normal match operation.
    for job_sequence, job_ordinal in ((sequence_id ^ 0x10000, last_ordinal),
                                      (sequence_id, last_ordinal + 1)):
        result = cp.call_thumb(RETIRE_EXPOSURE_JOB, r0=1, r2=job_sequence,
                               r3=job_ordinal, check_callee_saved=True)
        assert result["r0"] == 0
        assert cp.u32_r(queue + 0xC) == 1
    result = cp.call_thumb(RETIRE_EXPOSURE_JOB, r0=1, r2=sequence_id, r3=last_ordinal,
                           check_callee_saved=True)
    assert result["r0"] == 1
    assert cp.u32_r(queue + 0xC) == 0
    assert cp.u32_r(pool) == node and cp.u32_r(pool + 8) == 1
    assert cp.call_thumb(EXPOSURE_QUEUES_IDLE)["r0"] == 1
    assert len(cp.notifications) == 1
    print("PASS stock count precedes RAW and exposure queue drain")


def capture_sequences_across_wrap(app_fw):
    ap = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    lock_services = {0x1907DEC, 0x1907E18}
    map_ap_pages(ap, app_fw, {AP_CAPTURE_SEQUENCE_ALLOCATOR & ~0xFFF}
                 | {address & ~0xFFF for address in lock_services})
    counter_page = AP_CAPTURE_SEQUENCE_COUNTER & ~0xFFF
    ap.mem_map(counter_page, 0x1000)
    ap.mem_write(AP_CAPTURE_SEQUENCE_COUNTER, struct.pack("<I", 0xFFFFFFFD))
    stack = 0x100000
    ap.mem_map(stack, 0x1000)

    def bypass_locks(mu, address, _size, _data):
        if address in lock_services:
            mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))

    ap.hook_add(UC_HOOK_CODE, bypass_locks)
    sequences = []
    for _ in range(2):
        ap.reg_write(UC_ARM64_REG_SP, stack + 0x1000)
        ap.reg_write(UC_ARM64_REG_LR, 0)
        ap.emu_start(AP_CAPTURE_SEQUENCE_ALLOCATOR, 0, count=35)
        assert ap.reg_read(UC_ARM64_REG_PC) == 0
        sequence, = struct.unpack("<I", ap.mem_read(AP_CAPTURE_SEQUENCE_COUNTER, 4))
        assert ap.reg_read(UC_ARM64_REG_X0) == sequence
        sequences.append(sequence)
    assert sequences == [0xFFFFFFFE, 0x80000001]
    return sequences


def check_overlapping_capture_batches(app_fw):
    cp = FrameDataCapture()
    first_sequence, next_sequence = capture_sequences_across_wrap(app_fw)
    # Frame ID allocation is supplied by make_frame; execute the stock packet builder.
    del cp.stubs[CAPTURE_START_NOTIFY_STEP]
    cp.stubs[0xAFACBA] = cp._stub_noop_ret0
    for sequence_id, frame_id in ((first_sequence, 0), (first_sequence, 1), (next_sequence, 2)):
        frame, work = cp.make_frame(frame_id, kind=0)
        cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        if frame_id in (0, 2):
            assert cp.call_thumb(
                CAPTURE_START_NOTIFY_STEP, r0=work, check_callee_saved=True,
            )["r0"] == 0
        assert cp.call_thumb(FRAME_DATA_STEP, r0=work, check_callee_saved=True)["r0"] == 0
    assert [struct.unpack_from("<I12xI", packet, 4) for packet in cp.enqueued_starts] == [
        (first_sequence, 0), (next_sequence, 2),
    ]
    first_frame, second_frame, next_frame = cp.enqueued_frame_data
    assert [struct.unpack_from("<II", packet, 4) for packet in cp.enqueued_frame_data] == [
        (first_sequence, 0), (first_sequence, 1), (next_sequence, 2),
    ]

    count_packets = []
    for sequence_id, count in ((first_sequence, 2), (next_sequence, 1)):
        result, packets = native_playback_transport(
            cp, COUNT_PACKET.pack(4, COUNT_NOTIFY, sequence_id, 0xF000, count),
        )
        assert result == 0
        count_packets.extend(packets)
    first_count, next_count = count_packets

    overlapping = (first_frame, second_frame, next_frame, first_count, next_count)
    assert ap_count_decision(
        app_fw, (), (0, 0), ordered_packets=overlapping,
        expected_descriptors=((3, 2), (0, 1)),
    ) == ((2, 1), 1, (1, 1), [])
    print("PASS native AP assigns the next batch's frame to the open first descriptor")

    serialized = (first_frame, second_frame, first_count, next_frame, next_count)
    assert ap_count_decision(
        app_fw, (), (0, 0), ordered_packets=serialized,
        expected_descriptors=((2, 2), (1, 1)),
    ) == ((2, 1), 0, (0, 0), [(0x011C, 0), (0x011C, 0)])
    print("PASS native AP closes both descriptors when frames follow the first count")


def main():
    assert hashlib.sha256(STOCK_BIN).hexdigest() == (
        "61b7fe5c0ce227ea865d799b81fe77ae359b7c5dcd39d13c9c2241d9cad23559"
    )
    app_fw = Path(sys.argv[5]).read_bytes()
    assert hashlib.sha256(app_fw).hexdigest() == (
        "e65fd595052be5d0e98ce8000dfcb94f90a2f8309de70ef140375052009b0ef3"
    )
    cases = (
        ("completion before save selection", False, False, 1, [0x1000], (-1, 1)),
        ("same order with v5.3.0 bypass", False, True, 1, [], (0, 1)),
        ("save selected before completion", True, False, 1, [], (1, 0)),
        ("save selected, but AP count differs", True, False, 2, [], (1, 1)),
    )
    for name, select_first, bypass, entries, signals, expected in cases:
        cp = CaptureCompletion()
        cp.run_capture(select_before_completion=select_first, bypass=bypass)
        assert cp.signals == signals, (name, cp.signals)
        if cp.notifications:
            assert struct.unpack_from("<I", cp.notifications[0], 4)[0] == 15
        (received,), active, registration, published = ap_count_decision(
            app_fw, cp.notifications, (entries,)
        )
        assert (received, active) == expected, (name, received, active)
        assert registration == (active, active), (name, registration)
        assert published == ([(0x011C, 0)] if active == 0 else []), (name, published)
        print(f"PASS {name}: received={received}, AP entries={entries}, "
              f"AP active={active}, registration={registration}")

    assert ap_count_decision(app_fw, cp.notifications, (1,), special_mode=True) == (
        (-1,), 1, (1, 1), []
    )
    print("PASS AP alternate-mode guard: matching wire count never reaches descriptor")

    # Repeat the original batch's sequence ID, supplying its correct count
    # after an incorrect zero. The receiver's scalar no longer includes the ID.
    correct = cp.notifications[0]
    first = bytearray(correct)
    struct.pack_into("<I", first, 12, 0)
    result = ap_count_decision(app_fw, (bytes(first), correct), (1, 1))
    assert result == ((0, 1), 1, (1, 1), []), result
    print("PASS AP retry: correct count goes to the next descriptor, head remains open")

    delayed = CaptureCompletion()
    delayed.run_deferred_capture((True,), shutter_ticks=185000, use_selected_count=False)
    assert delayed.signals == [0x1000, 0x100000]
    assert not delayed.notifications
    assert ap_count_decision(app_fw, delayed.notifications, (1,)) == ((-1,), 1, (1, 1), [])
    print("PASS delayed notifier: save selected before dispatch, but count already lost")

    selected = CaptureCompletion()
    selected.run_deferred_capture((False, True, True), shutter_ticks=230000,
                                  use_selected_count=True)
    assert selected.signals == [0x100000] and len(selected.notifications) == 1
    assert ap_count_decision(app_fw, selected.notifications, (2,)) == (
        (2,), 0, (0, 0), [(0x011C, 0)]
    )
    print("PASS local selected count: 2 saves, 1 discard, AP closes, CP accounting intact")

    assert ap_count_decision(app_fw, selected.notifications, (0,), registrations=1) == (
        (2,), 1, (1, 1), []
    )
    assert ap_count_decision(app_fw, selected.notifications, (0,), registrations=2) == (
        (2,), 0, (0, 0), [(0x011C, 0)]
    )
    print("PASS AP entries after notification: first waits, second closes registration")

    assert ap_count_decision(app_fw, (correct,), (0,), registrations=1) == (
        (1,), 0, (0, 0), [(0x011C, 0)]
    )
    print("PASS AP undercount guard case: advertised single frame can close on the first entry")

    early = CaptureCompletion()
    early.run_deferred_capture((False, True, True), shutter_ticks=230000,
                               use_selected_count=True,
                               release_before_selection=True)
    assert early.signals == [0x1000, 0x100000] and not early.notifications
    print("PASS early native release: later selections cannot change the first notification")

    cancelled = CaptureCompletion()
    cancelled.run_deferred_capture((False, False, False), shutter_ticks=None,
                                   use_selected_count=True)
    assert cancelled.signals == [0x1000, 0x100000] and not cancelled.notifications
    print("PASS local selected count on discard: no AP count sent")

    # Match the field configuration. The camera's actual AP registration
    # count is unavailable, so both five and six entries are tested below.
    five_selected = (True,) * 5
    for early_release in (False, True):
        count_case = CaptureCompletion()
        assert bytes(count_case.mu.mem_read(COUNT_BRANCH, 2)) == b"\x32\xd0"
        count_case.mu.mem_write(COUNT_BRANCH, b"\x00\xbf")
        count_case.run_deferred_capture(
            five_selected, shutter_ticks=235000, use_selected_count=False,
            release_before_selection=early_release, count_mode=True,
        )
        assert len(count_case.notifications) == 1
        assert ap_count_decision(app_fw, count_case.notifications, (5,)) == (
            (0,), 1, (1, 1), [],
        )
        print(f"PASS Count 5f bypass sends zero with release before selection={early_release}")

    count_case = CaptureCompletion()
    count_case.run_deferred_capture(
        five_selected, shutter_ticks=235000, use_selected_count=True, count_mode=True,
    )
    assert len(count_case.notifications) == 1
    assert ap_count_decision(app_fw, count_case.notifications, (5,)) == (
        (5,), 0, (0, 0), [(0x011C, 0)],
    )
    assert ap_count_decision(app_fw, count_case.notifications, (6,)) == (
        (5,), 1, (1, 1), [],
    )
    print("PASS Count 5f selected count closes five entries and leaves six pending")

    # The field trace has six registration-dispatch completions before the
    # zero count and one after it. Exercise that order on a single descriptor.
    notification = bytearray(correct)
    struct.pack_into("<I", notification, 12, 0)
    assert ap_count_decision(app_fw, (bytes(notification),), (6,), registrations=1) == (
        (0,), 1, (1, 1), [],
    )
    struct.pack_into("<I", notification, 12, 6)
    assert ap_count_decision(app_fw, (bytes(notification),), (6,)) == (
        (6,), 0, (0, 0), [(0x011C, 0)],
    )
    struct.pack_into("<I", notification, 12, 7)
    assert ap_count_decision(app_fw, (bytes(notification),), (6,)) == (
        (7,), 1, (1, 1), [],
    )
    assert ap_count_decision(app_fw, (bytes(notification),), (6,), registrations=1) == (
        (7,), 0, (0, 0), [(0x011C, 0)],
    )
    print("PASS late seventh entry: zero stays open, six closes early, seven waits and closes")
    check_late_frame_after_timeshift_drain(app_fw)
    check_release_command_and_unstamped_frame(app_fw)
    check_release_can_post_same_sequence_start()
    check_ee_start_enable_with_late_frame()
    check_power_off_callback()
    check_capture_continuation_gate()
    check_continuation_reopens_native_capture()
    check_stage3_enable_capture_after_release()
    check_deferred_count_publication(app_fw)
    check_write_failure_preserves_registration(app_fw)
    check_native_frame_data_notification(app_fw)
    check_observed_completion_across_batches(app_fw)
    check_observed_completion_discards(app_fw)
    check_observed_completion_seven_frame_replay(app_fw)
    check_ap_still_info_requires_registration(app_fw)
    for bypass_count_gate in (False, True):
        check_capture_hold_before_timeshift_selection(app_fw, bypass_count_gate=bypass_count_gate)
    check_count_published_before_exposure_drain()
    check_overlapping_capture_batches(app_fw)
    check_v570_stage6_deferred_completion(app_fw)


def check_v570_stage6_deferred_completion(app_fw, native_mode=1, *, capture_factory=CaptureCompletion):
    """Verify v5.7.0 Stage-6 deferred 0x46A5D8 + Stage-4 0x1002 filter with stock COUNT_BRANCH."""
    # Case A: mixed discard + 2 saves + 1 trailing normal (kind=0) frame, stock COUNT_BRANCH intact.
    cp = capture_factory(native_mode=native_mode)
    cp.reset_timeshift_ctrl(mode=0, limit=50, pool_lim=24)
    cp.u32_w(ADDR_RAW_POOL + 0x2C, 1)  # Open capture-session reference.
    assert bytes(cp.mu.mem_read(COUNT_BRANCH, 2)) == b"\x32\xd0"
    d007_calls = []
    orig_ac6304 = cp.stubs[0xAC6304]

    def track_d007(mu):
        d007_calls.append(mu.reg_read(A.UC_ARM_REG_R0))
        orig_ac6304(mu)

    cp.stubs[0xAC6304] = track_d007
    sequence_id = 15
    cp.u32_w(CAPTURE_MANAGER_MODE, 3)
    cp.u32_w(IN_FLIGHT, 4)
    cp.u32_w(0x01986634, native_mode)
    cp.u32_w(CAPTURE_CREDITS, 5)
    cp.u32_w(0x01684340, sequence_id)
    cp.u32_w(SEQUENCE_ID, sequence_id)
    cp.u32_w(DEFERRED_STATE, 0)
    cp.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)

    precap_frames = []
    for fid, ts in ((2, 100000), (3, 160000), (4, 190000)):
        frame, work = cp.make_frame(frame_id=fid, kind=2, bbc=0, ts_ticks=ts)
        cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        cp.u32_w(frame + 0x5C10, 6)
        cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        cp.process_frame_stage4_and_stage5(frame, work)
        precap_frames.append((fid, frame, work))

    assert cp.callbacks == []
    assert cp.u32_r(IN_FLIGHT) == 4
    assert cp.u32_r(CAPTURE_CREDITS) == 5
    assert d007_calls == []
    assert cp.notifications == []
    assert [cp.per_frame[fid]["lamp_0x1002"] for fid in (2, 3, 4)] == [0, 0, 0]
    st_mid = cp.read_hook_state()
    assert st_mid["active_tokens"] == 3 and st_mid["lamp_filtered"] == 3

    # Trailing normal kind=0 frame executes Stage-4 0x46A5D9 and Stage-4 0x1002 immediately.
    normal_frame, normal_work = cp.make_frame(frame_id=5, kind=0, bbc=0, ts_ticks=240000)
    cp.u32_w(normal_frame + FRAME_SEQUENCE_ID, sequence_id)
    cp.u32_w(normal_frame + 0x5C10, 6)
    cp.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
    cp.process_frame_stage4_and_stage5(normal_frame, normal_work)
    assert cp.callbacks == [normal_work]
    assert cp.per_frame[5]["lamp_0x1002"] == 1
    assert cp.read_hook_state()["lamp_filtered"] == 3
    cp.call_thumb(CAPTURE_COMPLETE, r0=normal_work, check_callee_saved=True)
    cp.callbacks.clear()
    assert cp.notifications == []

    # Shutter event + release keep hold until Stage-6 timeshift jobs drain.
    cp.u32_w(SP0, 230000)
    cp.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=2, r3=6, check_callee_saved=True)
    cp.call_thumb(CAPTURE_RELEASE_CALLBACK, r0=sequence_id, check_callee_saved=True)
    assert cp.notifications == []

    cp.drain_stage6()
    assert [cp.mu.mem_read(f + SAVE_SELECTED, 1)[0] for _, f, _ in precap_frames] == [0, 1, 1]
    assert cp.callbacks == [w for _, _, w in precap_frames]
    for _, _, work in precap_frames:
        cp.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)

    assert cp.u32_r(IN_FLIGHT) == 3
    assert cp.u32_r(CAPTURE_CREDITS) == 4
    assert d007_calls == [1]
    assert cp.u32_r(DEFERRED_STATE) == 0
    assert cp.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert cp.read_hook_state()["active_tokens"] == 0
    assert tuple(cp.per_frame[fid]["lamp_0x1002"] for fid in (2, 3, 4, 5)) == (0, 1, 1, 1)

    count_pkts = [
        pkt for pkt in cp.notifications
        if len(pkt) == COUNT_PACKET.size and COUNT_PACKET.unpack(pkt)[1] == COUNT_NOTIFY
    ]
    assert len(count_pkts) == 1
    assert COUNT_PACKET.unpack(count_pkts[0])[4] == 3
    decision_pre = ap_count_decision(app_fw, count_pkts, (3,))
    assert decision_pre == ((3,), 0, (0, 0), [(0x011C, 0)]), f"unexpected AP decision: {decision_pre}"
    decision_post = ap_count_decision(app_fw, count_pkts, (0,), registrations=3)
    assert decision_post == ((3,), 0, (0, 0), [(0x011C, 0)]), f"unexpected AP post decision: {decision_post}"

    # Case B: all-discard cancel -> Stage-6 invokes 0x46A5D8 for all 3 discarded frames.
    cp2 = capture_factory(native_mode=native_mode)
    cp2.reset_timeshift_ctrl(mode=0, limit=50, pool_lim=24)
    cp2.u32_w(ADDR_RAW_POOL + 0x2C, 1)  # Open capture-session reference.
    assert bytes(cp2.mu.mem_read(COUNT_BRANCH, 2)) == b"\x32\xd0"
    d007_calls2 = []
    orig_ac6304_2 = cp2.stubs[0xAC6304]

    def track_d007_2(mu):
        d007_calls2.append(mu.reg_read(A.UC_ARM_REG_R0))
        orig_ac6304_2(mu)

    cp2.stubs[0xAC6304] = track_d007_2
    cp2.u32_w(CAPTURE_MANAGER_MODE, 3)
    cp2.u32_w(IN_FLIGHT, 3)
    cp2.u32_w(0x01986634, native_mode)
    cp2.u32_w(CAPTURE_CREDITS, 4)
    cp2.u32_w(0x01684340, sequence_id)
    cp2.u32_w(SEQUENCE_ID, sequence_id)
    cp2.u32_w(DEFERRED_STATE, 0)
    cp2.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)

    precap2 = []
    for fid, ts in ((2, 100000), (3, 120000), (4, 140000)):
        frame, work = cp2.make_frame(frame_id=fid, kind=2, bbc=0, ts_ticks=ts)
        cp2.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        cp2.u32_w(frame + 0x5C10, 5)
        cp2.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
        cp2.process_frame_stage4_and_stage5(frame, work)
        precap2.append((fid, frame, work))

    assert cp2.callbacks == []
    assert d007_calls2 == []
    assert [cp2.per_frame[fid]["lamp_0x1002"] for fid in (2, 3, 4)] == [0, 0, 0]

    _, control_work2 = cp2.make_frame(frame_id=5, kind=3)
    cp2.stubs[0x468794] = cp2._stub_noop_ret0
    cp2.stubs[0xAED2F0] = cp2._stub_noop_ret0
    cp2.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=4, r2=control_work2, check_callee_saved=True)
    cp2.call_thumb(CAPTURE_RELEASE_CALLBACK, r0=sequence_id, check_callee_saved=True)
    cp2.drain_stage6()
    assert cp2.callbacks == [w for _, _, w in precap2]
    for _, _, work in precap2:
        cp2.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)

    assert cp2.u32_r(IN_FLIGHT) == 0
    assert cp2.u32_r(CAPTURE_CREDITS) == 1
    assert d007_calls2 == [1, 1, 1]
    assert cp2.u32_r(DEFERRED_STATE) == 0
    assert cp2.u32_r(ADDR_RAW_POOL + 0x2C) == 0
    assert cp2.read_hook_state()["active_tokens"] == 0
    assert tuple(cp2.per_frame[fid]["lamp_0x1002"] for fid in (2, 3, 4)) == (0, 0, 0)
    if native_mode == 1:
        assert cp2.notifications == []
        assert cp2.signals == [0x100000, 0x1000]
    else:
        assert len(cp2.notifications) == 1
        assert COUNT_PACKET.unpack(cp2.notifications[0])[1:] == (
            COUNT_NOTIFY, sequence_id, 0xF000, 0,
        )
        cancelled = ap_count_decision(app_fw, cp2.notifications, (0,))
        assert cancelled == ((0,), 0, (0, 0), [(0x011C, 0)]), cancelled
        assert cp2.signals == [0x100000], cp2.signals
    print(f"PASS mode={native_mode} Stage-6 deferred completion and lamp filter: "
          "mixed 3/4 closes 0x011C; cancel returns references and leaves registration clear")


if __name__ == "__main__":
    main()
