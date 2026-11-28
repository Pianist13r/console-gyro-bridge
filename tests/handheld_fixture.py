"""Shared ARM64 HID fixture and native resource-construction endpoints."""
import ast
from pathlib import Path
from types import ModuleType

BOTW = 0x01007EF00011E000


def fixture(elf):
    path = Path("tests/test_handheld_elf.py")
    source = path.read_text(encoding="utf-8")
    end = next(node.end_lineno for node in ast.parse(source).body
               if isinstance(node, ast.FunctionDef) and node.name == "game_motion")
    setup = "\n".join(source.splitlines()[:end])
    setup = setup.replace('Path("build/console-gyro-bridge.elf")', f"Path({str(elf)!r})")
    f = ModuleType("handheld_fixture")
    exec(compile(setup, str(path), "exec"), f.__dict__)
    return f


def construct_game_resource(f, program=BOTW):
    # Genuine endpoints for Clone(root), Clone(resource), and GetSharedMemoryHandle.
    first_resource = 503 not in f.service_endpoints
    endpoints = {(503, 2): (32, 506), (505, 2): (32, 507), (507, 0): (2, 508)}

    def native_resource(packet, command):
        handle = f.cpu.reg_read(f.reg.UC_ARM64_REG_X0)
        kind, result = endpoints[handle, command]
        f.cpu.mem_write(f.tls, bytes(256))
        f.write(f.tls, "IIIIIIII", 0, 0x80000008, kind, result, 0x4f434653, 0, 0, 0)
        f.return_value()
        return True

    for handle in (503, 505, 507):
        f.service_endpoints[handle] = native_resource
    service = f.layout["Service"]["session"]
    resource = f.heap + 0x282000
    f.write(resource + service, "I", 505)
    f.write(f.symbols["(anonymous namespace)::sensor_root"] + service, "I", 503)

    def map_hid():
        address = f.cpu.reg_read(f.reg.UC_ARM64_REG_X0)
        assert f.read(address + f.layout["SharedMemory"]["handle"], "I") == (508,)
        f.write(address + f.mapped, "Q", f.real)
        f.return_value()

    if first_resource:
        f.hook_at(f.symbols["shmemMap"], map_hid)
    ctor = next(name for name in f.symbols if name.startswith("HidSharedMemoryEntry::HidSharedMemoryEntry("))
    f.call(ctor, f.entry, resource, f.game_aruid, f.game_pid, program)
