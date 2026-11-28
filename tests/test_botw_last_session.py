"""Run from the source root. Optional first argument selects a saved ELF."""
import ast
import itertools
import os
import subprocess
import sys
from pathlib import Path

if "GYRO_RESOURCE_FIRST" not in os.environ and "GYRO_LATE_GAME_FINALIZE" not in os.environ:
    for order, late in itertools.product(("0", "1"), ("none", "before", "after")):
        case_env = dict(os.environ, GYRO_RESOURCE_FIRST=order, GYRO_LATE_GAME_FINALIZE=late)
        subprocess.run([sys.executable, __file__, *sys.argv[1:]], env=case_env, check=True)
    sys.exit(0)

late_finalize = os.environ.get("GYRO_LATE_GAME_FINALIZE", "none")
assert late_finalize in ("none", "before", "after")
test_path = Path("tests/test_handheld_elf.py")
source = test_path.read_text(encoding="utf-8")
last_definition = next(node.end_lineno for node in ast.parse(source).body
                       if isinstance(node, ast.FunctionDef) and node.name == "game_motion")
fixture = "\n".join(source.splitlines()[:last_definition]) + "\n"
if len(sys.argv) > 1:
    fixture = fixture.replace('Path("build/console-gyro-bridge.elf")',
                              'Path(' + repr(sys.argv[1]) + ')')
exec(compile(fixture, str(test_path), "exec"))

def x(index):
    return cpu.reg_read(reg.UC_ARM64_REG_X0 + index)

pid, aruid, program = game_pid, game_aruid, 0x01007EF00011E000
next_pid, next_aruid = 145, 987
manager_layout = layout["HidSharedMemoryManager"]
owner_layout = layout["ViewOwner<HidSharedMemoryEntry>"]
write(owner + owner_layout["pid_"], "Q", pid)
write(owner + owner_layout["aruid_"], "Q", aruid)
write(manager + manager_layout["running_"], "B", 1)

# Exercise the real BOTW game306/305 -> fresh bridge306/304 arbitration first.
tick(1)
assert game_command(66)[0] == 0
for index in range(13):
    tick(index + 2)
tick(17, console=(1, 0.25))
handover_start = len(commands)
assert game_command(306, pre_commands=(305, 307))[0] == 0
assert game_command(305, internal_commands=(307,))[0] == 0
if late_finalize == "before":
    # The bridge already finalized the probe on the game's HID session.
    assert game_command(307, forwarded=False)[0] == 0
tick(18)
tick(19, console=(1, -0.25))
assert commands[handover_start:] == [305, 307, 306, 305, 307, 306, 304]
assert game_motion()[1:] == (-0.25, 1)
if late_finalize != "none":
    # A delayed or repeated game finalize, stop or start targets the old lease.
    # No ownership-changing request may reach the bridge's live generation.
    before_finalize = len(commands)
    for command in (307, 307, 305, 304):
        assert game_command(command, forwarded=False)[0] == 0
    tick(20, console=(2, 0.25))
    assert len(commands) == before_finalize and game_motion()[1:] == (0.25, 1)
old_commands = len(commands)

# Populate the real server table as a plain client does: one acknowledged HID root
# and one tracked IAppletResource session for the same owner.
slots, handles = heap + 0x280000, heap + 0x270000
write(server + layout["Server"]["m_sessions"], "QQQ",
      slots, slots + 2 * client["size"], slots + 4 * client["size"])
write(server + layout["Server"]["m_handles"], "QQQ", handles, handles + 16, handles + 32)
write(handles, "IIII", 101, 102, 301, 302)
for index in (0, 1):
    session = slots + index * client["size"]
    write(session + client["info"] + layout["SysconMitmProcessInfo"]["process_id"],
          "QQ", pid, program)
    write(session + client["handle"], "I", 301 + index)
    write(session + client["forward"] + layout["Service"]["session"], "I", 399 + index)
    write(session + client["forward"] + layout["Service"]["own_handle"], "I", 1)
    write(session + client["accepted_root"], "B", int(index == 0))
    write(session + state["kind"], "I", index)
    if index:
        write(session + state["entry"], "QQ", entry, 0)

presence_calls = []
def list_processes():
    write(x(0), "i", 62)
    for index in range(62):
        write(x(1) + 8 * index, "Q", pid if index == 0 else 1000 + index)
    presence_calls.append(pid)
    return_value()
hook_at(symbols["svcGetProcessList"], list_processes)

