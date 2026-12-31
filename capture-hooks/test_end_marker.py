"""Check that the end marker of a burst is created before the burst object is cleared.

Arguments match test_playback_completion.py. Releasing the button creates a marker
frame and, once no photo is in progress, clears the burst object. The CP crashes when
the marker comes second. The release, the hold counter, the marker job, the frame pool
and the frame setup are stock code; memory and camera services come from the fixture.
"""
from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs
from unicorn import UC_HOOK_MEM_WRITE_UNMAPPED, UcError

from emu_stage4_pipeline import PATCH_BYTES, STOCK_BIN, STOCK_BYTES
from test_playback_completion import (
    A, CAPTURE_PLAN_COUNT, CAPTURE_RELEASE_CALLBACK, CaptureCompletion, DEFERRED_CAPTURE_HOLD,
    DEFERRED_FRAME_HOLD, DEFERRED_STATE, FRAME_ORDINAL, IN_FLIGHT, RUN_CAPTURE_WORK, SEQUENCE_ID,
    SHARED_CAPTURE_CONTEXT, TIMESHIFT_REC_START, TIMESHIFT_REC_STOP,
)

END_MARKER_SITE = 0xAFDD5C
REGISTER_RELEASE_STEP = 0xAF14BC    # (slot, step): slot 1 runs when the button is released
MARKER_STEP = 0xAFDD3A
DETECTION_END = 0x46AF94            # stores the clearing of the burst object
RELEASE_FRAME_HOLD = 0x46E244
ALLOCATE_FRAME = 0x468294
FRAME_SETUP, FRAME_SETUP_CALLS_END = 0xAEFE08, 0xAF0400
FRAME_NUMBERING, READ_SEQUENCE = 0x46A098, 0xAF1BC6
FRAME_BURST = 0x5AA8
FRAME_EVENTS = 0x6700
RELEASE = (CAPTURE_RELEASE_CALLBACK, 15)


def frame_setup_calls():
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md.skipdata = True
    code = STOCK_BIN[FRAME_SETUP - 0x108000:FRAME_SETUP_CALLS_END - 0x108000]
    return {int(ins.op_str[1:], 16) for ins in md.disasm(code, FRAME_SETUP)
            if ins.mnemonic in ("bl", "blx") and ins.op_str.startswith("#")}


