"""Check that every CAPTURE_START sent to the app gets exactly one count.

Arguments match test_playback_completion.py. The app restarts the camera when a
count arrives and no burst waits for one. Frames come from the fixture; the
queue, the CAPTURE_START step, COMPLETE and the count sender are stock code
with the hook blob installed.
"""
import struct

from test_playback_completion import (
    A, ADDR_CTRL, ADDR_RAW_POOL, ADDR_TS_EVENT, CAPTURE_COMPLETE, CAPTURE_CREDITS,
    CAPTURE_MANAGER_MODE, CAPTURE_RELEASE_CALLBACK, CAPTURE_START_NOTIFY,
    CAPTURE_START_NOTIFY_STEP, COUNT_FINISH, COUNT_NOTIFY, COUNT_PACKET, CaptureCompletion,
    DEFERRED_CAPTURE_HOLD, DEFERRED_FRAME_HOLD, DEFERRED_STATE, FRAME_ORDINAL,
    FRAME_SEQUENCE_ID, IN_FLIGHT, RELEASE_RAW_SEQUENCE, SEQUENCE_ID, SP0,
)

FRAME_ERROR = 0x6184        # bits 0-2: cancelled
EXPOSED_FRAMES = 0x0198664C
OPEN_READOUTS = 0x0198AEA8
RAW_U_BASE = 0x01ABD944
START, COUNT = "START", "COUNT"


class Burst(CaptureCompletion):
    def __init__(self):
        super().__init__()
        self.packets = []
        self.reject_start = False
        del self.stubs[CAPTURE_START_NOTIFY_STEP]
        for address in (0xAFACBA, 0xAFBF84, RELEASE_RAW_SEQUENCE, 0x468794, 0xAED2F0):
            self.stubs[address] = self._stub_noop_ret0

    def _record_notification(self, mu):
        packet = bytes(mu.mem_read(mu.reg_read(A.UC_ARM_REG_R0), mu.reg_read(A.UC_ARM_REG_R1)))
        notify, sequence_id = struct.unpack_from("<HI", packet, 2)
        if notify == CAPTURE_START_NOTIFY and self.reject_start:
            self._return_from_stub(mu, 1)
            return
        if notify == CAPTURE_START_NOTIFY:
            self.packets.append((START, sequence_id))
        elif notify == COUNT_NOTIFY:
            self.packets.append((COUNT, sequence_id, COUNT_PACKET.unpack(packet)[4]))
        super()._record_notification(mu)

    def finish_frames(self):
        while self.callbacks:
            self.call_thumb(CAPTURE_COMPLETE, r0=self.callbacks.pop(0), check_callee_saved=True)

    def queue_event(self, number, ticks=0, **registers):
        self.u32_w(SP0, ticks)
        self.call_thumb(ADDR_TS_EVENT, r0=ADDR_CTRL, r1=number, check_callee_saved=True, **registers)
        self.drain_stage6()
        self.finish_frames()

    def open_sequence(self, sequence_id, frames, *, memory_full=False):
        self.reset_timeshift_ctrl(mode=1, limit=5, pool_lim=24)
        for address, value in (
            (ADDR_RAW_POOL + 0x1C, 132), (ADDR_RAW_POOL + 0x20, 60), (ADDR_RAW_POOL + 0x2C, 1),
            (RAW_U_BASE, 0 if memory_full else 72), (CAPTURE_MANAGER_MODE, 3), (0x01986634, 1),
            (IN_FLIGHT, frames), (FRAME_ORDINAL, frames), (EXPOSED_FRAMES, frames),
            (CAPTURE_CREDITS, frames + 1), (0x01684340, sequence_id), (SEQUENCE_ID, sequence_id),
            (DEFERRED_STATE, 0), (OPEN_READOUTS, 2),
        ):
            self.u32_w(address, value)
        self.call_thumb(DEFERRED_CAPTURE_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)

    def half_press(self, sequence_id, full_presses, frames, *, memory_full=False):
        """Feed `frames` before each full press and one cancelled frame at the end."""
        self.packets.clear()
        self.per_frame.clear()
        self.open_sequence(sequence_id, max(full_presses, 1) * frames + 1, memory_full=memory_full)
        next_id, ticks = 2, 100000

        def feed(error=0):
            nonlocal next_id, ticks
            frame, work = self.make_frame(frame_id=next_id, kind=2, ts_ticks=ticks)
            self.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
            self.u32_w(frame + 0x5C10, 100)
            self.u32_w(frame + FRAME_ERROR, error)
            self.call_thumb(DEFERRED_FRAME_HOLD, r0=DEFERRED_STATE, check_callee_saved=True)
            if error:       # a cancelled frame has no COMPLETE in stage 4
                self.process_frame_stage5(frame, work)
            else:
                self.process_frame_stage4_and_stage5(frame, work)
            self.finish_frames()
            next_id, ticks = next_id + 1, ticks + 180

        for _ in range(max(full_presses, 1)):
            for _ in range(frames):
                feed()
            if full_presses:
                self.queue_event(2, ticks, r3=next_id)
                self.queue_event(3)
        feed(error=2)
        _, control = self.make_frame(frame_id=99, kind=3)
        self.queue_event(4, r2=control)
        self.call_thumb(CAPTURE_RELEASE_CALLBACK, r0=sequence_id, check_callee_saved=True)
        self.finish_frames()
        return sum(frame.get("s6_arw_save_490ca0", 0) for frame in self.per_frame.values())


