/* Mock SM behavior matches Atmosphere sm_service_manager.cpp:
 * InstallMitm creates a future declaration; UninstallMitm does NOT clear it.
 * GetServiceHandle remains deferred while the declaration exists, regardless of
 * whether ShouldMitm would return false. No Switch service is contacted here. */
#include "mitm_bootstrap.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
static bool installed,barrier;
static unsigned install_calls,clear_calls,uninstall_calls,closed;
static Result install_error,first_clear_error,cleanup_error;
Result smMitmInstall(Handle *port,Handle *query,SmServiceName name) {
    (void)name; ++install_calls;
    if(install_error) return install_error;
    installed=true; barrier=true; *port=10; *query=11; return 0;
}
Result smMitmClearFuture(SmServiceName name) {
    (void)name; ++clear_calls;
    if(clear_calls==1 && first_clear_error) return first_clear_error;
    if(cleanup_error) return cleanup_error;
    barrier=false; return 0;
}
Result smMitmUninstall(SmServiceName name) { (void)name; ++uninstall_calls; installed=false; return 0; }
Result svcCloseHandle(Handle h) { assert(h==10 || h==11); ++closed; return 0; }
static void reset(void) { installed=false;barrier=false;install_calls=clear_calls=uninstall_calls=closed=0;install_error=first_clear_error=cleanup_error=0; }
int main(void) {
    SmServiceName hid={0x646968}; Handle port=0,query=0; Result cleanup=0;
    reset();
    assert(gyroInstallMitmReady(&port,&query,hid,&cleanup)==0);
    assert(installed && !barrier); // regression: system must get HID before any target game launches
    assert(port==10 && query==11 && clear_calls==1 && !closed && !cleanup);
    reset(); install_error=99; installed=true; barrier=true; // another owner's MITM
    assert(gyroInstallMitmReady(&port,&query,hid,&cleanup)==99);
    assert(installed && barrier && !clear_calls && !uninstall_calls && !closed);
    assert(port==0 && query==0);
    reset(); first_clear_error=7;
    assert(gyroInstallMitmReady(&port,&query,hid,&cleanup)==7);
    assert(!installed && !barrier && clear_calls==2 && uninstall_calls==1 && closed==2 && !cleanup);
    assert(port==0 && query==0);
    reset(); first_clear_error=7; cleanup_error=8;
    assert(gyroInstallMitmReady(&port,&query,hid,&cleanup)==7);
    assert(cleanup==8 && !installed && barrier && closed==2); // report cleanup failure, never label ready
    puts("bootstrap: system HID unblocked, ownership respected, failure cleanup/reporting passed");
}
