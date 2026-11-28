#include "motion.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace gyro {
// Official application range; system applets/modules lie below it.
bool targeted(uint64_t program) { return program>=0x0100000000010000ULL && program<=0x01FFFFFFFFFFFFFFULL; }
bool handheld_handle(uint32_t handle) { return handle == HandheldHandle; }
bool accept_request(uint32_t cmd,const void *data,size_t size,uint64_t aruid) {
    switch(cmd) { case 66: case 67: case 68: case 69: case 70: case 71: case 72:
        case 79: case 80: case 81: case 82: case 83: break; default: return false; }
    const size_t handle_offset=cmd==69?4:0, aruid_offset=cmd==70?16:8;
    if(!data || size<aruid_offset+8) return false;
    auto bytes=static_cast<const unsigned char *>(data);
    uint32_t handle; uint64_t request_aruid;
    std::memcpy(&handle,bytes+handle_offset,4); std::memcpy(&request_aruid,bytes+aruid_offset,8);
    return handheld_handle(handle) && request_aruid==aruid;
}
bool NativeStream::observe(const Output &state, uint64_t now) {
    bool signal=false;
    for (unsigned i=0;i<3;++i) {
        if (!std::isfinite(state.acceleration[i]) || !std::isfinite(state.angular_velocity[i])) return false;
        signal |= state.acceleration[i]!=0 || state.angular_velocity[i]!=0;
    }
    if (!(state.attributes & 1) || !signal) {
        seen_=live_=false;
        return false;
    }
    if (seen_ && sample_==state.sampling_number) return false;
    const bool advancing=seen_ && state.sampling_number>sample_ && now>=changed_ &&
                         now-changed_<=StaleNs;
    const bool rotating=state.angular_velocity[0]!=0 || state.angular_velocity[1]!=0 ||
                        state.angular_velocity[2]!=0;
    const bool changed_pose=!std::equal(previous_acceleration_,previous_acceleration_+3,state.acceleration);
    live_=advancing && (live_ || rotating || changed_pose);
    std::copy_n(state.acceleration,3,previous_acceleration_);
    seen_=true;
    sample_=state.sampling_number;
    changed_=now;
    return live_;
}
bool NativeStream::fresh(uint64_t now) const {
    return live_ && now>=changed_ && now-changed_<=StaleNs;
}
bool Motion::fresh(uint64_t now) const { return have_ && now>=received_ && now-received_<=StaleNs; }
void Motion::reset() { *this = Motion{}; }
void Motion::suspend(const Input *baseline) {
    have_=false;
    confirming_restart_=false;
    if (baseline) {
        seen_=true;
        sample_=baseline->sample;
        timestamp_=baseline->timestamp;
    }
}
bool Motion::update(const Input &in, uint64_t now, Output &out) {
    if (seen_ && (now<received_ || (in.sample==sample_ && in.timestamp==timestamp_))) return false;
    for(float v:in.raw) if(!std::isfinite(v)) return false;
    float norm=0;
    for(int i=6;i<10;i++) norm+=in.raw[i]*in.raw[i];
    if(norm<.81f || norm>1.21f) return false;
    for(int i=0;i<3;i++) if(std::abs(in.raw[i])>32 || std::abs(in.raw[i+3])>20) return false;
    if (seen_ && (in.sample<=sample_ || in.timestamp<=timestamp_)) {
        const bool resumed=!have_;
        const bool stale=now>received_ && now-received_>StaleNs;
        const bool sample_reset=in.sample<sample_, clock_reset=in.timestamp<timestamp_;
        const bool restarted=confirming_restart_
            ? in.sample>candidate_sample_ && in.timestamp>candidate_timestamp_
            : sample_reset && clock_reset;
        if (!resumed && !(stale && restarted)) {
            // A partial reset after a silent gap needs a second advancing pair.
            // Keep the published baseline and ignore repeats or older records
            // from the same candidate stream.
            if (stale && in.sample!=sample_ && in.timestamp!=timestamp_ &&
                (!confirming_restart_ || sample_reset!=(candidate_sample_<sample_) ||
                 clock_reset!=(candidate_timestamp_<timestamp_))) {
                confirming_restart_=true;
                candidate_sample_=in.sample;
                candidate_timestamp_=in.timestamp;
            }
            return false;
        }
        have_=false;
    }
    float q[4];
    for(int i=0;i<4;i++) q[i]=in.raw[6+i]/std::sqrt(norm);
    const uint64_t dt=have_?in.timestamp-timestamp_:5000000;
    const bool continuity=have_ && dt<=StaleNs && fresh(now);
    if(!continuity) {
        std::memset(angle_,0,sizeof(angle_));
    }
    out={};
    out.delta_time=continuity?dt:5000000;
    out.sampling_number=++output_;
    out.attributes=1;
    for(int i=0;i<3;i++) {
        out.acceleration[i]=in.raw[i];
        out.angular_velocity[i]=in.raw[3+i];
        if(continuity) angle_[i]+=.5f*(previous_rate_[i]+in.raw[3+i])*(dt*1e-9f);
        out.angle[i]=angle_[i];
        previous_rate_[i]=in.raw[3+i];
    }
    // The console quaternion is already gravity-referenced. Keep that absolute
    // pose: resetting it to the first sample makes direction disagree with the
    // unchanged accelerometer, which strict readers reject.
    const float x=q[0], y=q[1], z=q[2], w=q[3];
    const float matrix[3][3]={{1-2*(y*y+z*z),2*(x*y+z*w),2*(x*z-y*w)},
                            {2*(x*y-z*w),1-2*(x*x+z*z),2*(y*z+x*w)},
                            {2*(x*z+y*w),2*(y*z-x*w),1-2*(x*x+y*y)}};
    std::memcpy(out.direction,matrix,sizeof(matrix));
    confirming_restart_=false;
    have_=true; seen_=true; sample_=in.sample; timestamp_=in.timestamp; received_=now;
    return true;
}
}