def check_half_presses():
    """The order of the run that restarted a camera, in one CP session."""
    cp = Burst()
    for sequence_id, (name, full_presses, frames, memory_full) in enumerate((
        ("two full presses in one half press", 2, 3, False),
        ("one full press", 1, 3, False),
        ("half press only", 0, 3, False),
        ("one full press with one frame", 1, 1, False),
        ("full press while the RAW pool looks full", 1, 3, True),
    ), start=15):
        saved = cp.half_press(sequence_id, full_presses, frames, memory_full=memory_full)
        expected = [(START, sequence_id), (COUNT, sequence_id, saved)] if saved else []
        assert cp.packets == expected, (name, saved, cp.packets)
        assert bool(saved) == bool(full_presses and not memory_full), (name, saved)
        print(f"PASS {name}: saved={saved}, packets={cp.packets}")


def check_start_step():
    cp = Burst()

    def start(sequence_id, kind=2):
        frame, work = cp.make_frame(frame_id=len(cp.per_frame) + 1, kind=kind)
        cp.u32_w(frame + FRAME_SEQUENCE_ID, sequence_id)
        return cp.call_thumb(CAPTURE_START_NOTIFY_STEP, r0=work, check_callee_saved=True)["r0"]

    def count(sequence_id):
        cp.open_sequence(sequence_id, 1)
        cp.call_thumb(COUNT_FINISH, check_callee_saved=True)

    assert [start(0x80000001) for _ in range(2)] == [0, 0]
    assert cp.packets == [(START, 0x80000001)]
    count(0x80000001)
    assert start(0x80000001) == 0           # the same sequence goes on after its count
    assert cp.packets[1:] == [(COUNT, 0x80000001, 1), (START, 0x80000001)]
    assert start(0x80000002) == 0           # the next sequence starts before the count
    assert cp.packets[3:] == [(START, 0x80000002)]
    print("PASS one start until the count, a new start after it and for a new sequence")

    cp = Burst()
    cp.reject_start = True
    assert start(16) == 2 and cp.packets == []
    cp.reject_start = False
    assert start(16) == 0 and cp.packets == [(START, 16)]
    print("PASS a rejected start is sent again when the step repeats")

    cp = Burst()
    assert [start(17, kind=0) for _ in range(2)] == [0, 0]
    assert cp.packets == [(START, 17), (START, 17)]
    print("PASS normal frames keep the stock start step")


def check_cancelled_frame_count():
    for kind, before, after in ((2, 2, 1), (2, 1, 0), (2, 0, 0), (0, 2, 1), (0, 1, 1), (0, 0, 0)):
        cp = Burst()
        cp.open_sequence(15, 5)
        cp.u32_w(IN_FLIGHT, before)
        frame, work = cp.make_frame(frame_id=2, kind=kind)
        cp.u32_w(frame + FRAME_ERROR, 2)
        cp.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
        assert cp.u32_r(IN_FLIGHT) == after, (kind, before, cp.u32_r(IN_FLIGHT))
    print("PASS a cancelled pre-capture frame takes the count to 0, a normal one keeps the stock floor of 1")

    cp = Burst()
    cp.open_sequence(15, 1)
    frame, work = cp.make_frame(frame_id=2, kind=2)
    cp.u32_w(frame + FRAME_SEQUENCE_ID, 15)
    cp.call_thumb(CAPTURE_START_NOTIFY_STEP, r0=work, check_callee_saved=True)
    cp.u32_w(frame + FRAME_ERROR, 2)
    cp.call_thumb(CAPTURE_COMPLETE, r0=work, check_callee_saved=True)
    assert cp.packets == [(START, 15), (COUNT, 15, 1)], cp.packets
    print("PASS a frame cancelled after its start still gets a count")


if __name__ == "__main__":
    check_cancelled_frame_count()
    check_start_step()
    check_half_presses()
