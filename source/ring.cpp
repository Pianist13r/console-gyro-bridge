#include "ring.hpp"
namespace gyro {
bool mirror_ring(void *destination,const void *source,const RingLayout &l,void *scratch,size_t scratch_size,void (*hook)(void *),void *context,RingResult *result) {
    auto reject=[&](RingResult why) { if(result) *result=why; return false; };
    if(result) *result=RingResult::Published;
    const uintptr_t addresses=reinterpret_cast<uintptr_t>(destination) |
                              reinterpret_cast<uintptr_t>(source) | reinterpret_cast<uintptr_t>(scratch);
    if (!destination || !source || !scratch || (addresses & 7) ||
        l.size>scratch_size || l.size<sizeof(Header) || l.capacity<2 ||
        l.stride<16 || (l.stride|l.state_offset|l.sample_offset)%8 ||
        l.state_offset<8 || l.state_offset>l.stride-8 || l.sample_offset>l.stride-l.state_offset-8 ||
        (l.size-sizeof(Header))%l.stride || (l.size-sizeof(Header))/l.stride!=l.capacity)
        return reject(RingResult::Layout);
    const auto *src=static_cast<const unsigned char *>(source);
    auto *dst=static_cast<unsigned char *>(destination); auto *copy=static_cast<unsigned char *>(scratch);
    const auto &sh=*reinterpret_cast<const Header *>(src);
    const uint64_t tail=__atomic_load_n(&sh.tail,__ATOMIC_ACQUIRE);
    const uint64_t count=__atomic_load_n(&sh.count,__ATOMIC_ACQUIRE);
    if(count>l.capacity || (count && tail>=l.capacity)) return reject(RingResult::Header);
    if(hook) hook(context); // deterministic race injection in host tests; null on device
    auto &dh=*reinterpret_cast<Header *>(dst);
    uint64_t newest=0;
    for(uint64_t j=0;j<count;j++) {
        const size_t index=(tail+l.capacity-j)%l.capacity;
        const size_t offset=sizeof(Header)+index*l.stride;
        const auto *guard=reinterpret_cast<const uint64_t *>(src+offset);
        uint64_t before=__atomic_load_n(guard,__ATOMIC_ACQUIRE);
        if(before&1) return reject(RingResult::Changed);
        std::memcpy(copy+offset,src+offset,l.stride);
        uint64_t inner; std::memcpy(&inner,copy+offset+l.state_offset+l.sample_offset,8);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if(before!=__atomic_load_n(guard,__ATOMIC_RELAXED)) return reject(RingResult::Changed);
        if (j==0) {
            newest=inner;
            // HID appends immutable samples. An identical latest record and history
            // length mean the unchanged native ring already exists in the game view.
            const uint64_t published=count<l.capacity ? count : l.capacity-1;
            if (dh.count==published && dh.tail<l.capacity &&
                !std::memcmp(dst+sizeof(Header)+dh.tail*l.stride,copy+offset,l.stride))
                return true;
        } else if(newest<j || inner!=newest-j) return reject(RingResult::Sequence);
    }
    if(!count) {
        if (dh.count) __atomic_store_n(&dh.count,0,__ATOMIC_RELEASE);
        if (dh.buffer_count!=l.capacity) __atomic_store_n(&dh.buffer_count,l.capacity,__ATOMIC_RELEASE);
        return true;
    }
    auto clear=[&]() { __atomic_store_n(&dh.count,0,__ATOMIC_RELEASE); __atomic_store_n(&dh.tail,0,__ATOMIC_RELEASE); };
    if(dh.count>=l.capacity || dh.tail>=l.capacity) clear();
    uint64_t previous=0;
    if(dh.count) {
        previous=__atomic_load_n(reinterpret_cast<uint64_t *>(dst+sizeof(Header)+dh.tail*l.stride+l.state_offset+l.sample_offset),__ATOMIC_ACQUIRE);
        const uint64_t oldest=newest-count+1;
        if(newest<previous || (oldest>previous && oldest-previous>1)) clear();
    }
    __atomic_store_n(&dh.buffer_count,l.capacity,__ATOMIC_RELEASE);
    for(uint64_t j=count;j>0;--j) {
        const size_t index=(tail+l.capacity-(j-1))%l.capacity;
        const unsigned char *entry=copy+sizeof(Header)+index*l.stride;
        uint64_t sample; std::memcpy(&sample,entry+l.state_offset+l.sample_offset,8);
        if(dh.count && sample<=previous) continue;
        const uint64_t next=(dh.tail+1)%l.capacity;
        unsigned char *target=dst+sizeof(Header)+next*l.stride;
        auto *guard=reinterpret_cast<uint64_t *>(target);
        // Preserve the stable native synchronization counter verbatim. It is
        //2*sample on measured HOS23.5, not interchangeable with the inner sample.
        uint64_t completed; std::memcpy(&completed,entry,sizeof(completed));
        publish_state(*guard,target+l.state_offset,entry+l.state_offset,l.stride-l.state_offset,
                      l.sample_offset,sample,completed);
        __atomic_store_n(&dh.tail,next,__ATOMIC_RELEASE);
        if(dh.count<l.capacity-1) __atomic_store_n(&dh.count,dh.count+1,__ATOMIC_RELEASE);
        previous=sample;
    }
    return true;
}
}
