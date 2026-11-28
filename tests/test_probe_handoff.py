"""Replay the third-game BOTW probe against the real ARM64 module and a physical producer.

Run from the module root. An optional argument selects the ELF (including a failing 0.6.7).
"""
import argparse
import struct
from pathlib import Path

from handheld_fixture import BOTW, construct_game_resource, fixture


MARIO = 0x0100FD8022DAA000
GAME_SESSION, BRIDGE_SESSION = 77, 506


class Sensor:
    """A HID registration, its target ARM pages, and outstanding kernel references."""

    def __init__(self, f):
        self.f = f
        self.page = None
        self.handles = ()
        self.started = False
        self.return_later = {}
        self.orphans = []
        self.number = 0
        self.refuse_game_open = False
        # Game-owned memory is deliberately separate from ALL bridge slots.
        self.game_page = f.heap + 0x100000
        for session in (GAME_SESSION, BRIDGE_SESSION):
            f.service_endpoints[session] = self.on_request

    def on_request(self, packet, cmd):
        if cmd not in (304, 305, 306, 307):
            return False
        f = self.f
        session = f.cpu.reg_read(f.reg.UC_ARM64_REG_X0)
        pos = packet.index(b"SFCI")
        assert struct.unpack_from("<Q", packet, 12)[0] == 0xfffe000000000000 | f.game_pid
        assert struct.unpack_from("<Q", packet, pos + 16)[0] == f.game_aruid
        if cmd == 306:
            handles = struct.unpack_from("<II", packet, 20)
            if session == GAME_SESSION and self.refuse_game_open:
                # The real HID reply is a failure; the current registration is unaffected.
                f.failing_sensor_command = 306
                return False
            if self.page is not None and self.page != self.game_page:
                # 0.6.7: replacement arrived before the former module registration's
                # genuine 307. Its borrowed pages remain R/None past the game's exit.
                f.delayed_close.add(self.page)
                self.orphans.append(self.page)
            if session == GAME_SESSION:
                assert handles == (1001, 1002)
                self.page = self.game_page
            else:
                (first, a), (second, b) = [f.handle_parts[h] for h in handles]
                assert first == second and (a, b) == (0, 1)
                assert not any(h in f.kernel_closes for h in handles), "closed transfer object re-registered"
                self.page = first
            self.handles = handles
            self.started = False
            self.number = 0
        elif cmd == 304:
            assert self.page is not None, "HID start without a registered destination"
            self.started = True
        elif cmd == 305:
            self.started = False
        elif cmd == 307:
            if self.page is not None and self.page != self.game_page:
                # Finalize and local close can precede restoration of writable
                # permissions. The producer no longer writes this generation.
                self.return_later[self.page] = (f.time_ns + 1_400_000_000, self.handles)
                f.delayed_close.add(self.page)
            self.page = None
            self.handles = ()
            self.started = False
        return False  # allow the existing genuine result/IPC-recording stub to reply

    def tick(self, when, rates=None):
        f = self.f
        assert when >= f.time_ns + 5_000_000
        f.time_ns = when - 5_000_000
        for page, (ready, handles) in list(self.return_later.items()):
            if when >= ready and all(handle in f.kernel_closes for handle in handles):
                f.release_delayed(page)
                del self.return_later[page]
        if self.started and rates is not None:
            self.number += 1
            raw = (0, 0, -1, *rates, 0, 0, 0, 1)
            record = struct.pack("<QQQ10f", self.number * 5_000_000, self.number, 0, *raw)
            f.sample(self.page, self.number, 80, record, 16)
        f.tick(when // 5_000_000)  # no synthetic writes to the last locally allocated slot

    def visible(self):
        f = self.f
        tail, count = f.read(f.fake + f.motion + 16, "QQ")
        if not count:
            return None
        sequence, _, connected = f.game_motion()
        rates = f.read(f.fake + f.motion + 32 + 104 * tail + 36, "fff")
        return sequence, connected, rates

    def turns(self, when, scale):
        last = self.visible()
        sequence = last[0] if last else 0
        for i, sign in enumerate((1, -1)):
            rates = (sign * scale, -sign * 2 * scale, sign * 3 * scale)
            self.tick(when + i * 5_000_000, rates)
            seen = self.visible()
            if not seen or seen[0] <= sequence or not seen[1] or seen[2] != rates:
                return False
            sequence = seen[0]
        return True


def replay(elf):
    f = fixture(elf)
    hid = Sensor(f)
    # shmemClose during retirement unmaps the per-process mapping. The next real
    # constructor receives a fresh, empty native view at this emulator address.
    f.hook_at(f.symbols["svcUnmapSharedMemory"], lambda: f.return_value())
    for index, program in enumerate((BOTW, MARIO, BOTW, MARIO, BOTW, MARIO, BOTW)):
        pid = 137 + index
        f.game_pid = f.game_aruid = pid
        f.write(f.session + f.client["info"] + f.layout["SysconMitmProcessInfo"]["process_id"],
                "QQ", pid, program)
        f.cpu.mem_write(f.real, bytes(0x40000))
        construct_game_resource(f, program)
        start = f.time_ns
        assert not hid.visible(), "new game received an old turn before starting motion"
        assert f.game_command(66)[0] == 0
        hid.tick(start + 75_000_000)
        scale = (index + 1) / 32
        assert hid.turns(start + 2_004_000_000, scale), (pid, "no initial motion")
        if program == BOTW:
            hid.tick(start + 5_151_000_000)
            assert f.game_command(306, pre_commands=None)[0] == 0
            assert hid.page == hid.game_page
            hid.tick(start + 6_186_000_000)
            assert f.game_command(305, internal_commands=(307,))[0] == 0
            assert hid.page is None
            results = []
            for ms in (12_002, 45_004, 67_243):
                marker = start + ms * 1_000_000
                # The sampling thread keeps checking during a genuinely delayed kernel release.
                while f.time_ns + 1_010_000_000 < marker - 10_000_000:
                    hid.tick(f.time_ns + 1_010_000_000)
                hid.tick(marker - 5_000_000)
                results.append(hid.turns(marker, scale + 0.25))
            assert all(results), (f"PID {pid} BOTW returned proxy+cmd66 and completed game probe307; "
                                  f"fresh opposite XYZ at 12s/45s/67s={results}, "
                                  f"orphaned registrations={len(hid.orphans)}, last view={hid.visible()}")
            # A genuine game306 can also fail after the bridge has released its registration.
            if index == 2:
                hid.refuse_game_open = True
                assert f.game_command(306, pre_commands=None)[0] == 202
                hid.refuse_game_open = False
                f.failing_sensor_command = None
                for _ in range(3):
                    hid.tick(f.time_ns + 1_010_000_000)
                assert hid.turns(f.time_ns + 5_000_000, scale + 0.5), "failed game open lost fallback"
        retire = next(name for name in f.symbols if name.startswith("HidSharedMemoryEntry::Retire()"))
        f.call(retire, f.entry)
        f.time_ns += 2_000_000_000
    assert not hid.orphans, "a live module registration was replaced before it was finalized"
    print("PASS: seven games; physical pages, finite return latency, rejected probe and fresh opposite XYZ")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", nargs="?", type=Path, default=Path("build/console-gyro-bridge.elf"))
    replay(parser.parse_args().elf)

