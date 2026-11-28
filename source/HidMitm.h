#pragma once
#include <switch.h>
namespace syscon::hid::mitm {
Result Initialize();
void WaitForExit();
void Finalize();
}
