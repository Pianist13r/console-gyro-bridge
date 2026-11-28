#include "ring.hpp"
#include <cassert>
#include <cstdio>
using namespace gyro;

// Native publication contract observed on OLED/HOS23.5 and independently fixed
// for SDK20 BotW/TotK by Citron/Eden (links in UPSTREAM.md). This is a contract
// regression, not a claim to execute Zelda's SDK binary on the host.
bool compatible(const Lifo &l) {
    if(l.header.buffer_count!=17 || l.header.count>16 || l.header.tail>=17) return false;
    for(uint64_t j=0;j<l.header.count;j++) {
        const auto &s=l.storage[(l.header.tail+17-j)%17];
        if(s.guard!=s.state.sampling_number*2) return false;
        if(j && s.state.sampling_number+1!=l.storage[(l.header.tail+18-j)%17].state.sampling_number) return false;
    }
    return true;
}
Lifo native_fixture(uint64_t newest,uint64_t count) {
    Lifo l{}; l.header={0,17,newest%17,count};
    for(uint64_t j=0;j<count;j++) {
        auto &s=l.storage[(l.header.tail+17-j)%17];
        s.state.sampling_number=newest-j; s.guard=2*(newest-j);
        s.state.angular_velocity[0]=float(newest-j);
    }
    return l;
}
int main() {
    // Exact shape of the inactive NPAD common ring from the capture: its inner
    // sampling field is at offset0, unlike the six-axis field at offset8.
    struct PadState { uint64_t sample,buttons; int32_t sticks[4]; uint32_t attributes,padding; };
    struct PadStorage { uint64_t guard; PadState state; };
    struct PadLifo { Header header; PadStorage storage[17]; };
    static_assert(sizeof(PadLifo)==0x350);
    PadLifo pad{},pad_copy{}; pad.header={0,17,2,2};
    pad.storage[1]={2,{1,0,{0,0,0,0},0,0}};
    pad.storage[2]={4,{2,0,{0,0,0,0},0,0}};
    const RingLayout pad_layout{0,sizeof(PadLifo),17,sizeof(PadStorage),offsetof(PadStorage,state),offsetof(PadState,sample)};
    alignas(8) unsigned char pad_scratch[sizeof(PadLifo)];
    assert(mirror_ring(&pad_copy,&pad,pad_layout,pad_scratch,sizeof(pad_scratch)));
    assert(pad_copy.header.count==2);
    assert(pad_copy.storage[1].guard==2 && pad_copy.storage[1].state.sample==1);
    assert(pad_copy.storage[2].guard==4 && pad_copy.storage[2].state.sample==2);
    auto frozen=pad_copy;
    assert(mirror_ring(&pad_copy,&pad,pad_layout,pad_scratch,sizeof(pad_scratch)));
    assert(!std::memcmp(&frozen,&pad_copy,sizeof(pad_copy)));
    const RingLayout layout{0,sizeof(Lifo),17,sizeof(Storage),offsetof(Storage,state),offsetof(Output,sampling_number)};
    alignas(8) unsigned char scratch[sizeof(Lifo)];
    Lifo dst{},src=native_fixture(1004,16);
    assert(compatible(src));
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(compatible(dst)); // old publisher writes1004 where native writes2008
    src=native_fixture(1005,16);
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(compatible(dst)); // reserve one slot instead of advertising17 valid entries
    assert(dst.storage[dst.header.tail].state.sampling_number==1005);
    for(uint64_t n=1006;n<1050;n++) {
        src=native_fixture(n,16);
        assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
        assert(compatible(dst));
        assert(dst.storage[dst.header.tail].state.sampling_number==n);
    }
    // Inactive rings can retain a single odd sample indefinitely. It must still
    // expose a completed (even) synchronization number, including after resets.
    src=native_fixture(1,1);
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(compatible(dst) && dst.header.count==1);
    Lifo synthetic{}; empty(synthetic);
    for(uint64_t n=1;n<200;n++) {
        Output s{}; s.sampling_number=n; append(synthetic,s);
        assert(compatible(synthetic));
    }
    // A pause/reset keeps sample progression separate from its doubled guard.
    const auto resume_sample=synthetic.storage[synthetic.header.tail].state.sampling_number;
    empty(synthetic); Output resumed{}; resumed.sampling_number=resume_sample+1;
    append(synthetic,resumed); assert(compatible(synthetic));
    puts("HID native contract: doubled guards, spare slot, inactive/reset/resume samples passed");
}
