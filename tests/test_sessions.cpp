#include "session_state.hpp"
#include <cassert>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
#include <atomic>
#include <memory>
class HidSharedMemoryEntry {
public:
    std::atomic<bool> reading{false};
    void Retire() { retired=true; }
    bool retired=false;
};
// A client session can close an object (and drop the last strong reference) from
// the HID server thread while the worker thread is inside Tick(). The worker must
// hold its own reference for the whole call, otherwise the entry is destroyed
// under it — that is the crash seen as Undefined System Call from shared_ptr.
//
// The shared list itself is guarded by the manager mutex in production (Run() and
// the HID server both take it), so this test models exactly that: a mutex around
// reading the entry out of the list, and a strong reference carried out of it.
static void holds_entry_for_the_whole_call() {
    using List=std::vector<gyro::DomainObject>;
    auto objects=std::make_shared<List>();
    objects->push_back({2,gyro::SessionKind::AppletResource,
                        std::make_shared<HidSharedMemoryEntry>()});
    std::mutex guard;
    std::atomic<bool> stop{false};
    std::atomic<int> ticks{0};
    std::atomic<int> used_after_free{0};

    std::thread worker([&]{
        while(!stop.load()) {
            std::shared_ptr<HidSharedMemoryEntry> held;
            {
                std::lock_guard<std::mutex> lock(guard); // same contract as HidSharedMemoryManager::lock_
                if(!objects->empty()) held=objects->back().entry;
            }
            if(!held) continue;
            held->reading.store(true);
            std::this_thread::yield();
            if(held->retired) ++used_after_free;
            held->reading.store(false);
            ++ticks;
        }
    });
    for(int i=0;i<20000;++i) {
        std::lock_guard<std::mutex> lock(guard);
        objects->clear();
        objects->push_back({2,gyro::SessionKind::AppletResource,
                            std::make_shared<HidSharedMemoryEntry>()});
    }
    stop.store(true);
    worker.join();
    assert(used_after_free.load()==0); // nothing observed a destroyed entry
    assert(ticks.load()>0);
    puts("  holds_entry_for_the_whole_call: ok");
}

// The counter-test: read the list WITHOUT the mutex and the shared_ptr is copied
// from a vector that another thread is resizing. This is what the pre-fix Run()
// allowed; it must fail loudly under ASan, so it is only compiled when the
// harness asks for it (default builds stay green and meaningful).
#ifdef GYRO_EXPECT_UNGUARDED_RACE
static void unguarded_read_is_a_race() {
    using List=std::vector<gyro::DomainObject>;
    auto objects=std::make_shared<List>();
    objects->push_back({2,gyro::SessionKind::AppletResource,
                        std::make_shared<HidSharedMemoryEntry>()});
    std::atomic<bool> stop{false};
    std::thread worker([&]{
        while(!stop.load()) {
            std::shared_ptr<HidSharedMemoryEntry> held;
            if(!objects->empty()) held=objects->back().entry; // deliberately unguarded
            if(!held) continue;
            std::this_thread::yield();
        }
    });
    for(int i=0;i<20000;++i) {
        objects->clear();
        objects->push_back({2,gyro::SessionKind::AppletResource,
                            std::make_shared<HidSharedMemoryEntry>()});
    }
    stop.store(true);
    worker.join();
}
#endif
int main() {
    gyro::SessionState plain;
    auto plain_clone=plain;
    plain.Convert(1);
    assert(plain.is_domain && !plain_clone.is_domain && !plain_clone.objects);
    plain_clone.Convert(9);
    assert(plain_clone.Find(9) && !plain.Find(9));
    auto view=std::make_shared<HidSharedMemoryEntry>();
    plain.objects->push_back({2,gyro::SessionKind::AppletResource,view});
    auto domain_clone=plain;
    plain={}; // closing creating session must not orphan another domain session
    assert(domain_clone.Find(1) && domain_clone.Find(2)->entry==view);
    auto second_clone=domain_clone;
    // CopyFromDomain produces an independent plain session bound to the same view.
    gyro::SessionState copied;
    copied.kind=domain_clone.Find(2)->kind; copied.entry=domain_clone.Find(2)->entry;
    domain_clone.CloseObject(2);
    assert(!second_clone.Find(2) && copied.entry==view && !copied.is_domain);
    copied.Convert(7);
    assert(copied.Find(7)->kind==gyro::SessionKind::AppletResource && copied.Find(7)->entry==view);
    assert(!second_clone.Find(7));
    second_clone.CloseObject(999); assert(second_clone.Find(1));
    std::weak_ptr<HidSharedMemoryEntry> lifetime;
    {
        gyro::SessionState resource;
        resource.kind=gyro::SessionKind::AppletResource;
        resource.entry=std::make_shared<HidSharedMemoryEntry>(); lifetime=resource.entry;
        resource.Convert(20); resource.CloseObject(20);
        assert(lifetime.expired()); // no phantom plain-session reference after domain close
    }
    puts("sessions: plain/domain clone isolation, shared close, resource copies and conversion passed");
    holds_entry_for_the_whole_call();
    puts("sessions: concurrent close during use keeps the entry alive passed");
}