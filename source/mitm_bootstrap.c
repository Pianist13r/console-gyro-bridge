#include "mitm_bootstrap.h"
Result gyroInstallMitmReady(Handle *port,Handle *query,SmServiceName name,Result *cleanup_result) {
    *cleanup_result=0;
    *port=INVALID_HANDLE; *query=INVALID_HANDLE;
    Result rc=smMitmInstall(port,query,name);
    if(R_FAILED(rc)) return rc; // Never clear a declaration belonging to another MITM.
    rc=smMitmClearFuture(name);
    if(R_SUCCEEDED(rc)) return 0;

    // Uninstall alone leaves the future declaration in SM. First remove our MITM,
    // then release its declaration so new clients get the original HID service.
    const Result uninstall=smMitmUninstall(name);
    *cleanup_result=R_FAILED(uninstall)?uninstall:smMitmClearFuture(name);
    svcCloseHandle(*query); svcCloseHandle(*port);
    *port=INVALID_HANDLE; *query=INVALID_HANDLE;
    return rc;
}
