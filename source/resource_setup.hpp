#pragma once
#include <cstdint>
namespace gyro {
// HID registers an ARUID only once. Retention must clone/copy that returned object;
// a failed optional view must not trigger a second native Create during fallback.
template<class Resource,class View,class Prepare,class Create,class Retain>
uint32_t open_resource(Resource &client,View &view,Prepare prepare,Create create,Retain retain) {
    prepare();
    auto rc=create(client);
    if(rc) return rc;
    view=retain(client);
    return 0;
}
}
