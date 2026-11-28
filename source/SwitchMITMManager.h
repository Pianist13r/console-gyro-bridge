#pragma once
#include <switch.h>
#include <memory>
#include <atomic>
#include "motion.hpp"
#include "owner.hpp"
Result CreateClientAppletResource(Service *hid,u64 aruid,u64 pid,Service *out);
struct MotionReply { unsigned char data[16]{}; size_t size=0; };
class HidSharedMemoryEntry {
public:
    HidSharedMemoryEntry(Service *client_resource,u64 aruid,u64 pid,u64 program);
    ~HidSharedMemoryEntry();
    const SharedMemory &GetSharedMemoryHandle() const;
    void Retire();
    Result status() const { return status_; }
    bool MotionCommand(u64 pid,u32 cmd,const void *data,size_t size,Result native_rc,MotionReply &reply);
    bool MatchesConsoleCommand(u64 pid,u32 cmd,u64 aruid) const;
    bool BeforeConsoleCommand(u64 pid,u32 cmd,u64 aruid,bool &probe_candidate);
    void AfterConsoleCommand(u64 pid,u32 cmd,u64 aruid,Result rc,Service *forward,bool probe_candidate);
    void MarkRootSessionClosed(u64 pid) { if(pid==pid_) root_session_closed_=true; }
    bool CanReleaseAfterLastSession(u64 pid) const {
        return pid==pid_ && root_session_closed_ && botw_compat_ && botw_reclaimed_;
    }
    void Tick();
private:
    Result SensorCommand(u32 command,const void *data,u32 size,u32 handles=0,const Handle *in_handles=nullptr);
    void PauseSensor();
    void StopSensor();
    void StartSensor();
    bool ReadSensor(gyro::Input &out);
    u64 aruid_,pid_;
    Service applet_{},sensor_service_{};
    SharedMemory real_{};
    Result status_=0;
    int sensor_slot_=-1;
    bool retired_=false;
    bool requested_=false, motion_active_=false, at_rest_=true;
    bool initialized_=false, started_=false, owned_lifo_=false, connected_=false;
    u64 retry_ns_=0, sequence_=0, requested_ns_=0, last_connected_input_ns_=0;
    bool botw_compat_=false, game_registered_=false;
    bool botw_probe_can_reclaim_=false, botw_reclaim_pending_=false, botw_reclaimed_=false;
    bool root_session_closed_=false;
    gyro::NativeStream native_;
    gyro::Motion motion_;
    // Last set options roundtrip to the game; console fusion itself is not retuned.
    bool fusion_=true; float fusion_parameters_[2]{.03f,.4f}; u32 drift_mode_=1;
};
class HidSharedMemoryManager {
public:
    static HidSharedMemoryManager &GetHidSharedMemoryManager();
    static bool ShouldMitm(u64 program);
    Result Start();
    void Stop();
    void PrepareResource(u64 aruid,u64 pid);
    std::shared_ptr<HidSharedMemoryEntry> CreateIfNotExists(Service *client_resource,u64 aruid,u64 pid,u64 program);
    bool MotionCommand(u64 pid,u32 cmd,const void *data,size_t size,Result native_rc,MotionReply &reply);
    bool BeginConsoleCommand(u64 pid,u32 cmd,u64 aruid,bool &handled,bool &probe_candidate);
    void EndConsoleCommand(u64 pid,u32 cmd,u64 aruid,Result rc,Service *forward,bool probe_candidate);
    void MarkRootSessionClosed(u64 pid);
    bool ReleaseAfterLastSession(u64 pid);
    void Run();
private:
    Thread thread_{}; Mutex lock_{}; CondVar view_ready_{}; gyro::ViewOwner<HidSharedMemoryEntry> owner_;
    std::atomic<bool> running_{false};
};
