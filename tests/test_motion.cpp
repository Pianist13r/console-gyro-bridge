#include "motion.hpp"
#include <cassert>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace gyro;
static bool close(float a, float b) { return std::abs(a-b)<1e-5f; }
int main() {
    assert(targeted(0x01009040091E0000ULL));
    // An arbitrary different game and secondary program must not require a rebuild.
    assert(targeted(0x01002C0008E52000ULL));
    assert(targeted(0x01009040091E0001ULL));
    assert(targeted(0x0100000000010000ULL));
    assert(targeted(0x01FFFFFFFFFFFFFFULL));
    assert(!targeted(0x010000000000FFFFULL));
    assert(!targeted(0x0200000000000000ULL));
    assert(!targeted(ModuleProgram)); assert(!targeted(0x0100000000001000ULL));
    for(uint64_t id=0;id<0x10000;id++) assert(!targeted(0x0100000000000000ULL+id));
    assert(handheld_handle(0x22004)); // public Handheld ID is 0x20, not memory slot 8
    for (uint32_t s=0; s<256; ++s) for(uint32_t p=0;p<256;++p)
        assert(handheld_handle(s|(p<<8)|0x20000) == (s==4 && p==0x20));
    assert(!handheld_handle(0x1022004)); assert(!handheld_handle(0x12004));
    assert(!handheld_handle(0x20804));
    for(uint32_t cmd: {66u,67u,68u,69u,70u,71u,72u,79u,80u,81u,82u,83u}) {
        unsigned char in[24]{}; uint32_t handle=0x22004; uint64_t aruid=12345;
        const size_t handle_offset=cmd==69?4:0, aruid_offset=cmd==70?16:8, length=aruid_offset+8;
        memcpy(in+handle_offset,&handle,4); memcpy(in+aruid_offset,&aruid,8);
        assert(accept_request(cmd,in,length,aruid));
        assert(!accept_request(cmd,in,length,aruid+1));
        for(size_t n=0;n<length;n++) assert(!accept_request(cmd,in,n,aruid));
        in[handle_offset+1]=0; assert(!accept_request(cmd,in,length,aruid));
    }
    assert(!accept_request(74,nullptr,0,0));
    NativeStream native;
    Output physical{};
    physical.attributes=1;
    physical.acceleration[2]=-1; // stationary hardware still measures gravity
    physical.sampling_number=42;
    assert(!native.observe(physical,0)); // a leftover record is not a live sensor
    assert(!native.observe(physical,5000000));
    ++physical.sampling_number;
    assert(!native.observe(physical,10000000)); // a changing counter plus fixed gravity is ambiguous
    ++physical.sampling_number; physical.acceleration[0]=.003f;
    assert(native.observe(physical,15000000) && native.fresh(15000000+StaleNs));
    assert(!native.observe(physical,20000000)); // same sample, no duplicate publication
    assert(!native.fresh(15000001+StaleNs));
    ++physical.sampling_number; physical.attributes=0;
    assert(!native.observe(physical,70000000)); // disconnected samples may keep advancing
    physical.attributes=1; physical.acceleration[0]=0; physical.acceleration[2]=0; ++physical.sampling_number;
    assert(!native.observe(physical,80000000)); // connected placeholder, no sensor data
    physical.acceleration[2]=-1; physical.sampling_number=1;
    assert(!native.observe(physical,90000000)); // reconnect with reset hardware sequence
    physical.sampling_number=2; physical.angular_velocity[1]=.1f;
    assert(native.observe(physical,95000000));
    // A measured OLED pose: its absolute quaternion and accelerometer describe the
    // same gravity vector. Zelda validates this relationship before using motion.
    Motion measured; Output measured_out{};
    Input measured_in{150245000000ULL,150245,{.00689823553f,-.995130539f,-.0358886719f,
        .0052005183f,.0000822265356f,.00055689906f,
        .674281776f,-.172870502f,-.182736486f,.694310606f}};
    assert(measured.update(measured_in,0,measured_out));
    for (int i=0;i<3;i++)
        assert(std::abs(measured_out.acceleration[i]+measured_out.direction[i][2])<.02f);
    Motion m; Output o{};
    Input a{1000000000, 0, {0,0,-1,0,0,0,0,0,0,1}};
    assert(!m.fresh(0)); assert(m.update(a,100,o));
    assert(o.sampling_number==1 && o.attributes==1 && close(o.acceleration[2],-1));
    for(int i=0;i<3;i++) for(int j=0;j<3;j++) assert(close(o.direction[i][j],i==j?1:0));
    assert(!m.update(a,200,o)); // duplicates must not make a stale stream look fresh
    assert(m.fresh(100+StaleNs)); assert(!m.fresh(101+StaleNs));
    a.sample=1; a.timestamp+=5000000; a.raw[3]=.25f;
    const float h=std::sqrt(.5f); a.raw[6]=h; a.raw[9]=h;
    assert(m.update(a,5000100,o));
    assert(close(o.angular_velocity[0],.25f)); // turns/s, NO 2pi gain in the game payload
    assert(close(o.angle[0],.000625f));
    assert(close(o.direction[1][2],1) && close(o.direction[2][1],-1));
    assert(o.delta_time==5000000 && o.sampling_number==2);
    a.sample=20; a.timestamp+=5000000;
    assert(m.update(a,10000100,o) && o.sampling_number==3); // missing console samples, consecutive game sequence
    a.sample++; a.timestamp+=5000000; a.raw[0]=std::numeric_limits<float>::quiet_NaN();
    assert(!m.update(a,15000100,o)); a.raw[0]=0;
    a.raw[9]=0; a.raw[6]=0; assert(!m.update(a,15000100,o));
    a.raw[9]=1; a.timestamp=1; assert(!m.update(a,15000100,o));
    // A long focus/sleep gap resets angle integration but keeps the sensor's absolute pose.
    a.timestamp=2000000000; assert(m.update(a,1000000100,o)); assert(close(o.angle[0],0));
    assert(o.sampling_number==4);
    m.suspend(); assert(!m.fresh(1000000100));
    assert(!m.update(a,1000000200,o)); // paused buffer must not be relabelled as a new sample
    a.timestamp+=5000000; a.sample++;
    assert(m.update(a,1005000100,o));
    // HID can restart either producer counter independently after 305/304. A
    // deliberate suspend must accept the first changed sample without replaying
    // the exact pre-pause snapshot.
    const Input before_partial_reset{1000000000,100,{0,0,-1,0,0,0,0,0,0,1}};
    Motion sample_reset; assert(sample_reset.update(before_partial_reset,0,o)); sample_reset.suspend();
    assert(!sample_reset.update(before_partial_reset,1,o));
    auto after_sample_reset=before_partial_reset;
    after_sample_reset.sample=1; after_sample_reset.timestamp+=5000000;
    assert(sample_reset.update(after_sample_reset,5000000,o));
    sample_reset.suspend();
    auto second_resume=after_sample_reset;
    second_resume.sample++; second_resume.timestamp=1;
    assert(sample_reset.update(second_resume,10000000,o));
    Motion frozen_stop; assert(frozen_stop.update(before_partial_reset,0,o));
    auto observed_at_stop=before_partial_reset;
    observed_at_stop.sample=1; observed_at_stop.timestamp=3;
    assert(!frozen_stop.update(observed_at_stop,1,o));
    frozen_stop.suspend(&observed_at_stop);
    assert(!frozen_stop.update(observed_at_stop,5000000,o));
    observed_at_stop.timestamp+=5000000;
    assert(frozen_stop.update(observed_at_stop,10000000,o));
    Motion timestamp_reset; assert(timestamp_reset.update(before_partial_reset,0,o)); timestamp_reset.suspend();
    assert(!timestamp_reset.update(before_partial_reset,1,o));
    auto after_timestamp_reset=before_partial_reset;
    after_timestamp_reset.sample++; after_timestamp_reset.timestamp=1;
    assert(timestamp_reset.update(after_timestamp_reset,5000000,o));
    // An uninterrupted tick loop can span sleep while HID resets its counters.
    for (bool reset_sample : {false, true}) {
        Motion passive;
        auto previous=before_partial_reset;
        assert(passive.update(previous,0,o));
        auto restarted=previous;
        restarted.sample=reset_sample ? 1 : previous.sample+1;
        restarted.timestamp=reset_sample ? previous.timestamp+5000000 : 1;
        assert(!passive.update(restarted,5000000,o));
        assert(!passive.update(restarted,StaleNs+1,o));
        assert(!passive.fresh(StaleNs+1));
        assert(!passive.update(restarted,StaleNs+5000000,o));
        auto older=restarted;
        --older.sample; --older.timestamp;
        assert(!passive.update(older,StaleNs+6000000,o));
        assert(!passive.update(restarted,StaleNs+7000000,o));
        restarted.sample++;
        restarted.timestamp+=5000000;
        restarted.raw[3]=-.25f;
        assert(passive.update(restarted,StaleNs+10000000,o));
        assert(o.sampling_number==2 && o.delta_time==5000000 && close(o.angle[0],0));
        assert(close(o.angular_velocity[0],-.25f));
    }
    Motion changing_reset;
    assert(changing_reset.update(before_partial_reset,0,o));
    auto uncertain=before_partial_reset;
    uncertain.sample=2; uncertain.timestamp+=5000000;
    assert(!changing_reset.update(uncertain,StaleNs+1,o));
    uncertain.sample=1; uncertain.timestamp=4;
    assert(!changing_reset.update(uncertain,StaleNs+2,o));
    assert(!changing_reset.update(before_partial_reset,StaleNs+3,o));
    uncertain.sample++; uncertain.timestamp+=5000000;
    assert(changing_reset.update(uncertain,StaleNs+4,o));
    a.sample=1; a.timestamp=3;
    assert(!m.update(a,1005000200,o));
    assert(m.update(a,1005000200+StaleNs,o) && close(o.angle[0],0));
    m.reset(); assert(!m.fresh(1000000100));
    // Absolute pose survives a reset; q and -q describe the same rotation.
    a.raw[6]=h; a.raw[9]=h; assert(m.update(a,0,o));
    a.timestamp+=5000000; a.sample++; a.raw[6]=-h; a.raw[9]=-h;
    assert(m.update(a,5000000,o));
    assert(close(o.direction[1][2],1) && close(o.direction[2][1],-1));
    for(int axis=0;axis<3;axis++) {
        Motion rot; Input pose{1,1,{0,0,-1,0,0,0,0,0,0,1}};
        assert(rot.update(pose,0,o)); pose.timestamp=5000001; pose.sample=2;
        pose.raw[6+axis]=h; pose.raw[9]=h; assert(rot.update(pose,5000000,o));
        // A quarter turn: orthonormal right-handed rows and selected axis unchanged.
        for(int i=0;i<3;i++) for(int j=0;j<3;j++) {
            float dot=0; for(int k=0;k<3;k++) dot+=o.direction[i][k]*o.direction[j][k];
            assert(close(dot,i==j?1:0));
        }
        assert(close(o.direction[axis][axis],1));
    }
    puts("motion: target, handles, physical units, pose, stale/invalid samples and sequencing passed");
}
