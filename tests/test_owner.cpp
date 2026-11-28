#include "owner.hpp"
#include <cassert>
#include <cstdio>
#include <vector>
struct View {
    std::vector<int> &events;
    int number;
    void Retire() { events.push_back(-number); }
};
int main() {
    // The owning process, not the lifetime of one client session, owns its view.
    std::vector<int> events;
    gyro::ViewOwner<View> owner;
    auto factory=[&](int n) { events.push_back(n); return std::make_shared<View>(View{events,n}); };
    auto first=owner.acquire(100,9,gyro::Presence::Unknown,[&]{ return factory(1); });
    assert(first && owner.matches(100,9) && !owner.matches(101,9));
    assert(owner.acquire(100,9,gyro::Presence::Alive,[&]{ return factory(2); })==first);
    first.reset();
    assert(owner.current()); // a mapped game view survives closing IAppletResource
    assert(!owner.acquire(101,10,gyro::Presence::Alive,[&]{ return factory(3); }));
    assert(!owner.acquire(101,10,gyro::Presence::Unknown,[&]{ return factory(3); }));
    assert(!owner.acquire(100,10,gyro::Presence::Alive,[&]{ return factory(3); }));
    auto old=owner.current();
    auto second=owner.acquire(101,10,gyro::Presence::Dead,[&]{ return factory(2); });
    assert(second && old!=second && owner.matches(101,10));
    assert((events==std::vector<int>{1,-1,2})); // retire before resetting/reusing shared pages
    owner.collect(gyro::Presence::Unknown); assert(owner.current());
    owner.collect(gyro::Presence::Dead); assert(!owner.current());
    assert((events==std::vector<int>{1,-1,2,-2}));
    assert(!owner.acquire(102,11,gyro::Presence::Unknown,[]{ return std::shared_ptr<View>{}; }));
    assert(!owner.current() && !owner.matches(102,11));
    auto held=owner.acquire(103,12,gyro::Presence::Unknown,[&]{return factory(3);});
    assert(!owner.prepare_reopen(103,12)); // still a live client resource
    held.reset();
    assert(!owner.prepare_reopen(104,12) && !owner.prepare_reopen(103,13));
    assert(owner.prepare_reopen(103,12) && !owner.current());
    assert(events.back()==-3);
    const uint64_t pids[]={100,101};
    assert(gyro::process_presence(100,pids,2,2,true)==gyro::Presence::Alive);
    assert(gyro::process_presence(102,pids,2,2,true)==gyro::Presence::Unknown);
    assert(gyro::process_presence(102,pids,1,2,true)==gyro::Presence::Dead);
    assert(gyro::process_presence(100,pids,2,2,false)==gyro::Presence::Unknown);
    assert(gyro::process_presence(102,pids,9,2,true)==gyro::Presence::Unknown);
    assert(gyro::process_presence(102,pids,-1,2,true)==gyro::Presence::Unknown);
    puts("owner: process lifetime, duplicate resources, teardown ordering and uncertain process lists passed");
}
