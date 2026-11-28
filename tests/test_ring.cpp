#include "ring.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <new>
#include <sys/mman.h>
using namespace gyro;
void add(Lifo &l,uint64_t from,uint64_t to) { for(uint64_t i=from;i<=to;i++) { Output s{}; s.sampling_number=i; s.angular_velocity[0]=float(i); append(l,s); } }
void advance(void *p) { add(*static_cast<Lifo *>(p),18,33); }
int main() {
    Lifo src{},dst{}; empty(src); empty(dst); add(src,1,17);
    alignas(8) unsigned char scratch[sizeof(Lifo)];
    RingLayout layout{0,sizeof(Lifo),17,sizeof(Storage),offsetof(Storage,state),offsetof(Output,sampling_number)};
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    const auto old=dst;
    // Source advances after header capture. A raw copy/new header creates a sequence hole.
    const bool copied=mirror_ring(&dst,&src,layout,scratch,sizeof(scratch),advance,&src);
    if(!copied) assert(!memcmp(&old,&dst,sizeof(dst)));
    for(uint64_t j=1;j<dst.header.count;j++)
        assert(dst.storage[(dst.header.tail+17-j)%17].state.sampling_number+1==dst.storage[(dst.header.tail+18-j)%17].state.sampling_number);
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(dst.storage[dst.header.tail].guard==66);
    // Same input must not append duplicate samples.
    auto bad=layout;
    bad.sample_offset=SIZE_MAX;
    assert(!mirror_ring(&dst,&src,bad,scratch,sizeof(scratch)));
    bad=layout; bad.stride=0;
    assert(!mirror_ring(&dst,&src,bad,scratch,sizeof(scratch)));
    bad=layout; bad.capacity=SIZE_MAX;
    assert(!mirror_ring(&dst,&src,bad,scratch,sizeof(scratch)));
    assert(!mirror_ring(&dst,&src,layout,scratch+1,sizeof(scratch)));
    auto unchanged=dst; assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(!memcmp(&unchanged,&dst,sizeof(dst)));
    // A delay longer than the ring history discards the old destination sequence.
    add(src,34,100); assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    for(uint64_t j=0;j<dst.header.count;j++) assert(dst.storage[(dst.header.tail+17-j)%17].guard==2*(100-j));
    // Source synchronization counters need not equal the inner sample sequence (libnx contract).
    for(auto &slot:src.storage) slot.guard+=1000;
    Lifo fresh{};
    assert(mirror_ring(&fresh,&src,layout,scratch,sizeof(scratch)));
    assert(fresh.storage[fresh.header.tail].guard==src.storage[src.header.tail].guard);
    assert(fresh.storage[fresh.header.tail].state.sampling_number==100);
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(dst.storage[dst.header.tail].state.sampling_number==100);
    // A native writer paused while updating must never be published as complete.
    auto before_odd=dst; src.storage[src.header.tail].guard|=1;
    assert(!mirror_ring(&dst,&src,layout,scratch,sizeof(scratch)));
    assert(!memcmp(&before_odd,&dst,sizeof(dst)));
    src.storage[src.header.tail].guard&=~uint64_t(1);
    // A broken inner sample sequence is rejected without altering the destination.
    src.storage[src.header.tail].state.sampling_number=900;
    auto stable=dst; assert(!mirror_ring(&dst,&src,layout,scratch,sizeof(scratch))); assert(!memcmp(&stable,&dst,sizeof(dst)));
    RingResult reason{};
    assert(!mirror_ring(&dst,&src,layout,scratch,sizeof(scratch),nullptr,nullptr,&reason));
    assert(reason==RingResult::Sequence && !memcmp(&stable,&dst,sizeof(dst)));
    src.header.count=18;
    assert(!mirror_ring(&dst,&src,layout,scratch,sizeof(scratch),nullptr,nullptr,&reason));
    assert(reason==RingResult::Header && !memcmp(&stable,&dst,sizeof(dst)));
    empty(src); assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch))); assert(dst.header.count==0);
    assert(mirror_ring(&dst,&src,layout,scratch,sizeof(scratch),nullptr,nullptr,&reason));
    assert(reason==RingResult::Published);
    // A steady empty ring needs no writes, even after it previously carried input.
    void *page=mmap(nullptr,sizeof(Lifo),PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(page!=MAP_FAILED);
    auto &view=*new (page) Lifo{};
    assert(mirror_ring(&view,&src,layout,scratch,sizeof(scratch)));
    assert(view.header.count==0 && view.header.buffer_count==layout.capacity);
    add(src,1,1);
    assert(mirror_ring(&view,&src,layout,scratch,sizeof(scratch)));
    assert(view.header.count==1 && view.storage[view.header.tail].state.angular_velocity[0]==1.f);
    const auto tail=view.header.tail;
    empty(src);
    assert(mirror_ring(&view,&src,layout,scratch,sizeof(scratch)));
    assert(view.header.count==0 && view.header.tail==tail);
    assert(mprotect(page,sizeof(Lifo),PROT_READ)==0);
    assert(mirror_ring(&view,&src,layout,scratch,sizeof(scratch)));
    assert(munmap(page,sizeof(Lifo))==0);
    puts("ring mirror: advancing source, gaps, duplicate/torn samples, empty input passed");
}
