#pragma once
#include "shared.hpp"
namespace gyro {
struct RingLayout { size_t offset,size,capacity,stride,state_offset,sample_offset; };
enum class RingResult { Published, Layout, Header, Changed, Sequence };
bool mirror_ring(void *destination,const void *source,const RingLayout &layout,void *scratch,size_t scratch_size,
                 void (*after_header)(void *)=nullptr,void *context=nullptr,RingResult *result=nullptr);
}