close = next(name for name in symbols if "::Server::CloseSessionAt(" in name)
close_with_server = lambda index=2: call(close, index)  # constprop: server is the singleton
def owner_ptr():
    return read(owner + owner_layout["view_"], "Q")[0]
def was_retired():
    return read(entry + entry_field["retired_"], "B")[0]

reverse = os.environ.get("GYRO_RESOURCE_FIRST") == "1"
close_with_server(3 if reverse else 2)
first_close = 400 if reverse else 399
assert owner_ptr() == entry and not was_retired() and native_closes[-1:] == [first_close]
# A different incoming PID cannot retire a resource whose process is still present.
prepare = next(name for name in symbols if "::PrepareResource(" in name)
count_before = len(presence_calls)
call(prepare, manager, next_aruid, next_pid)
assert len(presence_calls) == count_before + 1 and owner_ptr() == entry and not was_retired()
assert commands[old_commands:] == []
native_before_last = list(native_closes)
kernel_before_last = len(kernel_closes)
close_with_server()
last_forward = 399 if reverse else 400
last_client = 301 if reverse else 302
# BOTW teardown can make native HID's synchronous CMIF Close wait forever. Once the
# reclaimed owner is retired, close the forwarding endpoint at the kernel boundary.
assert native_closes == native_before_last
assert kernel_closes[kernel_before_last:][-2:] == [last_forward, last_client], kernel_closes[kernel_before_last:]
print("after root + resource close: retired=", was_retired(), "owner=", owner_ptr(),
      "teardown IPC=", commands[old_commands:], "native closes=", native_closes,
      "kernel closes=", kernel_closes[kernel_before_last:])

assert was_retired() and owner_ptr() == 0 and commands[old_commands:] == [305, 307]

# Start another application's plain HID root in the same server. Only the OS
# endpoints, shared-memory mapping and heap allocation are simulated. The resource
# constructor, both proxy requests, ownership and motion publication run in the ELF.
game_pid, game_aruid = next_pid, next_aruid
session = slots
cpu.mem_write(session, bytes(client["size"]))
write(session + client["info"] + layout["SysconMitmProcessInfo"]["process_id"],
      "QQ", game_pid, 0x0100000000012345)
write(session + client["handle"], "I", 501)
write(session + client["forward"] + layout["Service"]["session"], "I", 502)
write(session + client["accepted_root"], "B", 1)
write(server + layout["Server"]["m_sessions"] + 8, "Q", slots + client["size"])
write(server + layout["Server"]["m_handles"] + 8, "Q", handles + 12)
write(handles + 8, "I", 501)
write(symbols["(anonymous namespace)::sensor_root"] + layout["Service"]["session"], "I", 503)
write(symbols["(anonymous namespace)::fake"] + layout["SharedMemory"]["handle"], "I", 504)

heap_objects = []
def allocate_object():
    assert x(0) <= 0x1000
    address = heap + 0x300000 + len(heap_objects) * 0x1000
    heap_objects.append(address)
    return_value(address)
hook_at(symbols["operator new(unsigned long)"], allocate_object)

# Model genuine CreateAppletResource, both independent clones and GetSharedMemoryHandle.
native_requests = []
def resource_reply(packet, command):
    handle = x(0)
    if handle == 502 and command != 0:
        return False
    native_requests.append((handle, command))
    if handle == 502:
        assert struct.unpack_from("<Q", packet, 12)[0] == 0xfffe000000000000 | game_pid
        assert struct.unpack_from("<Q", packet, packet.index(b"SFCI") + 16)[0] == game_aruid
    kind, returned = {(502, 0): (32, 505), (503, 2): (32, 506),
                      (505, 2): (32, 507), (507, 0): (2, 508)}[handle, command]
    cpu.mem_write(tls, bytes(256))
    write(tls, "IIIIIIII", 0, 0x80000008, kind, returned, 0x4f434653, 0, 0, 0)
    return_value()
    return True
for endpoint in (502, 503, 505, 507):
    service_endpoints[endpoint] = resource_reply

def map_game_hid():
    assert read(x(0) + layout["SharedMemory"]["handle"], "I")[0] == 508
    write(x(0) + mapped, "Q", real)
    return_value()
def create_proxy_session():
    write(x(0), "I", 509)
    write(x(1), "I", 510)
    return_value()
hook_at(symbols["shmemMap"], map_game_hid)
hook_at(symbols["svcCreateSession"], create_proxy_session)

