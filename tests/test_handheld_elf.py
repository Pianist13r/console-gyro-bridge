"""Exercise the built ARM64 ELF with scripted HID memory and mocked Horizon services.

Requires unicorn and pyelftools. Run from the module root after build.sh.
"""
from pathlib import Path
import os
import struct
import subprocess

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_PROT_READ, UC_PROT_WRITE
from unicorn import arm64_const as reg

elf_path = Path("build/console-gyro-bridge.elf")
tool = Path(os.environ["DEVKITPRO"]) / "devkitA64/bin/aarch64-none-elf-nm"
nm = subprocess.check_output([str(tool), "-nC", str(elf_path)], text=True)
symbols = {s[2]: int(s[0], 16) for line in nm.splitlines()
           if len(s := line.split(maxsplit=2)) == 3}
cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
with elf_path.open("rb") as file:
    elf = ELFFile(file)
    loads = [p for p in elf.iter_segments() if p["p_type"] == "PT_LOAD"]
    end = max(p["p_vaddr"] + p["p_memsz"] for p in loads)
    cpu.mem_map(0, (end+4095) & -4096)
    for p in loads:
        if p["p_filesz"]:
            cpu.mem_write(p["p_vaddr"], p.data())
    text_sec = elf.get_section_by_name(".text")
    code_addr, code = text_sec["sh_addr"], text_sec.data()
    layout = {}
    wanted = {"HidSharedMemoryEntry", "SharedMemory", "HidNpadInternalState",
              "HidSharedMemory", "HidNpadSharedMemoryEntry", "Server", "Session", "SessionState",
              "HidSharedMemoryManager", "ViewOwner<HidSharedMemoryEntry>", "Service", "DomainObject",
              "SysconMitmProcessInfo"}
    for cu in elf.get_dwarf_info().iter_CUs():
        for die in cu.iter_DIEs():
            name = die.attributes.get("DW_AT_name")
            if not name or not isinstance(name.value,bytes):
                continue
            name = name.value.decode(errors="replace")
            if name not in wanted or name in layout:
                continue
            if die.tag == "DW_TAG_typedef":
                die = die.get_DIE_from_attribute("DW_AT_type")
            if "DW_AT_byte_size" not in die.attributes:
                continue
            layout[name] = {c.attributes["DW_AT_name"].value.decode():
                            c.attributes["DW_AT_data_member_location"].value
                            for c in die.iter_children() if "DW_AT_name" in c.attributes
                            and "DW_AT_data_member_location" in c.attributes}
            layout[name]["size"] = die.attributes["DW_AT_byte_size"].value
        if len(layout) == len(wanted):
            break

def write(addr, fmt, *values):
    cpu.mem_write(addr, struct.pack("<"+fmt, *values))

def read(addr, fmt):
    return struct.unpack("<"+fmt, cpu.mem_read(addr, struct.calcsize("<"+fmt)))

def hook_at(addr, action):
    cpu.hook_add(UC_HOOK_CODE, lambda uc, pc, n, ctx: action(), begin=addr, end=addr)

def return_value(value=0):
    cpu.reg_write(reg.UC_ARM64_REG_X0, value)
    cpu.reg_write(reg.UC_ARM64_REG_PC, cpu.reg_read(reg.UC_ARM64_REG_LR))

def call(name, *args):
    for i, arg in enumerate(args):
        cpu.reg_write(reg.UC_ARM64_REG_X0+i, arg)
    cpu.reg_write(reg.UC_ARM64_REG_SP, stack_end)
    cpu.reg_write(reg.UC_ARM64_REG_LR, sentinel)
    cpu.emu_start(symbols[name], sentinel)
    return cpu.reg_read(reg.UC_ARM64_REG_X0)

