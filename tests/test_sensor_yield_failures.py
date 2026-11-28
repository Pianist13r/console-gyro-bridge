"""Exercise failure and pause edges in the production ARM64 HID dispatch."""
import argparse
import struct
from pathlib import Path

from handheld_fixture import fixture


def running_bridge(elf):
    f = fixture(elf)
    f.tick(1)
    assert f.game_command(66)[0] == 0
    for n in range(2, 16):
        f.tick(n)
    f.tick(16, console=(1, 0.25))
    assert f.command_sessions == [(306, 10), (304, 10)]
    assert f.game_motion()[1:] == (0.25, 1)
    return f


def failed_module_finalize(elf):
    f = running_bridge(elf)
    pages = f.active_transfer
    handles = f.registrations[-1][0]
    permissions = list(f.permissions[pages])
    f.failing_sensor_command = 307
    assert f.game_command(306, pre_commands=(305, 307))[0] == 0
    f.failing_sensor_command = None
    assert f.game_command(305)[0] == 0
    assert f.command_sessions[-4:] == [(305, 10), (307, 10), (306, 77), (305, 77)]
    retire = next(name for name in f.symbols if name.startswith("HidSharedMemoryEntry::Retire()"))
    before_retire = list(f.command_sessions)
    f.call(retire, f.entry)
    assert f.command_sessions == before_retire
    assert set(handles).isdisjoint(f.kernel_closes), "failed-finalize handles closed on retirement"
    assert f.permissions[pages] == permissions, "failed-finalize backing became writable"
    f.reset_entry(11)
    f.time_ns += 2_000_000_000
    f.tick(17)
    assert f.game_command(66, native_result=202)[0] == 202
    assert f.command_sessions == before_retire


def rejected_replacement(elf, domain, transport_failure):
    f = running_bridge(elf)
    if domain:
        f.write(f.session + f.client["forward"] + f.layout["Service"]["object_id"], "I", 1)
    assert f.game_command(306, domain, pre_commands=(305, 307))[0] == 0
    assert f.game_command(305, domain, internal_commands=(307,))[0] == 0
    f.tick(20)
    f.tick(21, console=(1, -0.25))
    assert f.game_motion()[1:] == (-0.25, 1)

    wire = []
    def reject_game(packet, cmd):
        if cmd != 306:
            return False
        pos = packet.index(b"SFCI")
        assert struct.unpack_from("<Q", packet, 12)[0] == 0xfffe000000000000 | f.game_pid
        assert struct.unpack_from("<II", packet, 20) == (1001, 1002)
        assert struct.unpack_from("<QQQ", packet, pos + 16) == (f.game_aruid, 0x1000, 0x7f000)
        assert (pos >= 48) == domain
        if domain:
            assert struct.unpack_from("<I", packet, pos - 12)[0] == 1
        wire.append(cmd)
        if not transport_failure:
            return False  # the native endpoint will return a genuine CMIF error
        f.commands.append(cmd)
        f.command_sessions.append((cmd, 77))
        f.return_value(0xf601)  # transport failure leaves TLS without a reply
        return True

    f.service_endpoints[77] = reject_game
    f.failing_sensor_command = 306
    handles_before = [f.kernel_closes.count(h) for h in (1001, 1002)]
    assert f.game_command(306, domain, pre_commands=(305, 307))[0] == (0xf601 if transport_failure else 202)
    assert f.command_sessions[-3:] == [(305, 10), (307, 10), (306, 77)]
    assert wire == [306]
    assert [f.kernel_closes.count(h) for h in (1001, 1002)] == [n + 1 for n in handles_before]
    f.failing_sensor_command = None
    assert f.game_command(307, domain, forwarded=False)[0] == 0  # before the worker reopens
    f.tick(22)
    f.tick(23, console=(1, 0.375))
    assert f.command_sessions[-2:] == [(306, 10), (304, 10)]
    assert f.game_command(307, domain, forwarded=False)[0] == 0  # after the new registration
    f.tick(24, console=(2, -0.375))
    assert f.game_motion()[1:] == (-0.375, 1)


def stopped_or_partial(elf):
    for paused in (False, True):
        f = running_bridge(elf)
        assert f.game_command(67)[0] == 0
        if paused:
            f.tick(17)
        before = len(f.command_sessions)
        pre = (307,) if paused else (305, 307)
        assert f.game_command(306, pre_commands=pre)[0] == 0
        assert f.game_command(305)[0] == 0  # no BOTW probe finalization after an explicit stop
        f.time_ns += 2_000_000_000
        f.tick(18)
        assert f.command_sessions[before:] == [(cmd, 10) for cmd in pre] + [(306, 77), (305, 77)]

    f = fixture(elf)
    f.tick(1)
    f.failing_tmem_part = 1
    assert f.game_command(66, native_result=202)[0] == 202 and not f.commands
    partial_handle, = f.handle_parts
    assert f.game_command(306)[0] == 0
    assert f.game_command(305)[0] == 0
    assert f.command_sessions == [(306, 77), (305, 77)]
    assert f.kernel_closes.count(partial_handle) == 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", nargs="?", type=Path, default=Path("build/console-gyro-bridge.elf"))
    elf = parser.parse_args().elf
    failed_module_finalize(elf)
    for is_domain in (False, True):
        for no_reply in (False, True):
            rejected_replacement(elf, is_domain, no_reply)
    stopped_or_partial(elf)
    print("PASS: failed finalize stays pinned, rejected plain/domain replacements preserve errors "
          "and late-finalize protection, paused/partial transfers yield once")
