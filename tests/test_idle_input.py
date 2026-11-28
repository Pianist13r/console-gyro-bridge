"""Exercise a game polling buttons before, between and after gyro requests."""
from pathlib import Path
import sys

from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from handheld_fixture import fixture


def check(elf):
    f = fixture(elf)
    f.tick(1)  # Populate the initial input page, including empty ring headers.
    writes = []
    # Watch only the conversion state. Buttons must still reach the game.
    motion = f.entry + f.entry_field["motion_"]
    f.cpu.hook_add(UC_HOOK_MEM_WRITE, lambda uc, kind, addr, size, value, ctx: writes.append(addr),
                   begin=motion, end=f.entry + f.entry_field["fusion_"] - 1)

    # A single handheld pad is changing. No other ring needs a full snapshot.
    snapshots = []
    ring = next(addr for name, addr in f.symbols.items() if name.startswith("gyro::mirror_ring("))
    f.cpu.hook_add(UC_HOOK_CODE, lambda uc, pc, size, ctx: snapshots.append(pc), begin=ring, end=ring)
    f.cpu.ctl_flush_tb()
    command_count = len(f.commands)
    for seq in range(2, 12):
        f.tick(seq)
        tail, = f.read(f.fake + f.pad + 16, "Q")
        assert f.read(f.fake + f.pad + 32 + 48 * tail + 8, "Q") == (seq,)
    print("Idle conversion writes:", len(writes), flush=True)
    assert not writes and len(f.commands) == command_count and not f.allocations

    assert len(snapshots) == 10, len(snapshots)

    # A previously empty native motion ring must be forwarded even without a gyro request.
    f.tick(12, native=(1, 0.5))
    assert f.read(f.fake + f.motion + 24, "Q") == (1,)
    f.write(f.real + f.motion + 24, "Q", 0)
    f.tick(13)
    assert f.read(f.fake + f.motion + 24, "Q") == (0,)
    assert not writes and not f.commands

    # Native rejection may start the bridge in the caller before the worker runs.
    assert f.game_command(66, native_result=202)[0] == 0
    assert f.game_command(67)[0] == 0
    f.tick(14)
    assert f.commands[-3:] == [306, 304, 305]

    for turn in (0.25, -0.25):
        assert f.game_command(66)[0] == 0
        for seq in range(12, 25):
            f.tick(seq)
        first = 100 if turn > 0 else 200
        f.tick(25, console=(first, turn))
        f.tick(26, console=(first + 1, turn))
        assert f.game_motion()[1:] == (turn, 1)
        assert f.game_command(67)[0] == 0
        f.tick(27)
        assert f.commands[-1] == 305
        assert f.read(f.fake + f.motion + 24, "Q") == (0,)
        before = list(f.commands)
        writes.clear()
        for seq in range(28, 45):
            f.tick(seq)
        assert not writes and f.commands == before


if __name__ == "__main__":
    check(Path(sys.argv[1]) if len(sys.argv) > 1 else Path("build/console-gyro-bridge.elf"))