def resource_request(index, create):
    packet = server + layout["Server"]["m_request"]
    cpu.mem_write(packet, bytes(256))
    if create:
        write(packet, "IIIQ", 4, 0x8000000a, 1, game_pid)
        write(packet + 32, "IIIIQ", 0x49434653, 0, 0, 0, game_aruid)
    else:
        write(packet, "II", 4, 8)
        write(packet + 16, "IIII", 0x49434653, 0, 0, 0)
    assert call(dispatch, index) == 1
    assert read(game_reply + 16, "IIII") == (0x4f434653, 0, 0, 0)
    return read(game_reply + 8, "II")

# The new game's native memory starts with no motion samples. No trace of Zelda's
# last turn may leak through the returned view while waiting for fresh input.
cpu.mem_write(real, bytes(0x40000))
assert resource_request(2, True) == (32, 510)
assert native_requests == [(502, 0), (503, 2), (505, 2), (507, 0)]
assert resource_request(3, False) == (2, 504)
entry = owner_ptr()
assert entry and read(entry + entry_field["pid_"], "Q") == (game_pid,)
assert read(fake + motion + 24, "Q") == (0,)
assert game_command(66)[0] == 0
for index in range(13):
    tick(index + 1)
assert commands[old_commands:] == [305, 307, 306, 304]
assert registrations[-1][0] != registrations[-2][0]
tick(14, console=(1, 0.375))
first_seq, speed, connected = game_motion()
assert (speed, connected) == (0.375, 1)
tick(15, console=(2, -0.25))
assert game_motion() == (first_seq + 1, -0.25, 1)
sensor_commands = list(commands)
for timestamp, number in ((100_000_000, 1), (1, 40)):
    # HOME/sleep can interrupt samples without issuing a new start command.
    time_ns += 100_000_000
    raw = (0, 0, -1, 0.125, 0, 0, 0, 0, 0, 1)
    tick(16, record=(timestamp, number, raw))
    assert game_motion()[2] == 0
    tick(17, record=(timestamp, number, raw))
    assert game_motion()[2] == 0
    tick(18, record=(timestamp + 5_000_000, number + 1, raw))
    assert game_motion()[1:] == (0.125, 1)
assert commands == sensor_commands
print(f"PASS: next PID read fresh turns and resumed across both partial resets "
      f"(resource first={reverse}, game finalize={late_finalize})")

# Drive the actual server receive loop through application and system ShouldMitm queries.
# The simulated kernel stops after the last reply, before accepting a client.
titles = [(99, 0x0100000000001000), (137, program), (138, 0x0100FD8022DAA000),
          (139, program), (140, 0x4200000000475952)]
seen_queries, query_replies = [], []
for field, start, element_size in (("m_sessions", slots, client["size"]),
                                   ("m_handles", handles, 4),
                                   ("m_pending_close", handles + 0x1000, 4)):
    write(server + layout["Server"][field], "QQQ", start, start, start + 64 * element_size)

def install_ports():
    write(x(0), "I", 101)
    write(x(1), "I", 102)
    return_value()

def next_kernel_message():
    if x(3) == 102:
        assert read(tls + 16, "IIII") == (0x4f434653, 0, 0, 0)
        query_replies.append(read(tls + 32, "B")[0])
    elif len(seen_queries) < len(titles):
        pid_, program_ = titles[len(seen_queries)]
        seen_queries.append(pid_)
        write(x(0), "i", 1)
        write(tls, "II", 4, 16)
        write(tls + 16, "IIIIQQQQ", 0x49434653, 0, 65000, 0, pid_, program_, 0, 0)
    else:
        cpu.emu_stop()
        return
    return_value()

hook_at(symbols["gyroInstallMitmReady"], install_ports)
hook_at(symbols["svcReplyAndReceive"], next_kernel_message)
call(next(name for name in symbols if "::ServerThreadFunc(" in name), 0)
assert query_replies == [0, 1, 1, 1, 0]

# Early motion for another PID belongs to genuine HID until it acquires its own view.
write(server + layout["Server"]["m_sessions"] + 8, "Q", slots + client["size"])
game_pid, game_aruid = 139, 139
write(session + client["info"] + layout["SysconMitmProcessInfo"]["process_id"],
      "QQ", game_pid, program)
before = list(command_sessions)
requests = len(game_replies)
assert game_command(66)[0] == 0
assert game_command(66, native_result=202)[0] == 202
assert game_replies[requests:] == [66, 66] and command_sessions == before
assert read(owner + owner_layout["pid_"], "Q") == (next_pid,)
print("PASS: application selection and early handheld start preserved the game's genuine replies")
