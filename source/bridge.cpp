#include "SwitchMITMManager.h"
#include "shared.hpp"
#include "ring.hpp"
#include <algorithm>
#include <type_traits>
#include <utility>
#include <cstring>
namespace {
constexpr size_t MemorySize=0x40000;
constexpr size_t MotionOffset=offsetof(HidSharedMemory,npad)+8*sizeof(HidNpadSharedMemoryEntry)+offsetof(HidNpadInternalState,handheld_six_axis_sensor_lifo);
constexpr u64 PidTag=0xFFFE000000000000ULL;
constexpr u64 BotwProgram=0x01007EF00011E000ULL;
SharedMemory fake{};
Service sensor_root{};
bool sensor_poisoned=false; // serialized by the manager together with sensor I/O
struct SensorMemory { TransferMemory first{},rest{}; bool claimed=false,pending=false; };
alignas(0x1000) u8 sensor_buffers[2][0x80000]{};
SensorMemory sensor_memory[2]{};
bool writable(void *buffer) {
    const u64 end=reinterpret_cast<u64>(buffer)+0x80000;
    for (u64 address=reinterpret_cast<u64>(buffer);address<end;) {
        MemoryInfo info{}; u32 page_info=0;
        if (R_FAILED(svcQueryMemory(&info,&page_info,address)) || info.addr>address ||
            info.addr+info.size<=address || (info.perm&Perm_Rw)!=Perm_Rw) return false;
        address=info.addr+info.size;
    }
    return true;
}
int claim_sensor_memory() {
    for (int i=0;i<2;i++) if (sensor_memory[i].pending && writable(sensor_buffers[i]))
        sensor_memory[i].pending=false;
    for (int i=0;i<2;i++) if (!sensor_memory[i].claimed && !sensor_memory[i].pending) {
        sensor_memory[i].claimed=true;
        memset(sensor_buffers[i],0,0x80000);
        return i;
    }
    return -1;
}
void release_sensor_memory(int index) {
    auto &memory=sensor_memory[index];
    if (memory.first.handle) tmemClose(&memory.first);
    if (memory.rest.handle) tmemClose(&memory.rest);
    memory.first={}; memory.rest={}; memory.claimed=false; memory.pending=true;
}
alignas(0x1000) u8 worker_stack[0x8000];
HidSharedMemoryManager manager;
constexpr size_t RegionCount=9+16+10*14;
gyro::RingLayout regions[RegionCount]; size_t region_count=0;
alignas(8) u8 ring_scratch[0x4000];
template<class Lifo> void add_region(size_t offset) {
    using Storage=std::remove_reference_t<decltype(std::declval<Lifo>().storage[0])>;
    using State=std::remove_reference_t<decltype(std::declval<Storage>().state)>;
    static_assert(sizeof(Lifo)<=sizeof(ring_scratch));
    constexpr size_t capacity=sizeof(std::declval<Lifo>().storage)/sizeof(Storage);
    static_assert(sizeof(Lifo)==sizeof(HidCommonLifoHeader)+capacity*sizeof(Storage));
    if (region_count>=RegionCount) { ++region_count; return; }
    regions[region_count++]={offset,sizeof(Lifo),capacity,sizeof(Storage),offsetof(Storage,state),offsetof(State,sampling_number)};
}
void build_regions() {
    region_count=0;
#define TOP(type,member) add_region<type>(offsetof(HidSharedMemory,member.lifo))
    TOP(HidDebugPadLifo,debug_pad); TOP(HidTouchScreenLifo,touchscreen);
    TOP(HidMouseLifo,mouse); TOP(HidKeyboardLifo,keyboard); TOP(HidDigitizerLifo,digitizer);
    TOP(HidHomeButtonLifo,home_button); TOP(HidSleepButtonLifo,sleep_button); TOP(HidCaptureButtonLifo,capture_button);
    TOP(HidGestureLifo,gesture);
#undef TOP
    for(size_t i=0;i<16;i++) add_region<HidInputDetectorLifo>(offsetof(HidSharedMemory,input_detector)+i*sizeof(HidInputDetectorSharedMemoryEntry));
    for(size_t i=0;i<10;i++) {
        const size_t base=offsetof(HidSharedMemory,npad)+i*sizeof(HidNpadSharedMemoryEntry);
#define NPAD(type,member) add_region<type>(base+offsetof(HidNpadInternalState,member))
        NPAD(HidNpadCommonLifo,full_key_lifo); NPAD(HidNpadCommonLifo,handheld_lifo);
        NPAD(HidNpadCommonLifo,joy_dual_lifo); NPAD(HidNpadCommonLifo,joy_left_lifo); NPAD(HidNpadCommonLifo,joy_right_lifo);
        NPAD(HidNpadCommonLifo,palma_lifo); NPAD(HidNpadCommonLifo,system_ext_lifo);
        NPAD(HidNpadSixAxisSensorLifo,full_key_six_axis_sensor_lifo); NPAD(HidNpadSixAxisSensorLifo,handheld_six_axis_sensor_lifo);
        NPAD(HidNpadSixAxisSensorLifo,joy_dual_left_six_axis_sensor_lifo); NPAD(HidNpadSixAxisSensorLifo,joy_dual_right_six_axis_sensor_lifo);
        NPAD(HidNpadSixAxisSensorLifo,joy_left_six_axis_sensor_lifo); NPAD(HidNpadSixAxisSensorLifo,joy_right_six_axis_sensor_lifo);
        NPAD(HidNpadGcTriggerLifo,gc_trigger_lifo);
#undef NPAD
    }
    if (region_count!=RegionCount) return;
    std::sort(regions,regions+region_count,[](auto &a,auto &b){ return a.offset<b.offset; });
}
bool valid_regions() {
    if (region_count!=RegionCount) return false;
    size_t end=0;
    for(size_t i=0;i<region_count;i++) {
        const auto &r=regions[i];
        if(r.offset<end || r.offset%8 || r.size%8 || r.offset+r.size>MemorySize) return false;
        end=r.offset+r.size;
    }
    return true;
}
void mirror_view(const HidSharedMemory *real,bool keep_motion=false) {
    auto *dest=static_cast<u8 *>(shmemGetAddr(&fake)); auto *source=reinterpret_cast<const u8 *>(real);
    size_t cursor=0;
    for(size_t i=0;i<region_count;i++) {
        const auto &r=regions[i];
        // Only metadata between rings is copied as raw words. Every live ring is captured
        // with stable guards and republished through its own tail, including touch/buttons.
        gyro::mirror(dest+cursor,source+cursor,r.offset-cursor);
        if(!keep_motion || r.offset!=MotionOffset) {
            const auto &from=*reinterpret_cast<const HidCommonLifoHeader *>(source+r.offset);
            const auto &to=*reinterpret_cast<const HidCommonLifoHeader *>(dest+r.offset);
            // Most HID devices are absent. An already mirrored empty ring needs
            // no snapshot. Always process the first sample and transitions to empty.
            if (__atomic_load_n(&from.count,__ATOMIC_ACQUIRE) || to.count || to.buffer_count!=r.capacity)
                gyro::mirror_ring(dest+r.offset,source+r.offset,r,ring_scratch,sizeof(ring_scratch));
        }
        cursor=r.offset+r.size;
    }
    gyro::mirror(dest+cursor,source+cursor,MemorySize-cursor);
}
u64 now_ns() { return armTicksToNs(armGetSystemTick()); }
gyro::Presence presence(u64 pid) {
    u64 pids[256]; s32 count=0;
    const Result rc=svcGetProcessList(&count,pids,256);
    return gyro::process_presence(pid,pids,count,256,R_SUCCEEDED(rc));
}
void close_memory(SharedMemory &m) { if(m.handle) shmemClose(&m); m={}; }
gyro::Lifo &motion_lifo() { return *reinterpret_cast<gyro::Lifo *>(static_cast<u8 *>(shmemGetAddr(&fake))+MotionOffset); }
Result tagged(Service &srv,u64 pid,u32 cmd,const void *data,u32 size,u32 nhandles=0,const Handle *handles=nullptr,Service *object=nullptr) {
    Service local=srv;
    void *in=serviceMakeRequest(&local,cmd,0,size,true,SfBufferAttrs{},nullptr,0,nullptr,nhandles,handles);
    if(size) memcpy(in,data,size);
    auto *descriptor=static_cast<u8 *>(armGetTls())+sizeof(HipcHeader)+sizeof(HipcSpecialHeader);
    const u64 forwarded_pid=PidTag | (pid & 0x0000FFFFFFFFFFFFULL);
    memcpy(descriptor,&forwarded_pid,sizeof(forwarded_pid));
    Result rc=svcSendSyncRequest(local.session);
    if(R_FAILED(rc)) return rc;
    void *out=nullptr;
    return serviceParseResponse(&local,0,&out,object?1:0,object,SfOutHandleAttrs{},nullptr);
}
template<class Lifo, class State>
bool read_latest(const Lifo &ring, State &state) {
    static_assert(sizeof(state)==sizeof(ring.storage[0].state));
    const u64 tail=__atomic_load_n(&ring.header.tail,__ATOMIC_ACQUIRE);
    if (tail>=sizeof(ring.storage)/sizeof(ring.storage[0]) ||
        !__atomic_load_n(&ring.header.count,__ATOMIC_ACQUIRE)) return false;
    const auto &slot=ring.storage[tail];
    const u64 guard=__atomic_load_n(&slot.sampling_number,__ATOMIC_ACQUIRE);
    if (guard & 1) return false; // HOS 23.5 uses the low bit while publishing.
    memcpy(&state,&slot.state,sizeof(state));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return guard==__atomic_load_n(&slot.sampling_number,__ATOMIC_RELAXED);
}
bool active_handheld(const HidSharedMemory *real,u64 now,u64 &last_connected_read) {
    auto &npad=real->npad.entries[8].internal_state;
    if((__atomic_load_n(&npad.style_set,__ATOMIC_ACQUIRE)&HidNpadStyleTag_NpadHandheld)==0) {
        last_connected_read=0; return false;
    }
    HidNpadCommonState s{};
    if (!read_latest(npad.handheld_lifo,s))
        return last_connected_read && now>=last_connected_read && now-last_connected_read<=gyro::StaleNs;
    if (!(s.attributes&HidNpadAttribute_IsConnected)) { last_connected_read=0; return false; }
    // The game owns motion lifetime through commands 66/67. Some titles can
    // leave the ordinary button sample unchanged while the Handheld style and
    // the independently registered OLED transfer stream remain connected.
    last_connected_read=now;
    return true;
}
}
static_assert(sizeof(HidSharedMemory)==MemorySize);
static_assert(sizeof(gyro::Lifo)==sizeof(HidNpadSixAxisSensorLifo));
static_assert(sizeof(gyro::Output)==sizeof(HidSixAxisSensorState));
static_assert(gyro::HandheldHandle==(4U|(HidNpadIdType_Handheld<<8)|(2U<<16)));
static_assert(MotionOffset%8==0 && MotionOffset+sizeof(gyro::Lifo)<=MemorySize);
static_assert(offsetof(gyro::Output,attributes)==offsetof(HidSixAxisSensorState,attributes));
static_assert(offsetof(gyro::Output,angular_velocity)==offsetof(HidSixAxisSensorState,angular_velocity));
Result CreateClientAppletResource(Service *hid,u64 aruid,u64 pid,Service *out) {
    return tagged(*hid,pid,0,&aruid,sizeof(aruid),0,nullptr,out);
}
HidSharedMemoryEntry::HidSharedMemoryEntry(Service *client_resource,u64 aruid,u64 pid,u64 program):
    aruid_(aruid),pid_(pid),botw_compat_(program==BotwProgram) {
    // A private clone prevents the sampling thread from sharing the server's IPC session.
    status_=serviceClone(&sensor_root,&sensor_service_);
    if(R_FAILED(status_)) return;
    // Keep an independent handle to the SAME registered resource. Creating another
    // resource for this ARUID is rejected by HID with0x82CCA and aborts game startup.
    if(client_resource->object_id) {
        Handle retained=INVALID_HANDLE;
        status_=cmifCopyFromCurrentDomain(client_resource->session,client_resource->object_id,&retained);
        if(R_SUCCEEDED(status_)) serviceCreateNonDomainSubservice(&applet_,client_resource,retained);
    } else status_=serviceClone(client_resource,&applet_);
    if(R_FAILED(status_)) return;
    Handle handle=INVALID_HANDLE;
    status_=serviceDispatch(&applet_,0,.out_handle_attrs={SfOutHandleAttr_HipcCopy},.out_handles=&handle,);
    if(R_FAILED(status_)) return;
    shmemLoadRemote(&real_,handle,MemorySize,Perm_R);
    status_=shmemMap(&real_);
    if(R_FAILED(status_)) return;
    memset(shmemGetAddr(&fake),0,MemorySize);
    mirror_view(static_cast<const HidSharedMemory *>(shmemGetAddr(&real_)));
}
HidSharedMemoryEntry::~HidSharedMemoryEntry() { Retire(); }
void HidSharedMemoryEntry::Retire() {
    if(retired_) return;
    retired_=true; requested_=false;
    StopSensor();
    close_memory(real_);
    if(serviceIsActive(&applet_)) serviceClose(&applet_);
    // A clone shares domain objects. Closing its root object would also invalidate the game.
    if(sensor_service_.session) svcCloseHandle(sensor_service_.session);
    sensor_service_={};
}
const SharedMemory &HidSharedMemoryEntry::GetSharedMemoryHandle() const { return fake; }
Result HidSharedMemoryEntry::SensorCommand(u32 cmd,const void *data,u32 size,u32 handles,const Handle *in_handles) {
    return tagged(sensor_service_,pid_,cmd,data,size,handles,in_handles);
}
void HidSharedMemoryEntry::StartSensor() {
    const u64 now=now_ns();
    const bool reclaiming=botw_reclaim_pending_;
    if (started_ || game_registered_ || sensor_poisoned || now<retry_ns_) return;
    retry_ns_=now+1000000000ULL; // avoid retrying refused HID commands at sampling frequency
    if (initialized_) {
        const Result rc=SensorCommand(304,&aruid_,sizeof(aruid_));
        started_=R_SUCCEEDED(rc);
        if (!started_) StopSensor();
        if (reclaiming && started_) {
            botw_reclaim_pending_=false;
            botw_reclaimed_=true;
        }
        return;
    }
    if (sensor_slot_<0) sensor_slot_=claim_sensor_memory();
    if (sensor_slot_<0) return;
    auto &memory=sensor_memory[sensor_slot_];
    void *buffer=sensor_buffers[sensor_slot_];
    if (!memory.first.handle) {
        const Result rc=tmemCreateFromMemory(&memory.first,buffer,0x1000,Perm_R);
        if (R_FAILED(rc)) return;
    }
    if (!memory.rest.handle) {
        const Result rc=tmemCreateFromMemory(&memory.rest,static_cast<u8 *>(buffer)+0x1000,0x7f000,Perm_None);
        if (R_FAILED(rc)) return;
    }
    const u64 in[3]={aruid_,0x1000,0x7f000};
    const Handle handles[2]={memory.first.handle,memory.rest.handle};
    initialized_=R_SUCCEEDED(SensorCommand(306,in,sizeof(in),2,handles));
    const bool registered=initialized_;
    if(initialized_) started_=R_SUCCEEDED(SensorCommand(304,&aruid_,sizeof(aruid_)));
    if(!started_) StopSensor();
    if (reclaiming && started_) {
        botw_reclaim_pending_=false;
        botw_reclaimed_=true;
    } else if (reclaiming && registered) {
        // Registration replaced the stopped game lease, but start failed and StopSensor
        // finalized it. No late game command may now be mistaken for the bridge owner.
        game_registered_=false;
        botw_probe_can_reclaim_=botw_reclaim_pending_=botw_reclaimed_=false;
        motion_.reset();
    }
}
void HidSharedMemoryEntry::PauseSensor() {
    if (!started_) return;
    SensorCommand(305,&aruid_,sizeof(aruid_));
    gyro::Input input{};
    gyro::Output ignored{};
    const bool have_baseline=ReadSensor(input);
    if (have_baseline) motion_.update(input,now_ns(),ignored);
    started_=false;
    retry_ns_=0;
    motion_.suspend(have_baseline?&input:nullptr);
}
void HidSharedMemoryEntry::StopSensor() {
    if (sensor_poisoned) return; // Keep the failed registration's pages pinned through retirement.
    PauseSensor();
    if(initialized_) {
        const bool finalized_reclaim=botw_reclaimed_;
        const Result rc=SensorCommand(307,&aruid_,sizeof(aruid_));
        initialized_=false;
        if (finalized_reclaim) {
            // This bridge generation no longer exists, so late commands from the game
            // generation it replaced must return to HID instead of receiving synthetic OK.
            game_registered_=false;
            botw_probe_can_reclaim_=botw_reclaim_pending_=botw_reclaimed_=false;
            motion_.reset();
        }
        if(R_FAILED(rc)) {
            sensor_poisoned=true;
            return;
        }
    }
    if(sensor_slot_>=0) { release_sensor_memory(sensor_slot_); sensor_slot_=-1; }
}
bool HidSharedMemoryEntry::ReadSensor(gyro::Input &out) {
    if(!started_ || sensor_slot_<0) return false;
    auto *states=reinterpret_cast<HidSevenSixAxisSensorStates *>(sensor_buffers[sensor_slot_]);
    // A writer may advance while we copy; try once next tick rather than spin on shared memory.
    const u64 tail=__atomic_load_n(&states->header.tail,__ATOMIC_ACQUIRE);
    if(tail>=33 || !__atomic_load_n(&states->header.count,__ATOMIC_ACQUIRE)) return false;
    const auto &slot=states->storage[tail];
    const u64 guard=__atomic_load_n(&slot.sampling_number,__ATOMIC_ACQUIRE);
    HidSevenSixAxisSensorState state; memcpy(&state,&slot.state,sizeof(state));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(guard!=__atomic_load_n(&slot.sampling_number,__ATOMIC_ACQUIRE)) return false;
    out.timestamp=state.timestamp0; out.sample=state.sampling_number; memcpy(out.raw,state.unk_x18,sizeof(out.raw));
    return true;
}
bool HidSharedMemoryEntry::MotionCommand(u64 pid,u32 cmd,const void *data,size_t size,Result native_rc,MotionReply &reply) {
    if (retired_ || pid!=pid_) return false;
    if (!gyro::accept_request(cmd,data,size,aruid_)) return false;
    // Transport failures and malformed native replies always reach the game.
    constexpr u32 HidModule=202;
    if (R_FAILED(native_rc) && R_MODULE(native_rc)!=HidModule) return false;
    if (cmd==66) {
        if (R_FAILED(native_rc)) {
            // Only acknowledge a rejected native start if the virtual device itself can start.
            const auto *real=static_cast<const HidSharedMemory *>(shmemGetAddr(&real_));
            if (!active_handheld(real,now_ns(),last_connected_input_ns_)) return false;
            StartSensor();
            if (!started_) return false;
        }
        if (!requested_) requested_ns_=now_ns();
        requested_=true;
        return R_FAILED(native_rc);
    }
    if (cmd==67) {
        const bool virtual_start=requested_ && started_;
        requested_=false;
        return R_FAILED(native_rc) && virtual_start;
    }
    if (cmd==82 && owned_lifo_ && connected_ && started_) {
        reply.data[0]=at_rest_; reply.size=1;
        return true;
    }
    if (R_SUCCEEDED(native_rc) || !started_) return false;
    const auto *bytes=static_cast<const u8 *>(data);
    switch(cmd) {
        case 68: reply.data[0]=fusion_; reply.size=1; return true;
        case 69: fusion_=(bytes[0]&1); return true;
        case 70: memcpy(fusion_parameters_,bytes+4,8); return true;
        case 71: memcpy(reply.data,fusion_parameters_,8); reply.size=8; return true;
        case 72: fusion_parameters_[0]=.03f; fusion_parameters_[1]=.4f; return true;
        case 79: memcpy(&drift_mode_,bytes+4,4); return true;
        case 80: memcpy(reply.data,&drift_mode_,4); reply.size=4; return true;
        case 81: drift_mode_=1; return true;
        case 83: reply.data[0]=0; reply.size=1; return true;
        default: return false;
    }
}
bool HidSharedMemoryEntry::MatchesConsoleCommand(u64 pid,u32 cmd,u64 aruid) const {
    if (retired_ || pid!=pid_ || aruid!=aruid_) return false;
    // A direct registration owns its pages until 307. Only BOTW needs its
    // start/stop observed to distinguish a probe from a real consumer.
    return cmd==306 || cmd==307 || (botw_compat_ && (cmd==304 || cmd==305));
}
bool HidSharedMemoryEntry::BeforeConsoleCommand(u64 pid,u32 cmd,u64 aruid,bool &probe_candidate) {
    if (!MatchesConsoleCommand(pid,cmd,aruid)) return false;
    if (cmd==306) {
        if (sensor_slot_>=0 && !sensor_poisoned) {
            // HID can keep the old pages if a game replaces our registration before our 307.
            // The manager holds its lock until the real game request has returned.
            const bool running_fallback=botw_compat_ && requested_ && started_;
            const bool replacing_reclaimed=botw_reclaimed_;
            StopSensor();
            probe_candidate=running_fallback && !sensor_poisoned;
            // A rejected replacement leaves the game's previously finalized probe unchanged.
            // Re-arm its late-command guard when the worker next starts the fallback.
            if (replacing_reclaimed && !sensor_poisoned) botw_reclaim_pending_=true;
            retry_ns_=0;
        }
        return false;
    }
    if (!botw_compat_) return false;
    // A pending reclaim already sent 307 for the game's probe. Once reclaimed,
    // late 304/305/307 must not touch our registration, even after another 307.
    return botw_reclaimed_ || (botw_reclaim_pending_ && cmd==307);
}
void HidSharedMemoryEntry::AfterConsoleCommand(u64 pid,u32 cmd,u64 aruid,Result rc,Service *forward,bool probe_candidate) {
    if (R_FAILED(rc) || !MatchesConsoleCommand(pid,cmd,aruid)) return;
    if (cmd==306) {
        // Every successful game registration is the current physical owner, including a
        // registration made before cmd66 and one replacing an older stopped game lease.
        // Only the generation that displaced a running bridge may use the BOTW probe reclaim.
        game_registered_=true;
        botw_probe_can_reclaim_=probe_candidate;
        botw_reclaim_pending_=botw_reclaimed_=false;
    } else if (cmd==304 && game_registered_) {
        // A genuine start makes this a direct consumer, even after a subsequent stop.
        botw_probe_can_reclaim_=false;
    } else if (cmd==305 && game_registered_ && botw_probe_can_reclaim_) {
        // BOTW's observed init-stop probe never consumes the direct ring. Finalize that
        // stopped generation before registering fresh bridge transfer pages; otherwise
        // HID retains an unfinished registration across game teardown.
        const Result finalize_rc=tagged(*forward,pid_,307,&aruid_,sizeof(aruid_));
        if (R_FAILED(finalize_rc)) return;
        game_registered_=false;
        botw_probe_can_reclaim_=false;
        botw_reclaim_pending_=true;
        retry_ns_=0;
        motion_.reset();
    } else if (cmd==307 && game_registered_) {
        game_registered_=false;
        botw_probe_can_reclaim_=botw_reclaim_pending_=botw_reclaimed_=false;
        retry_ns_=0;
        motion_.reset();
    }
}
void HidSharedMemoryEntry::Tick() {
    const u64 now=now_ns();
    const auto *real=static_cast<const HidSharedMemory *>(shmemGetAddr(&real_));
    const bool handheld_active=active_handheld(real,now,last_connected_input_ns_);
    if (!requested_ || !handheld_active) {
        // Leave sampling once per transition. A rejected native start can have
        // started the fallback in command 66 before its first worker tick.
        if (motion_active_ || started_) {
            PauseSensor();
            if (owned_lifo_) gyro::empty(motion_lifo());
            owned_lifo_=connected_=motion_active_=false;
            native_={};
            motion_.suspend();
        }
        mirror_view(real);
        return;
    }

    motion_active_=true;
    gyro::Output output{};
    const auto &handheld=real->npad.entries[8].internal_state.handheld_six_axis_sensor_lifo;
    const bool advanced=read_latest(handheld,output) && native_.observe(output,now);
    mirror_view(real,owned_lifo_);
    if (native_.fresh(now)) {
        if (started_) { PauseSensor(); connected_=false; }
        // After a fallback, keep the sequence already seen by this game monotonic.
        if (advanced && owned_lifo_) {
            output.sampling_number=++sequence_; gyro::append(motion_lifo(),output);
        }
        return;
    }
    if (now-requested_ns_<gyro::StaleNs) return; // let the genuine sensor start first
    if (!started_ && !game_registered_ && !sensor_poisoned && now>=retry_ns_) {
        StartSensor();
    }
    gyro::Input input{};
    if (ReadSensor(input) && motion_.update(input,now,output)) {
        if (!owned_lifo_) {
            auto &l=motion_lifo();
            if (l.header.count && l.header.tail<17) {
                const u64 latest=l.storage[l.header.tail].state.sampling_number;
                if (latest<sequence_) gyro::empty(l);
                else sequence_=latest;
            }
            owned_lifo_=true;
        }
        output.sampling_number=++sequence_;
        gyro::append(motion_lifo(),output);
        connected_=true;
        const float speed2=input.raw[3]*input.raw[3]+input.raw[4]*input.raw[4]+input.raw[5]*input.raw[5];
        at_rest_=speed2<.000025f;
    } else if (owned_lifo_ && !motion_.fresh(now)) {
        if (motion_lifo().header.count &&
            motion_lifo().storage[motion_lifo().header.tail].state.attributes) {
            gyro::Output disconnected{};
            disconnected.sampling_number=++sequence_;
            disconnected.delta_time=5000000;
            gyro::append(motion_lifo(),disconnected); connected_=false;
        }
    }
}
HidSharedMemoryManager &HidSharedMemoryManager::GetHidSharedMemoryManager() { return manager; }
bool HidSharedMemoryManager::ShouldMitm(u64 program) { return gyro::targeted(program) && manager.running_.load(); }
Result HidSharedMemoryManager::Start() {
    build_regions();
    if(!valid_regions()) return MAKERESULT(Module_Libnx,LibnxError_BadInput);
    condvarInit(&view_ready_);
    // Acquire BEFORE installing our MITM; no recursive ShouldMitm on this thread.
    // This independent real root survives the game's domain root closing.
    Result rc=smGetService(&sensor_root,"hid");
    if(R_FAILED(rc)) return rc;
    rc=shmemCreate(&fake,MemorySize,Perm_Rw,Perm_R);
    if(R_SUCCEEDED(rc)) rc=shmemMap(&fake);
    if(R_FAILED(rc)) { close_memory(fake); serviceClose(&sensor_root); return rc; }
    running_.store(true);
    rc=threadCreate(&thread_,[](void *p){static_cast<HidSharedMemoryManager *>(p)->Run();},this,worker_stack,sizeof(worker_stack),38,3);
    if(R_SUCCEEDED(rc)) {
        rc=threadStart(&thread_);
        if(R_FAILED(rc)) threadClose(&thread_);
    }
    if(R_FAILED(rc)) { running_.store(false); close_memory(fake); serviceClose(&sensor_root); }
    return rc;
}
void HidSharedMemoryManager::Stop() {
    if(!running_.exchange(false)) return;
    mutexLock(&lock_); condvarWakeOne(&view_ready_); mutexUnlock(&lock_);
    threadWaitForExit(&thread_); threadClose(&thread_);
    mutexLock(&lock_); owner_.clear(); mutexUnlock(&lock_);
    close_memory(fake); serviceClose(&sensor_root);
}
void HidSharedMemoryManager::PrepareResource(u64 aruid,u64 pid) {
    mutexLock(&lock_);
    if(owner_.current()) owner_.collect(presence(owner_.pid()));
    owner_.prepare_reopen(pid,aruid);
    mutexUnlock(&lock_);
}
void HidSharedMemoryManager::MarkRootSessionClosed(u64 pid) {
    mutexLock(&lock_);
    if(auto entry=owner_.current()) entry->MarkRootSessionClosed(pid);
    mutexUnlock(&lock_);
}
bool HidSharedMemoryManager::ReleaseAfterLastSession(u64 pid) {
    mutexLock(&lock_);
    bool eligible=false;
    {
        auto entry=owner_.current();
        eligible=entry && entry->CanReleaseAfterLastSession(pid);
    }
    const bool released=eligible && owner_.pid()==pid;
    if(released) owner_.clear();
    mutexUnlock(&lock_);
    return released;
}
std::shared_ptr<HidSharedMemoryEntry> HidSharedMemoryManager::CreateIfNotExists(Service *client_resource,u64 aruid,u64 pid,u64 program) {
    if(!ShouldMitm(program)) return nullptr;
    mutexLock(&lock_);
    auto entry=owner_.acquire(pid,aruid,owner_.current()?presence(owner_.pid()):gyro::Presence::Dead,[&] {
        auto next=std::make_shared<HidSharedMemoryEntry>(client_resource,aruid,pid,program);
        if(R_FAILED(next->status())) next.reset();
        return next;
    });
    if (entry) condvarWakeOne(&view_ready_);
    mutexUnlock(&lock_);
    return entry;
}
bool HidSharedMemoryManager::MotionCommand(u64 pid,u32 cmd,const void *data,size_t size,Result native_rc,MotionReply &reply) {
    mutexLock(&lock_);
    auto entry=owner_.current();
    const bool handled=entry && entry->MotionCommand(pid,cmd,data,size,native_rc,reply);
    mutexUnlock(&lock_); return handled;
}
bool HidSharedMemoryManager::BeginConsoleCommand(u64 pid,u32 cmd,u64 aruid,bool &handled,bool &probe_candidate) {
    handled=false;
    mutexLock(&lock_);
    auto entry=owner_.current();
    if (!entry || !entry->MatchesConsoleCommand(pid,cmd,aruid)) {
        mutexUnlock(&lock_);
        return false;
    }
    handled=entry->BeforeConsoleCommand(pid,cmd,aruid,probe_candidate);
    if (handled) {
        mutexUnlock(&lock_);
        return false;
    }
    // Keep the same lock through the ownership-changing HID request and its state update.
    // This prevents the sampling worker from registering or starting another generation in
    // the gap between the real service accepting the game command and our observing it.
    return true;
}
void HidSharedMemoryManager::EndConsoleCommand(u64 pid,u32 cmd,u64 aruid,Result rc,Service *forward,bool probe_candidate) {
    if(auto entry=owner_.current()) entry->AfterConsoleCommand(pid,cmd,aruid,rc,forward,probe_candidate);
    mutexUnlock(&lock_);
}
void HidSharedMemoryManager::Run() {
    u64 last_collect=0;
    while(running_.load()) {
        mutexLock(&lock_);
        while (running_.load() && !owner_.current()) condvarWait(&view_ready_,&lock_);
        if (!running_.load()) { mutexUnlock(&lock_); break; }
        const u64 start=now_ns();
        if(start-last_collect>=100000000ULL) {
            last_collect=start;
            owner_.collect(presence(owner_.pid()));
        }
        // Retire() tears down the mappings even if a session still holds a shared_ptr.
        // Keep the same lock through the last read and through teardown.
        if (auto entry=owner_.current()) entry->Tick();
        mutexUnlock(&lock_);
        u64 elapsed=now_ns()-start;
        svcSleepThread(elapsed<5000000?5000000-elapsed:1000000);
    }
}