class Release(CaptureCompletion):
    """A held button after three photos. `open_photos` of them are not complete yet."""

    def __init__(self, open_photos, *, patched):
        super().__init__()
        site = PATCH_BYTES if patched else STOCK_BYTES
        self.mu.mem_write(END_MARKER_SITE, site[END_MARKER_SITE])
        # Missing camera data reads as 0. The page of 0x5A40 stays unmapped, as on the camera.
        self.mu.mem_map(0, 0x5000)
        self.fault = None
        self.pool = []
        services = self.alloc(0x8000)
        for address in frame_setup_calls() - {FRAME_NUMBERING, READ_SEQUENCE}:
            self.stubs[address] = self._stub_ret_const(services)
        for address in (0xB287B4, 0x5DD46C, 0x85B968, 0x46B520, 0x85B9BC, 0xB047E4):
            self.stubs[address] = self._stub_noop_ret0
        self.stubs[0x612934] = self._clear_bytes
        self.stubs[0xAF2D2E] = lambda mu: self._return_from_stub(mu, self.pool.pop(0))
        self.stubs[0x4630EC] = self._stub_ret_const(self.alloc(0x40))
        self.stubs[0x477B9C] = self._supply_work_descriptor
        self.mu.hook_add(UC_HOOK_MEM_WRITE_UNMAPPED, self._record_fault)

        _, last_work = self.prepare_capture((100000,))[0]
        self.u32_w(0x01986078, 1)       # Pre-Capture is on: the frame setup writes to the burst
        self.u32_w(CAPTURE_PLAN_COUNT, 0)
        self.burst = self.create_first_frame()
        self.u32_w(FRAME_ORDINAL, 3)
        self.u32_w(IN_FLIGHT, open_photos + 1)
        self.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE)
        for _ in range(open_photos):
            self.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE)
        self.call_thumb(REGISTER_RELEASE_STEP, r0=1, r1=MARKER_STEP | 1)
        self.call_thumb(DETECTION_END, r0=last_work)
        assert self.u32_r(SHARED_CAPTURE_CONTEXT) == self.burst
        self.marker = self.alloc(0x6800, align=64)
        self.pool = [self.marker]
        self.posted_tasks.clear()

    def _supply_work_descriptor(self, mu):
        mu.mem_write(mu.reg_read(A.UC_ARM_REG_R0), bytes(20))
        self._return_from_stub(mu)

    def _record_fault(self, mu, _access, address, _size, _value, _user_data):
        self.fault = (mu.reg_read(A.UC_ARM_REG_PC), address)
        return False

    def create_first_frame(self):
        frame, burst = self.alloc(0x6800, align=64), self.alloc(0x6000, align=64)
        self.pool = [frame, burst]
        self.u32_w(FRAME_ORDINAL, 0)
        create, destroy = self.alloc(20), self.alloc(20)
        for descriptor, invoke, target in ((create, 0xAF1789, FRAME_SETUP | 1),
                                           (destroy, 0xAF1783, 0x468795)):
            self.u32_w(descriptor, invoke)
            self.u32_w(descriptor + 8, target)
        self.call_thumb(ALLOCATE_FRAME, r0=create, r1=destroy)
        assert self.u32_r(SHARED_CAPTURE_CONTEXT) == self.u32_r(frame + FRAME_BURST) == burst
        return burst

    def run(self, jobs):
        """Run the jobs of the capture task in order, with the jobs that they queue."""
        jobs = list(jobs)
        while jobs:
            job, argument = jobs.pop(0)
            self.posted_tasks.clear()
            self.call_thumb(job, r0=argument, check_callee_saved=True)
            jobs += [task for task in self.posted_tasks if task[0] != RUN_CAPTURE_WORK]


PHOTO_DONE = (RELEASE_FRAME_HOLD, DEFERRED_STATE)
CASES = (
    ("no photo in progress", 0, [RELEASE]),
    ("one photo in progress", 1, [RELEASE]),
    ("the last photo completes right after the release", 1, [RELEASE, PHOTO_DONE]),
    ("two photos complete right after the release", 2, [RELEASE, PHOTO_DONE, PHOTO_DONE]),
)


def check_marker_has_its_burst():
    for name, open_photos, jobs in CASES:
        cp = Release(open_photos, patched=True)
        cp.call_thumb(TIMESHIFT_REC_START, r0=15, r1=100000)
        cp.call_thumb(TIMESHIFT_REC_STOP, r0=15)
        cp.run(jobs)
        assert cp.u32_r(cp.marker + 0x210) == 3 and cp.u32_r(cp.marker + 0x66F0) == 3, name
        assert cp.u32_r(cp.marker + FRAME_BURST) == cp.burst, name
        assert cp.u32_r(cp.marker + FRAME_EVENTS + 8) == 2, name     # it still stops the recording
        assert cp.u32_r(IN_FLIGHT) == open_photos + 1, name
        open_after = open_photos - jobs.count(PHOTO_DONE)
        assert cp.u32_r(DEFERRED_STATE) >> 16 == open_after, name
        assert cp.u32_r(SHARED_CAPTURE_CONTEXT) == (cp.burst if open_after else 0), name
        print(f"PASS {name}: the marker has its burst")


def check_stock_order_crashes():
    """The stock order gives the crash report of the camera: pc 0xAF01A4, address 0x5A40."""
    for name, open_photos, jobs in CASES:
        cp = Release(open_photos, patched=False)
        try:
            cp.run(jobs)
        except UcError:
            pass
        expected = (0xAF01A4, 0x5A40) if open_photos == jobs.count(PHOTO_DONE) else None
        assert cp.fault == expected, (name, cp.fault)
    print("PASS the stock order crashes exactly when no photo is in progress any more")


if __name__ == "__main__":
    check_marker_has_its_burst()
    check_stock_order_crashes()
