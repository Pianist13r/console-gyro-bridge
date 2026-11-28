#include "resource_setup.hpp"
#include <cassert>
#include <memory>
#include <cstdio>
struct Registration {};
struct Resource { std::shared_ptr<Registration> registration; };
struct View { Resource retained; };
struct Hid {
    std::weak_ptr<Registration> registered;
    uint32_t Create(Resource &out) {
        // Device crash0x82CCA: one registered IAppletResource per ARUID.
        if(!registered.expired()) return 0x82CCA;
        out.registration=std::make_shared<Registration>(); registered=out.registration;
        return 0;
    }
};
int main() {
    Hid hid; Resource client; std::shared_ptr<View> view;
    auto create=[&](Resource &r){ return hid.Create(r); };
    auto retain=[](const Resource &r){ return std::make_shared<View>(View{r}); };
    const auto rc=gyro::open_resource(client,view,[]{},create,retain);
    assert(rc==0); // old private Create + client Create returns0x82CCA here
    assert(client.registration && view->retained.registration==client.registration);
    client={}; assert(!hid.registered.expired()); // mapped input outlives one client session
    Resource reopened; std::shared_ptr<View> next;
    assert(gyro::open_resource(reopened,next,[&]{view.reset();},create,retain)==0);
    // Live duplicate obeys native error; no unrelated retained view is constructed.
    Resource duplicate; std::shared_ptr<View> duplicate_view;
    assert(gyro::open_resource(duplicate,duplicate_view,[]{},create,retain)==0x82CCA);
    assert(!duplicate.registration && !duplicate_view);
    reopened={}; next.reset();
    // Retention failure must still leave the client's genuine resource usable.
    assert(gyro::open_resource(client,view,[]{},create,[](const Resource &){return std::shared_ptr<View>{};})==0);
    assert(client.registration && !view);
    puts("resource: one native registration, retained copy, reopen, duplicate error and fallback passed");
}
