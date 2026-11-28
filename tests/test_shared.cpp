#include "shared.hpp"
#include <cassert>
#include <cstring>
#include <cstdio>
#include <sys/mman.h>
#include <unistd.h>
using namespace gyro;

static void test_metadata_changes() {
    const long page_size = sysconf(_SC_PAGESIZE);
    assert(page_size > 0);
    const size_t page = static_cast<size_t>(page_size);
    const size_t size = 3 * page;
    auto *source = static_cast<uint64_t *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto *dest = static_cast<uint64_t *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(source != MAP_FAILED && dest != MAP_FAILED);
    for (size_t i = 0; i < size / sizeof(uint64_t); ++i) source[i] = i + 1;
    mirror(dest, source, size);
    assert(!memcmp(dest, source, size));

    // A repeated poll must leave an unchanged shared page free of stores.
    assert(mprotect(dest, size, PROT_READ) == 0);
    mirror(dest, source, size);
    const size_t middle = page / sizeof(uint64_t);
    assert(mprotect(dest + middle, page, PROT_READ | PROT_WRITE) == 0);
    source[middle] ^= UINT64_MAX;
    source[2 * middle - 1] ^= UINT64_MAX;
    mirror(dest, source, size);
    assert(!memcmp(dest, source, size));
    // Gaps can start eight bytes past a 16-byte boundary and contain an odd word.
    for (size_t i = middle; i < middle + 5; ++i) source[i] ^= UINT64_MAX;
    mirror(dest + middle + 1, source + middle + 1, 3 * sizeof(uint64_t));
    assert(!memcmp(dest + middle + 1, source + middle + 1, 3 * sizeof(uint64_t)));
    assert(dest[middle] != source[middle] && dest[middle + 4] != source[middle + 4]);
    assert(munmap(dest, size) == 0 && munmap(source, size) == 0);
}

int main() {
    test_metadata_changes();
    alignas(8) unsigned char source[0x40000],dest[0x40000];
    for(size_t i=0;i<sizeof(source);++i) source[i]=(unsigned char)(i*37);
    memset(dest,0x55,sizeof(dest));
    constexpr size_t offset=0x2ac00;
    mirror(dest,source,offset);
    constexpr size_t end=offset+sizeof(Lifo);
    mirror(dest+end,source+end,sizeof(source)-end);
    assert(!memcmp(source,dest,offset));
    assert(!memcmp(source+offset+sizeof(Lifo),dest+offset+sizeof(Lifo),sizeof(source)-offset-sizeof(Lifo)));
    for(size_t i=offset;i<offset+sizeof(Lifo);i++) assert(dest[i]==0x55);
    auto &l=*reinterpret_cast<Lifo *>(dest+offset); empty(l);
    for(uint64_t i=1;i<=10000;i++) {
        Output o{}; o.sampling_number=i; o.angular_velocity[1]=float(i); append(l,o);
        assert(l.header.tail<17 && l.header.count<=16 && l.header.buffer_count==17);
        for(uint64_t j=0;j<l.header.count;j++) {
            const auto &s=l.storage[(l.header.tail+17-j)%17];
            assert(s.guard==2*(i-j) && s.state.sampling_number==i-j && s.state.angular_velocity[1]==float(i-j));
        }
    }
    empty(l); assert(l.header.count==0);
    puts("shared memory: unchanged metadata pages stayed read-only, sparse and dense copying, sensor exclusion and ring wrap passed");
}
