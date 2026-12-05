"""Replay the candidate CP with the original timestamp pruning and queue.

Arguments match emu_stage4_pipeline.py. Simulated timestamps exercise the
cache independently from the AP's rate estimate.
"""
from emu_stage4_pipeline import ADDR_CTRL, ADDR_RAW_POOL, A6700CpSim


def replay(interval_ticks, expected_ids, raw_format, cap, reserve):
    cp = A6700CpSim(with_uipc_base=True)
    cp.deploy_hooks_via_uipc_v4()
    cp.reset_timeshift_ctrl(mode=0, limit=50, pool_lim=24)
    cp.init_hook_state(flags=0xF, headroom=(cap << 16) | reserve)
    for frame_id in range(1, 13):
        frame, item = cp.make_frame(frame_id, ts_ticks=100000 + interval_ticks * frame_id,
                                    raw_fmt=raw_format)
        cp.process_frame_stage4_and_stage5(frame, item)
        assert cp.u32_r(ADDR_CTRL + 0x0C) <= cap
        used = cp.u32_r(ADDR_RAW_POOL + 0x1C) - cp.u32_r(ADDR_RAW_POOL + 0x20)
        assert used <= 24 - reserve
    cp.dequeue_all(discard=0)
    saved = [frame_id for frame_id in cp.per_frame if cp.per_frame[frame_id].get("s6_arw_save_490ca0")]
    assert saved == expected_ids, saved
    assert cp.read_hook_state()["active_tokens"] == 0
    print(f"PASS 0.5s interval={interval_ticks} ticks, cap={cap}, reserved={reserve}, saved={saved}")


if __name__ == "__main__":
    replay(20000, [9, 10, 11, 12], raw_format=0x5056E, cap=4, reserve=8)
    replay(40000, [10, 11, 12], raw_format=0x5056E, cap=4, reserve=8)
    replay(18018, [7, 8, 9, 10, 11, 12], raw_format=0x50505, cap=9, reserve=6)
