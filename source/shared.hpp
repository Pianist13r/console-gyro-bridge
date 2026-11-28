#pragma once
#include "motion.hpp"
#include <cstring>
namespace gyro {
struct Header { uint64_t unused, buffer_count, tail, count; };
struct Storage { uint64_t guard; Output state; };
struct Lifo { Header header; Storage storage[17]; };
inline void mirror(void *dest, const void *source, size_t size) {
    auto *out = static_cast<uint64_t *>(dest);
    const auto *in = static_cast<const uint64_t *>(source);
    size_t words = size / sizeof(uint64_t);
    // Only the bridge writes the game view. Compare pairs so the normal, unchanged
    // path needs no release store or acquire fence. Read every word, including padding.
    while (words >= 2) {
        words -= 2;
        const uint64_t high = __atomic_load_n(&in[words + 1], __ATOMIC_RELAXED);
        const uint64_t low = __atomic_load_n(&in[words], __ATOMIC_RELAXED);
        const uint64_t old_high = out[words + 1], old_low = out[words];
        if (high == old_high && low == old_low) continue;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (high != old_high) __atomic_store_n(&out[words + 1], high, __ATOMIC_RELEASE);
        if (low != old_low) __atomic_store_n(&out[words], low, __ATOMIC_RELEASE);
    }
    if (words) {
        const uint64_t value = __atomic_load_n(in, __ATOMIC_ACQUIRE);
        if (*out != value) __atomic_store_n(out, value, __ATOMIC_RELEASE);
    }
}
inline void empty(Lifo &lifo) {
    __atomic_store_n(&lifo.header.count,0,__ATOMIC_RELEASE);
    __atomic_store_n(&lifo.header.tail,0,__ATOMIC_RELEASE);
    __atomic_store_n(&lifo.header.buffer_count,17,__ATOMIC_RELEASE);
}
inline void publish_state(uint64_t &guard, void *target, const void *source, size_t size,
                          size_t sample_offset, uint64_t sample, uint64_t completed) {
    auto *out=static_cast<unsigned char *>(target);
    const auto *in=static_cast<const unsigned char *>(source);
    __atomic_store_n(&guard,completed|1,__ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    std::memcpy(out,in,sample_offset);
    const size_t after=sample_offset+sizeof(sample);
    std::memcpy(out+after,in+after,size-after);
    __atomic_store_n(reinterpret_cast<uint64_t *>(out+sample_offset),sample,__ATOMIC_RELEASE);
    __atomic_store_n(&guard,completed,__ATOMIC_RELEASE);
}
inline void append(Lifo &lifo,const Output &state) {
    const uint64_t tail=(lifo.header.tail+1)%17;
    auto &slot=lifo.storage[tail];
    // The atomic storage counter is not the state's sample number: completed
    // native records expose2*sample; its low bit marks an in-progress write.
    const uint64_t completed=state.sampling_number<<1;
    publish_state(slot.guard,&slot.state,&state,sizeof(state),offsetof(Output,sampling_number),
                  state.sampling_number,completed);
    __atomic_store_n(&lifo.header.tail,tail,__ATOMIC_RELEASE);
    if(lifo.header.count<16) __atomic_store_n(&lifo.header.count,lifo.header.count+1,__ATOMIC_RELEASE);
}
}
