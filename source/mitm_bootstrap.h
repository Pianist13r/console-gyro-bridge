#pragma once
#include "sm_mitm.h"
#ifdef __cplusplus
extern "C" {
#endif
// Atmosphere InstallMitm itself declares a future MITM even without any SD flag.
// Successful startup must release that declaration before HID acquisitions resume.
Result gyroInstallMitmReady(Handle *port,Handle *query,SmServiceName name,Result *cleanup_result);
#ifdef __cplusplus
}
#endif
