"""Check six long-running game sensor states against the game view and genuine IPC."""
import argparse
from pathlib import Path

from handheld_fixture import construct_game_resource, fixture

RATES = (0.25, -0.375, 0.5)


def run_case(elf, mode):
    f = fixture(elf)
    prior_wire = []
    if mode == "slots-busy":
        # Both real transfer slots have completed 305/307 and closed their
        # local handles, but the emulated kernel still denies write permission.
        for session in (51, 52):
            f.reset_entry(session)
            f.call("HidSharedMemoryEntry::StartSensor()", f.entry)
            f.delayed_close.add(f.active_transfer)
            f.stop_sensor()
            prior_wire.extend((cmd, session) for cmd in (306, 304, 305, 307))
        assert f.command_sessions == prior_wire and len(f.delayed_close) == 2
    construct_game_resource(f)
    origin = f.time_ns
    f.tick(1)
    if mode == "direct-game":
        assert f.game_command(306)[0] == 0 and f.game_command(304)[0] == 0
    if mode != "no-request":
        assert f.game_command(66)[0] == 0
    for tick in range(2, 16):
        f.tick(tick)
    if mode == "paused-transfer":
        assert f.game_command(67)[0] == 0
        f.tick(16)
        assert f.command_sessions[-1] == (305, 506)
        assert f.game_command(306, pre_commands=(307,))[0] == 0
        assert f.game_command(304)[0] == 0 and f.game_command(66)[0] == 0
    if mode == "probe-failed":
        # The game displaced a started bridge, then stopped before direct use.
        # Genuine game305 succeeds while the extra game-session 307 returns HID RC 202.
        assert f.game_command(306, pre_commands=(305, 307))[0] == 0
        f.failing_sensor_command = 307
        assert f.game_command(305, internal_commands=(307,))[0] == 0
        f.failing_sensor_command = None
    count = 0
    for seconds in (2, 12, 45):
        # Feed fresh turns after long intervals in the same game.
        f.time_ns = origin + seconds * 1_000_000_000 - 20_000_000
        for tick in range(3):
            record = None
            if mode == "fallback":
                count += 1
                record = (5_000_000 * count, count, (0, 0, -1, *RATES, 0, 0, 0, 1))
            f.tick(tick + 20, record=record)
        f.tick(23)
        if mode == "fallback":
            seq, _, connected = f.game_motion()
            tail, = f.read(f.fake + f.motion + 16, "Q")
            assert connected and seq == count
            assert f.read(f.fake + f.motion + 32 + 104 * tail + 36, "fff") == RATES
        else:
            assert f.read(f.fake + f.motion + 24, "Q") == (0,)
        for tick in range(8):
            f.tick(tick + 24)
    f.time_ns = origin + 90_000_000_000
    f.tick(40)
    bridge_start = [(306, 506), (304, 506)]
    handover = [(305, 506), (307, 506)]
    paused_handover = [(307, 506)]
    expected = {"no-request": [], "slots-busy": [], "direct-game": [(306, 77), (304, 77)],
                "fallback": bridge_start,
                "paused-transfer": bridge_start + [(305, 506)] + paused_handover + [(306, 77), (304, 77)],
                "probe-failed": bridge_start + handover + [(306, 77), (305, 77), (307, 77)]}[mode]
    assert f.command_sessions == prior_wire + expected, (mode, f.command_sessions)
    assert f.game_replies == {"no-request": [], "paused-transfer": [66, 67, 66]}.get(mode, [66])
    return list(f.command_sessions), list(f.game_replies)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", nargs="?", type=Path, default=Path("build/console-gyro-bridge.elf"))
    args = parser.parse_args()
    for case in ("no-request", "direct-game", "fallback", "slots-busy", "probe-failed", "paused-transfer"):
        print(f"PASS {case}: genuine IPC and game motion {run_case(args.elf, case)}")
