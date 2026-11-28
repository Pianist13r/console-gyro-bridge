#pragma once
#include <cstdint>
#include <memory>
#include <vector>
class HidSharedMemoryEntry;
namespace gyro {
enum class SessionKind { Hid, AppletResource };
struct DomainObject {
    uint32_t object_id;
    SessionKind kind;
    std::shared_ptr<HidSharedMemoryEntry> entry;
};
struct SessionState {
    SessionKind kind=SessionKind::Hid;
    std::shared_ptr<HidSharedMemoryEntry> entry;
    bool is_domain=false;
    std::shared_ptr<std::vector<DomainObject>> objects;
    void Convert(uint32_t root) {
        objects=std::make_shared<std::vector<DomainObject>>();
        objects->push_back({root,kind,entry});
        entry.reset(); // association now belongs to the domain object, not its session
        is_domain=true;
    }
    DomainObject *Find(uint32_t id) {
        if(objects) for(auto &object:*objects) if(object.object_id==id) return &object;
        return nullptr;
    }
    void CloseObject(uint32_t id) {
        if(auto *object=Find(id)) objects->erase(objects->begin()+(object-objects->data()));
    }
};
}