# Each address is inside a dedicated emulator allocation, separate from the ELF.
heap = 0x400000
cpu.mem_map(heap, 0x400000)
real, fake, transfer = heap, heap+0x40000, heap+0x80000
entry, tls, request, reply = [heap+x for x in (0x210000,0x211000,0x212000,0x213000)]
stack_end, sentinel = heap+0x3f0000, heap+0x3ff000
cpu.reg_write(reg.UC_ARM64_REG_TPIDRRO_EL0, tls)
entry_field = layout["HidSharedMemoryEntry"]
mapped = layout["SharedMemory"]["map_addr"]
npad = layout["HidSharedMemory"]["npad"] + 8*layout["HidNpadSharedMemoryEntry"]["size"]
pad = npad + layout["HidNpadInternalState"]["handheld_lifo"]
motion = npad + layout["HidNpadInternalState"]["handheld_six_axis_sensor_lifo"]
time_ns = 1_000_000_000
# cntpct_el0 is the only clock used by this build. Replace only the clock read.
def clock_read(pc, index):
    cpu.reg_write(reg.UC_ARM64_REG_X0+index, time_ns*19_200_000//1_000_000_000)
    cpu.reg_write(reg.UC_ARM64_REG_PC, pc+4)
for off, (insn,) in enumerate(struct.iter_unpack("<I",code)):
    if insn & ~31 == 0xd53be020:
        pc = code_addr+4*off
        hook_at(pc, lambda pc=pc, index=insn&31: clock_read(pc,index))

# The production HID worker, IPC and motion paths may not write files.
def reject_file_access(name):
    def unexpected():
        raise AssertionError(f"unexpected filesystem call {name} in a HID path")
    return unexpected
for name in ("fopen","fwrite","mkdir","fsFsCreateFile","fsFileWrite"):
    if name in symbols:
        hook_at(symbols[name],reject_file_access(name))

# The real manager builds and validates its region table before opening the real HID service.
hook_at(symbols["smGetServiceOriginal"] if "smGetService" not in symbols else symbols["smGetService"], cpu.emu_stop)
call("HidSharedMemoryManager::Start()", heap+0x120000)
assert read(symbols["(anonymous namespace)::region_count"],"Q") == (165,)
write(symbols["(anonymous namespace)::fake"]+mapped, "Q", fake)
def reset_entry(sensor_session=10):
    cpu.mem_write(entry,bytes(entry_field["size"]))
    write(entry+entry_field["real_"]+mapped, "Q", real)
    write(entry+entry_field["aruid_"], "QQ", 123, 456)
    write(entry+entry_field["sensor_service_"], "I", sensor_session)
    if "sensor_slot_" in entry_field:
        write(entry+entry_field["sensor_slot_"], "i", -1)
    if "botw_compat_" in entry_field:
        write(entry+entry_field["botw_compat_"], "B", 1)
reset_entry()

commands, command_sessions, allocations, released, registrations = [], [], [], [], []
game_replies = []
game_pid, game_aruid = 456, 123
native_closes, kernel_closes = [], []
service_endpoints = {}
failing_sensor_command=None
failing_tmem_part=None
service_result = 0
domain = False
active_transfer = transfer
def alloc():
    assert cpu.reg_read(reg.UC_ARM64_REG_X1) == 0x80000
    address=transfer+len(allocations)*0x80000
    return_value(address)
def release():
    address=cpu.reg_read(reg.UC_ARM64_REG_X0)
    if address: released.append(address)
    return_value()
# HID can hold a reference beyond a successful finalize and a local handle close.
rw = UC_PROT_READ | UC_PROT_WRITE
permissions = {}
handle_parts = {}
delayed_close = set()
def part_range(address,part):
    return (address if part==0 else address+0x1000, 0x1000 if part==0 else 0x7f000)
def protect(address,part,perm):
    cpu.mem_protect(*part_range(address,part),perm)
    permissions[address][part]=perm
def create_tmem():
    global active_transfer
    addr = cpu.reg_read(reg.UC_ARM64_REG_X1)
    size=cpu.reg_read(reg.UC_ARM64_REG_X2)
    part=0 if size==0x1000 else 1
    assert size==(0x1000 if part==0 else 0x7f000)
    address=addr if part==0 else addr-0x1000
    if address not in permissions:
        allocations.append(address)
        permissions[address]=[rw,rw]
    assert permissions[address][part]==rw
    if part==failing_tmem_part:
        return_value(202)
        return
    active_transfer=address
    protect(address,part,cpu.reg_read(reg.UC_ARM64_REG_X3))
    handle=12+len(handle_parts)
    handle_parts[handle]=(address,part)
    write(cpu.reg_read(reg.UC_ARM64_REG_X0),"I",handle)
    return_value()
def close_handle():
    handle = cpu.reg_read(reg.UC_ARM64_REG_X0)
    kernel_closes.append(handle)
    if handle in handle_parts:
        address,part=handle_parts[handle]
        if address not in delayed_close:
            protect(address,part,rw)
    return_value()
def query_memory():
    addr = cpu.reg_read(reg.UC_ARM64_REG_X2)
    address=next(a for a in allocations if a<=addr<a+0x80000)
    part=0 if addr<address+0x1000 else 1
    write(cpu.reg_read(reg.UC_ARM64_REG_X0),"QQIIIIII",*part_range(address,part),0,0,permissions[address][part],0,0,0)
    write(cpu.reg_read(reg.UC_ARM64_REG_X1),"I",0)
    return_value()
def release_delayed(address):
    delayed_close.discard(address)
    protect(address,0,rw)
    protect(address,1,rw)
def service_request():
    packet=bytes(cpu.mem_read(tls,256))
    handle=cpu.reg_read(reg.UC_ARM64_REG_X0)
    if struct.unpack_from("<H",packet)[0] == 2:
        native_closes.append(handle)
        return_value()
        return
    pos=packet.index(b"SFCI")
    request_domain=pos>=48
    command, = struct.unpack_from("<I",packet,pos+8)
    if handle in service_endpoints and service_endpoints[handle](packet, command):
        return
    cpu.mem_write(tls,bytes(256))
    if 66 <= command <= 89:
        assert struct.unpack_from("<Q",packet,12)[0] == 0xfffe000000000000 | game_pid
        game_replies.append(command)
        write(tls,"IIII",0,16 if request_domain else 12,0,0)
        write(tls+(32 if request_domain else 16),"IIIII",0x4f434653,0,service_result,0,1)
    else:
        commands.append(command)
        command_sessions.append((command,cpu.reg_read(reg.UC_ARM64_REG_X0)))
        if command==306:
            registrations.append((struct.unpack_from("<II",packet,20),active_transfer))
        write(tls,"IIII",0,12 if request_domain else 8,0,0)
        write(tls+(32 if request_domain else 16),"IIII",0x4f434653,0,
              202 if command==failing_sensor_command else 0,0)
    return_value()
for name, fn in (("aligned_alloc",alloc),("free",release),("svcCreateTransferMemory",create_tmem),
                 ("svcQueryMemory",query_memory),("svcCloseHandle",close_handle),("svcSignalProcessWideKey",return_value),
                 ("svcSendSyncRequest",service_request)):
    hook_at(symbols[name], fn)

def motion_cmd(cmd, result=0, pid=456, handle=0x22004):
    write(request,"IIQ",handle,0,123)
    name=next(n for n in symbols if n.startswith("HidSharedMemoryEntry::MotionCommand("))
    return call(name,entry,pid,cmd,request,16,result,reply)

def sample(addr, index, size, data, state_offset=8):
    count = 33 if addr in allocations else 17
    tail = index % count
    write(addr,"QQQQ",0,count,tail,1)
    slot = addr+32+tail*size
    write(slot,"Q",2*index)
    cpu.mem_write(slot+state_offset,data)

# Exercise actual plain and domain dispatch, with one open client and one mapped resource.
server = next(addr for name,addr in symbols.items() if name.endswith("::g_server"))
game_reply = next(addr for name,addr in symbols.items() if name.endswith("::g_reply"))
dispatch = next(n for n in symbols if "::Server::ProcessSession(" in n)
session, objects, obj = heap+0x230000,heap+0x231000,heap+0x232000
client=layout["Session"]; state=layout["SessionState"]
write(server+layout["Server"]["m_sessions"],"QQQ",session,session+client["size"],session+client["size"])
write(session+client["info"]+layout["SysconMitmProcessInfo"]["process_id"],"Q",456)
write(session+client["forward"]+layout["Service"]["session"],"I",77)
manager=symbols["(anonymous namespace)::manager"]
owner=manager+layout["HidSharedMemoryManager"]["owner_"]
write(owner+layout["ViewOwner<HidSharedMemoryEntry>"]["view_"],"QQ",entry,0)
def game_command(cmd, domain_request=False, native_result=0, handle=0x22004, forwarded=True,
                 copy_handles=None, internal_commands=(), pre_commands=()):
    global domain, service_result
    domain,service_result=domain_request,native_result
    write(session+state["is_domain"],"B",domain)
    packet=server+layout["Server"]["m_request"]
    cpu.mem_write(packet,bytes(256))
    copies=(2 if cmd==306 else 0) if copy_handles is None else copy_handles
    if cmd==306:
        words=(17 if domain else 13)-copies
    elif 304<=cmd<=307:
        words=16 if domain else 9
    else:
        words=16 if domain else 12
    write(packet,"IIIQ",4,0x80000000|words,1|(copies<<1),game_pid)
    for i in range(copies):
        write(packet+20+4*i,"I",1001+i)
    start=32
    if domain:
        write(session+state["objects"],"QQ",objects,0)
        write(objects,"QQQ",obj,obj+layout["DomainObject"]["size"],obj+layout["DomainObject"]["size"])
        write(obj+layout["DomainObject"]["object_id"],"I",1)
        domain_size=40 if cmd==306 else (24 if 304<=cmd<=307 else 32)
        write(packet+start,"BBHIII",1,0,domain_size,1,0,0)
        start+=16
    if cmd==306:
        write(packet+start,"IIIIQQQ",0x49434653,0,cmd,0,game_aruid,0x1000,0x7f000)
    elif 304<=cmd<=307:
        write(packet+start,"IIIIQ",0x49434653,0,cmd,0,game_aruid)
    else:
        write(packet+start,"IIIIIIQ",0x49434653,0,cmd,0,handle,0,game_aruid)
    before=len(game_replies)
    before_commands=len(commands)
    assert call(dispatch,2)==1
    if 66<=cmd<=89:
        assert game_replies[before:]==[cmd] # exactly one original command reached HID
    elif pre_commands is not None:
        expected = [*pre_commands,cmd,*internal_commands] if forwarded else []
        assert commands[before_commands:]==expected, (commands[before_commands:],expected)
    out=game_reply+(32 if domain else 16)
    assert read(out,"I")== (0x4f434653,), (read(out,"IIII"),commands[-4:],command_sessions[-4:],domain)
    return read(out+8,"I")[0], read(out+16,"B")[0]

def tick(pad_seq,native=None,console=None,active=True,record=None,pad_readable=True):
    global time_ns
    time_ns += 5_000_000
    write(real+npad,"I",2 if active else 0)
    sample(real+pad,pad_seq,48,struct.pack("<QQ4iII",pad_seq,0x400,0,0,0,0,1,0))
    if not pad_readable:
        write(real+pad+32+(pad_seq%17)*48,"Q",2*pad_seq+1)
    if native is not None:
        # A native sensor at rest still has gravity. Buttons use their own real ring.
        n, speed = native
        sample(real+motion,n,104,struct.pack("<QQ18fII",5_000_000,n,0,0,-1,speed,0,0,*([0]*12),1,0))
    if console is not None:
        n, speed = console
        sample(active_transfer,n,80,struct.pack("<QQQ10f",n*5_000_000,n,0,0,0,-1,speed,0,0,0,0,0,1),16)
    if record is not None:
        stamp,n,raw=record
        sample(active_transfer,n,80,struct.pack("<QQQ10f",stamp,n,0,*raw),16)
    call("HidSharedMemoryEntry::Tick()",entry)
    tail, = read(fake+pad+16,"Q")
    assert read(fake+pad+32+48*tail+16,"Q") == (0x400,)

def stop_sensor():
    # GCC can emit only the non-poisoned specialization. Its precondition is explicit here.
    assert read(symbols["(anonymous namespace)::sensor_poisoned"],"B") == (0,)
    name=next(n for n in symbols if n.startswith("HidSharedMemoryEntry::StopSensor()"))
    call(name,entry)

def game_motion():
    tail, count = read(fake+motion+16,"QQ")
    assert count and tail < 17
    base = fake+motion+32+104*tail
    guard, dt, seq = read(base,"QQQ")
    assert guard==seq*2
    return seq, read(base+36,"f")[0], read(base+96,"I")[0]

# A partial first setup retains the buffer and successful first handle, then
# retries only the missing transfer-memory object.
tick(0,active=True)
failing_tmem_part=1
assert game_command(66,native_result=202)[0]==202
assert len(allocations)==1 and not commands
failing_tmem_part=None
time_ns+=1_010_000_000
tick(1,active=True)
assert game_command(66,native_result=202)[0]==0, "partial transfer-memory setup was poisoned permanently"
assert commands==[306,304] and len(allocations)==1
stop_sensor()
commands.clear()
reset_entry()

assert not motion_cmd(66,pid=999)
assert not motion_cmd(66,handle=0x207)
assert not motion_cmd(66,result=1)   # kernel errors stay visible
# A BOTW client that never requested the bridge must retain its complete direct
# SevenSixAxis lifecycle; the compatibility path only activates after it displaced
# a live bridge registration.
before_direct_without_bridge=list(commands)
allocations_without_bridge=len(allocations)
for cmd in (306,305,304,307):
    assert game_command(cmd)[0]==0
assert commands==before_direct_without_bridge+[306,305,304,307]
assert len(allocations)==allocations_without_bridge
reset_entry()
commands.clear()
# A direct game registration made before cmd66 remains the physical owner until
# its real 307, even after the bridge request has aged past the fallback grace.
assert game_command(306)[0]==0
assert game_command(304)[0]==0
assert game_command(66)[0]==0
for n in range(12):
    tick(n)
assert commands==[306,304], "late cmd66 displaced BOTW's running direct registration"
assert game_command(307)[0]==0
reset_entry()
commands.clear()
assert game_command(66,True,1)[0]==1
assert game_command(66,True,handle=0x207)[0]==0
assert game_command(66)[0]==0        # no-domain game, original HID start
assert game_command(84,native_result=202)[0]==202
assert game_command(89)[0]==0        # observation never changes an unhandled native reply
for n in range(1,18):
    tick(n,native=(n,0.25))
assert game_motion()==(17,0.25,1) and not commands
for n in range(18,32):
    tick(n,console=(n,0.5))
assert commands==[306,304] and game_motion()[1:]==(0.5,1)
# A controller can publish a neutral one-g vector and an advancing counter.
# It cannot establish physical motion while the OLED is turning underneath it.
for n in range(32,38):
    tick(n,native=(n-31,0),console=(n,0.5))
assert game_motion()[1:]==(0.5,1) and commands==[306,304], "neutral stream displaced moving OLED"
previous=game_motion()[0]
first_delayed_transfer=active_transfer
delayed_close.add(first_delayed_transfer)
for n in range(38,42):
    # At the stop boundary HID can already expose a stable but independently reset
    # raw pair. It is not publishable before the pause and must remain the frozen
    # baseline after resume until either counter changes again.
    tick(n,native=(n-31,0.125),
         record=(3_000_000,1,(0,0,-1,0.5,0,0,0,0,0,1)) if n==38 else None)
# Switching to a genuine controller pauses the console sensor. Finalizing here
# keeps its transfer pages unavailable when the same game requests motion again.
assert commands==[306,304,305] and game_motion()[1:]==(0.125,1), \
       "source switch finalized the console sensor before resource retirement"
assert game_motion()[0]>previous and len(allocations)==1
for n in range(42,58):
    tick(n)
assert not released and commands==[306,304,305,304]
assert game_motion()[1:]==(0,0), \
       "resume republished the console sample captured before the pause"
# Real HID may reset only its sample counter across 305/304 while its timestamp
# keeps advancing. The resumed stream must not remain rejected until it catches up.
for n in range(1,7):
    tick(58+n,record=(190_000_000+n*5_000_000,n,(0,0,-1,-0.25,0,0,0,0,0,1)))
assert commands==[306,304,305,304] and game_motion()[1:]==(-0.25,1)
assert game_command(82,True)==(0,0)  # synth moving; native stub answered at rest
assert game_command(67,True)[0]==0
tick(65,active=False)
assert commands[-1:]==[305] and len(allocations)==1 and not released
# Resource retirement is the boundary that finalizes transfer memory.
stop_sensor()
assert commands[-2:]==[305,307] and not released
reset_entry(11)  # the next game owns a fresh resource object and HID session
assert game_command(66,True)[0]==0
# HID aborts when a second game registers the same transfer-memory objects.
# While the first pages are still borrowed, the next game must use a fresh pair.
time_ns+=60_000_000
tick(66,console=(66,-0.25))
assert commands[-2:]==[306,304], \
       "the next game waited for transfer-memory permissions that never return"
assert len(allocations)==2 and registrations[-1][0]!=registrations[-2][0], \
       "the next game reused Zelda's transfer-memory objects"
for n in range(67,73):
    tick(n,console=(n,-0.25))
assert commands[-2:]==[306,304] and game_motion()[1:]==(-0.25,1)
assert len(allocations)==2 and not released
# A stopped probe is finalized before a second game306. The second registration
# is a new direct owner and cannot inherit reclaim permission from the first lease.
before_repeated_probe=list(commands)
assert game_command(306,pre_commands=(305,307))[0]==0
assert game_command(305,internal_commands=(307,))[0]==0
assert command_sessions[-1]==(307,77), "plain probe finalize did not use the game session"
assert game_command(306)[0]==0
tick(72)
assert commands==before_repeated_probe+[305,307,306,305,307,306]
assert game_command(304)[0]==0
assert game_command(307)[0]==0
time_ns+=1_010_000_000
tick(72,console=(73,-0.25))
assert commands[-2:]==[306,304], "repeat game306 was overwritten before its real 307"
# BOTW successfully registers its own SevenSixAxis transfer and then stops it
# without ever starting it. That displaces the bridge registration. Finalize the
# stopped game generation before reclaiming with fresh transfer objects;
# later duplicate stop/start/finalize calls from the abandoned game lease must
# not act on the bridge's new registration.
release_delayed(first_delayed_transfer)
displaced_transfer=active_transfer
displaced_handles=registrations[-1][0]
delayed_close.add(displaced_transfer)
# The manager lock remains held while the real HID processes an ownership-changing
# game command. The sampling worker uses this same lock before every Tick.
begin_console=next(n for n in symbols if n.startswith("HidSharedMemoryManager::BeginConsoleCommand("))
end_console=next(n for n in symbols if n.startswith("HidSharedMemoryManager::EndConsoleCommand("))
handled_ptr=reply+0x80
write(handled_ptr,"B",0)
manager_lock=manager+layout["HidSharedMemoryManager"]["lock_"]
lock_events=[]
def record_lock(kind):
    if cpu.reg_read(reg.UC_ARM64_REG_X0)==manager_lock:
        lock_events.append(kind)
    return_value()
lock_hook=cpu.hook_add(UC_HOOK_CODE,lambda uc,pc,n,ctx: record_lock("lock"),
                       begin=symbols["mutexLock"],end=symbols["mutexLock"])
unlock_hook=cpu.hook_add(UC_HOOK_CODE,lambda uc,pc,n,ctx: record_lock("unlock"),
                         begin=symbols["mutexUnlock"],end=symbols["mutexUnlock"])
cpu.ctl_remove_cache(symbols["mutexLock"],symbols["mutexLock"]+4)
cpu.ctl_remove_cache(symbols["mutexUnlock"],symbols["mutexUnlock"]+4)
assert call(begin_console,manager,456,304,123,handled_ptr,handled_ptr+1)==1
assert read(handled_ptr,"B")== (0,)
assert lock_events==["lock"], \
       f"manager did not serialize the in-flight game console command: {lock_events}"
call(end_console,manager,456,304,123,202,0,False)
assert lock_events==["lock","unlock"]
cpu.hook_del(lock_hook)
cpu.hook_del(unlock_hook)
tick(72,console=(73,-0.25))
before_failed_probe=list(commands)
failing_sensor_command=306
assert game_command(306,pre_commands=(305,307))[0]==202
failing_sensor_command=None
tick(72)
tick(73,console=(74,-0.25))
assert commands==before_failed_probe+[305,307,306,306,304] and game_motion()[1:]==(-0.25,1), \
       "fallback did not recover after a rejected BOTW registration"
# A failed game-generation finalize must not be followed by a bridge registration.
# Leave the stopped direct owner intact so its later genuine start/finalize can recover.
before_failed_probe_finalize=list(commands)
assert game_command(306,pre_commands=(305,307))[0]==0
failing_sensor_command=307
assert game_command(305,internal_commands=(307,))[0]==0
assert command_sessions[-1]==(307,77), "failed probe finalize left the game session"
failing_sensor_command=None
tick(72)
assert commands==before_failed_probe_finalize+[305,307,306,305,307]
assert game_command(304)[0]==0
assert game_command(307)[0]==0
time_ns+=1_010_000_000
tick(72,console=(73,-0.25))
assert commands[-2:]==[306,304]
before_probe_commands=list(commands)
write(session+client["forward"]+layout["Service"]["object_id"],"I",1)
assert game_command(306,domain_request=True,pre_commands=(305,307))[0]==0
assert game_command(305,domain_request=True,internal_commands=(307,))[0]==0
assert command_sessions[-1]==(307,77), "probe finalize did not use the game's HID session"
assert game_command(304,domain_request=True)[0]==0
tick(72)
write(session+client["forward"]+layout["Service"]["object_id"],"I",0)
assert commands==before_probe_commands+[305,307,306,305,307,304,306,304], \
       "BOTW's init-stop probe was not finalized before the fresh bridge registration"
assert active_transfer!=displaced_transfer and registrations[-1][0]!=displaced_handles
tick(72,record=(900_000_000,1,(0,0,-1,-0.25,0,0,0,0,0,1)))
assert game_motion()[1:]==(-0.25,1)
# If an ordinary bridge resume later fails, StopSensor finalizes that reclaimed
# generation. Late abandoned-lease commands must become genuine HID calls again.
before_failed_resume=list(commands)
tick(73,active=False)
failing_sensor_command=304
tick(74,active=True)
failing_sensor_command=None
assert commands==before_failed_resume+[305,304,307]
assert game_command(304)[0]==0
assert commands[-1:]==[304], "late game start was coalesced after reclaimed bridge finalize"
time_ns+=1_010_000_000
tick(72,console=(2,-0.25))
assert commands[-2:]==[306,304]
# Re-establish the observed init-stop probe so the successful coalescing path
# below is still exercised after the failure cleanup.
assert game_command(306,pre_commands=(305,307))[0]==0
assert game_command(305,internal_commands=(307,))[0]==0
tick(72)
assert commands[-5:]==[306,305,307,306,304]
before_coalesced=list(commands)
# Unexpected handles make this a non-standard request. It must reach HID instead
# of being absorbed by the abandoned-lease compatibility path.
assert game_command(305,copy_handles=1)[0]==0
assert commands==before_coalesced+[305]
before_coalesced=list(commands)
assert game_command(305,forwarded=False)[0]==0
assert game_command(304,forwarded=False)[0]==0
assert game_command(307,forwarded=False)[0]==0
assert commands==before_coalesced
# If the fresh bridge registration succeeds but its start fails, it is finalized
# and the abandoned lease is dropped. A later game start must be forwarded, not
# falsely coalesced as though reclaim had completed.
before_failed_reclaim=list(commands)
assert game_command(306,pre_commands=(305,307))[0]==0
assert game_command(305,internal_commands=(307,))[0]==0
failing_sensor_command=304
tick(72)
failing_sensor_command=None
assert commands==before_failed_reclaim+[305,307,306,305,307,306,304,307]
assert game_command(304)[0]==0
assert commands[-1:]==[304], "late game start was absorbed after failed bridge reclaim"
time_ns+=1_010_000_000
tick(72)
assert commands[-2:]==[306,304], "bridge did not recover after abandoning failed reclaim"
# A genuine direct consumer keeps ownership after it starts. The bridge waits
# for its real 307, then resumes from a fresh generation and accepts its reset.
before_direct=list(commands)
assert game_command(306,pre_commands=(305,307))[0]==0
assert game_command(304)[0]==0
assert game_command(305)[0]==0
tick(72)
assert commands==before_direct+[305,307,306,304,305]
assert game_command(307)[0]==0
tick(72)
assert commands==before_direct+[305,307,306,304,305,307,306,304]
tick(72,record=(950_000_000,1,(0,0,-1,-0.25,0,0,0,0,0,1)))
assert game_motion()[1:]==(-0.25,1), "a finalized direct consumer left the fallback validator stale"
# A started SevenSixAxis transfer can stop while BOTW is leaving and the next
# title is being launched. Sending ownership-changing 305/304 from the worker
# in that window can keep HID and the terminating game waiting on each other.
# Leave the registration untouched; Retire owns the eventual 305/307 teardown.
before_stall_commands=list(commands)
previous=game_motion()[0]
time_ns+=1_000_000_000
for n in range(73,86):
    tick(n)
assert commands==before_stall_commands, "worker changed SevenSixAxis ownership during a raw stall"
assert len(allocations)==2 and game_motion()[0]>previous
tick(87,record=(1_000_000_000,2,(0,0,-1,-0.25,0,0,0,0,0,1)))
assert game_motion()[1:]==(-0.25,1), "a resumed OLED stream was rejected after a passive stall"
# BOTW can temporarily stop advancing the ordinary handheld input ring while
# its explicit command 66 subscription and the OLED transfer stream remain
# live.  That must not synthesize command 305 or erase motion.
previous=game_motion()[0]
before_commands=list(commands)
for n in range(2,15):
    tick(87,record=(1_000_000_000+(n-1)*5_000_000,n,(0,0,-1,-0.25,0,0,0,0,0,1)))
assert commands==before_commands, "a frozen button counter stopped a requested OLED stream"
assert game_motion()[0]>previous and game_motion()[1:]==(-0.25,1)
# A single in-progress common-input slot after a long stable period still gets
# the normal grace window from the most recent successful connected read.
tick(87,record=(1_070_000_000,15,(0,0,-1,-0.25,0,0,0,0,0,1)),pad_readable=False)
assert commands==before_commands, "one unreadable button slot stopped a connected OLED stream"
assert game_motion()[0]>previous and game_motion()[1:]==(-0.25,1)
# A real loss of the Handheld style still stops the fallback immediately.
tick(88,console=(16,-0.25),active=False)
assert commands==before_commands+[305], "an explicit handheld disconnect did not stop OLED"
release_delayed(displaced_transfer)
assert game_command(67)[0]==0
# One real turn establishes the new source; it remains native when set down.
for n in range(73,81):
    tick(n,native=(n,0.125 if n<=75 else 0))
assert game_motion()[1:]==(0,1) and len(allocations)==2
# No native sensor: a genuine HID refusal becomes success only after the console IMU starts.
tick(81,active=True)
stop_sensor()
assert len(allocations)==2 and not released
failing_sensor_command=306
assert game_command(66,native_result=202)[0]==202
attempts=len(allocations)
assert game_command(66,native_result=202)[0]==202 and len(allocations)==attempts
assert len(allocations)==2 and not released
time_ns+=1_010_000_000
failing_sensor_command=None
tick(82,active=True)
assert game_command(66,native_result=202)[0]==0
for n in range(83,99):
    tick(n,record=(1_100_000_000+(n-83)*5_000_000,n,(0,0,-1,0.5,0,0,0,0,0,1)))
assert game_motion()[1:]==(0.5,1)
# Optional independent consumer with the stock libnx HID reader linked in.
# Arguments: CSV from console-gyro-probe and a matching ELF linked with
# -Wl,--undefined=hidGetSixAxisSensorStates. Neither file goes on the SD.
import sys
if len(sys.argv)==3:
    import csv
    reader=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
    reader_path=Path(sys.argv[2])
    names=subprocess.check_output([str(tool),"-nC",str(reader_path)],text=True)
    addresses={parts[2]:int(parts[0],16) for line in names.splitlines()
               if len(parts:=line.split(maxsplit=2))==3}
    with reader_path.open("rb") as file:
        segments=[p for p in ELFFile(file).iter_segments() if p["p_type"]=="PT_LOAD"]
        end=max(p["p_vaddr"]+p["p_memsz"] for p in segments)
        reader.mem_map(0,(end+4095)&-4096)
        for seg in segments:
            if seg["p_filesz"]: reader.mem_write(seg["p_vaddr"],seg.data())
    reader.mem_map(heap,0x400000)
    reader.mem_write(addresses["g_hidSharedmem"]+mapped,struct.pack("<Q",fake))
    stages=set()
    last_stamp=0
    samples=0
    max_rate=0.
    with open(sys.argv[1],newline="") as file:
        for row in csv.DictReader(file):
            stamp=int(row["sensor_timestamp"])
            if stamp-last_stamp<5000000: continue # the module polls at 200 Hz
            last_stamp=stamp
            raw=tuple(float(row["raw"+str(i)]) for i in range(10))
            tick(110+samples,record=(stamp,int(row["sampling_number"]),raw))
            reader.mem_write(fake+motion,bytes(cpu.mem_read(fake+motion,32+17*104)))
            for r,v in ((reg.UC_ARM64_REG_X0,0x22004),(reg.UC_ARM64_REG_X1,reply),
                        (reg.UC_ARM64_REG_X2,16),(reg.UC_ARM64_REG_SP,stack_end),
                        (reg.UC_ARM64_REG_LR,sentinel)):
                reader.reg_write(r,v)
            reader.emu_start(addresses["hidGetSixAxisSensorStates"],sentinel)
            count=reader.reg_read(reg.UC_ARM64_REG_X0)
            assert 0<count<=16
            assert bytes(reader.mem_read(reply+28,12))==struct.pack("<3f",*raw[3:6])
            assert struct.unpack("<I",reader.mem_read(reply+88,4))[0]&1
            max_rate=max(max_rate,*map(abs,raw[3:6]))
            samples+=1; stages.add(int(row["stage"]))
    assert stages==set(range(7)) and max_rate>0.1
    print("Physical OLED replay: %d samples across 7 stages, stock libnx read all three axes; peak %.3f turns/s"%(samples,max_rate))

# A restarted native device can expose a lower counter than the last OLED sample.
last_console_seq = game_motion()[0]
assert game_command(67)[0] == 0
tick(101, native=(1, 0))
assert game_motion()[0] == 1
assert game_command(66)[0] == 0
for n in range(102, 125):
    tick(n, record=(1_000_000_000_000+(n-102)*5_000_000,1_000_000+n,
                    (0,0,-1,0.5,0,0,0,0,0,1)))
    if game_motion()[1] == 0.5:
        break
seq, speed, _ = game_motion()
assert speed == 0.5 and seq > last_console_seq
tail, count = read(fake+motion+16, "QQ")
history = [read(fake+motion+32+104*((tail-j)%17)+16, "Q")[0] for j in range(count)]
assert history == list(range(seq, seq-count, -1)), f"gap in restarted six-axis history: {history}"

# Advance two minutes before testing another passive stall.
time_ns+=121_000_000_000
tick(10000,console=(10000,0.5))
tick(10001,console=(10001,0.5))
# A prolonged stall must not issue ownership-changing commands on a timer.
before_passive_stall=list(commands)
before_stall_allocations=len(allocations)
for n in range(4):
    time_ns+=1_010_000_000
    tick(11000+n)
assert commands==before_passive_stall
assert len(allocations)==before_stall_allocations
# Zelda teardown performs the only ownership-changing stop/finalize. Even if
# HID retains its pages, the next non-BOTW resource starts on a fresh generation.
before_retire=list(commands)
retired_transfer=active_transfer
delayed_close.add(retired_transfer)
retire_entry=next(n for n in symbols if n.startswith("HidSharedMemoryEntry::Retire()"))
call(retire_entry,entry)
assert commands==before_retire+[305,307]
reset_entry(12)
write(entry+entry_field["botw_compat_"],"B",0)
# A title using SevenSixAxis directly still owns its transfer when it also asks
# for handheld motion. A stop, a rejected finalize or another client cannot release it.
before_direct=len(command_sessions)
assert game_command(306)[0]==0 and game_command(304)[0]==0
assert game_command(66)[0]==0
for n in range(13):
    tick(11980+n)
assert command_sessions[before_direct:]==[(306,77),(304,77)], "bridge displaced a direct consumer"
for cmd in (304,305,307):
    failing_sensor_command=cmd
    assert game_command(cmd)[0]==202
failing_sensor_command=None
game_aruid+=1
assert game_command(307)[0]==0
game_aruid-=1
pid_field=session+client["info"]+layout["SysconMitmProcessInfo"]["process_id"]
game_pid+=1
write(pid_field,"Q",game_pid)
assert game_command(307)[0]==0
game_pid-=1
write(pid_field,"Q",game_pid)
assert game_command(305)[0]==0
time_ns+=1_010_000_000
tick(11995)
assert command_sessions[before_direct:]==[(cmd,77) for cmd in (306,304,304,305,307,307,307,305)]
assert game_command(307)[0]==0
for n in range(12):
    tick(12000+n,record=(2_000_000_000+n*5_000_000,200+n,(0,0,-1,0.5,0,0,0,0,0,1)))
assert commands[-2:]==[306,304]
assert active_transfer!=retired_transfer and game_motion()[1:]==(0.5,1)
release_delayed(retired_transfer)
# Now the bridge is already running when the title opens a genuine transfer.
# A failed open lets the bridge start again. Before a genuine replacement the
# bridge releases its own registration, including for non-BOTW clients.
failing_sensor_command=306
assert game_command(306,pre_commands=(305,307))[0]==202
failing_sensor_command=None
tick(12012)
tick(12013,console=(450,-0.125))
assert game_motion()[1:]==(-0.125,1)
before_direct=len(command_sessions)
assert game_command(306,True,pre_commands=(305,307))[0]==0
assert game_command(305,True)[0]==0
time_ns+=1_010_000_000
tick(12013)
assert game_command(304,True)[0]==0
assert game_command(307,True)[0]==0
assert command_sessions[before_direct:]==[(305,12),(307,12)]+[(cmd,77) for cmd in (306,305,304,307)]
tick(12014)
tick(12015,console=(1,0.25))
assert command_sessions[-2:]==[(306,12),(304,12)] and game_motion()[1:]==(0.25,1)
# A direct consumer can exit without sending its own 307. Its retiring bridge
# view must not send 305/307 for that registration or block the next resource.
before_exit=len(command_sessions)
assert game_command(306,pre_commands=(305,307))[0]==0 and game_command(304)[0]==0
call(retire_entry,entry)
assert command_sessions[before_exit:]==[(305,12),(307,12),(306,77),(304,77)]
reset_entry(13)
write(entry+entry_field["botw_compat_"],"B",0)
assert game_command(66)[0]==0
for n in range(13):
    tick(12016+n)
tick(12029,console=(1,-0.375))
assert command_sessions[-2:]==[(306,13),(304,13)] and game_motion()[1:]==(-0.375,1)
# A failed finalize must leave the still-borrowed pages intact, even across restarts.
failing_sensor_command=307
assert game_command(67,True,native_result=202)[0]==0
tick(99,active=False)
stop_sensor()
assert commands[-2:]==[305,307] and not released
attempts=len(allocations)
tick(100,active=True)
assert game_command(66,native_result=202)[0]==202 and len(allocations)==attempts
assert game_command(320)[0]==0
# A rejected request must reach the client with its genuine result.
failing_sensor_command=306
assert game_command(306)[0]==202
failing_sensor_command=305
assert game_command(305)[0]==202
failing_sensor_command=None
print("ARM64 ELF: plain/domain HID, native/console hot swap, controls, monotonic motion, stop/restart,"
      " missing sensor, unique transfer generations, retry and retained transfer on finalize failure passed")

# Main reads the disable marker and releases its SD session before touching HID.
# The simulated server exits immediately from WaitForExit; a disabled or failed
# startup must never enter the wait. The file-write traps remain active here.
boot_events = []
def boot_stat():
    path = bytes(cpu.mem_read(cpu.reg_read(reg.UC_ARM64_REG_X0), 80)).split(b"\0", 1)[0]
    assert path == b"/config/console-gyro-bridge/disabled"
    boot_events.append("marker")
    return_value(0 if marker_present else -1)

def boot_event(name):
    def record():
        boot_events.append(name)
        return_value(init_result if name == "initialize" else 0)
    return record

hook_at(symbols["stat"], boot_stat)
for symbol, name in (("fsdevUnmountAll", "unmount"), ("fsExit", "fs-exit"),
                     ("syscon::hid::mitm::Initialize()", "initialize"),
                     ("syscon::hid::mitm::WaitForExit()", "wait")):
    hook_at(symbols[symbol], boot_event(name))
for marker_present, init_result, expected in (
    (True, 0, []), (False, 202, ["initialize"]), (False, 0, ["initialize", "wait"])
):
    boot_events.clear()
    assert call("main") == 0
    assert boot_events == ["marker", "unmount", "fs-exit", *expected], boot_events
print("Startup: disabled, failed and running paths release SD and perform no file writes")
