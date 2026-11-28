#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace gyro {
enum class Presence { Alive, Dead, Unknown };
inline Presence process_presence(uint64_t pid,const uint64_t *pids,int count,size_t capacity,bool success) {
    if(!success || count<0) return Presence::Unknown;
    const size_t available=static_cast<size_t>(count)<capacity?static_cast<size_t>(count):capacity;
    for(size_t i=0;i<available;i++) if(pids[i]==pid) return Presence::Alive;
    return static_cast<size_t>(count)<capacity?Presence::Dead:Presence::Unknown;
}
// Access is serialized by the manager mutex, including Tick and Retire.
// Client sessions may retain references, but only a live process owns the data plane.
template<class T> class ViewOwner {
public:
    std::shared_ptr<T> current() const { return view_; }
    uint64_t pid() const { return pid_; }
    bool matches(uint64_t pid,uint64_t aruid) const { return view_ && pid_==pid && aruid_==aruid; }
    template<class Factory> std::shared_ptr<T> acquire(uint64_t pid,uint64_t aruid,Presence previous,Factory factory) {
        if(matches(pid,aruid)) return view_;
        collect(previous);
        if(view_) return nullptr;
        auto next=factory();
        if(next) { view_=std::move(next); pid_=pid; aruid_=aruid; }
        return view_;
    }
    void collect(Presence previous) { if(previous==Presence::Dead) clear(); }
    // No client resource remains; release our retained native registration before a
    // same-process reinitialization. A mapped view is otherwise kept until process exit.
    bool prepare_reopen(uint64_t pid,uint64_t aruid) {
        if(!matches(pid,aruid) || view_.use_count()!=1) return false;
        clear(); return true;
    }
    void clear() { if(view_) { view_->Retire(); view_.reset(); } pid_=aruid_=0; }
private:
    uint64_t pid_=0, aruid_=0;
    std::shared_ptr<T> view_;
};
}
