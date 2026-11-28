#include <switch.h>
#include <cstdlib>
#include <new>
#include <sys/stat.h>
#include "HidMitm.h"
extern "C" {
u32 __nx_applet_type=AppletType_None;
u32 __nx_fs_num_sessions=1;
void __libnx_initheap() {
    alignas(0x1000) static u8 heap[0x100000];
    extern char *fake_heap_start,*fake_heap_end;
    fake_heap_start=reinterpret_cast<char *>(heap); fake_heap_end=fake_heap_start+sizeof(heap);
}
void __appInit() {
    if(R_FAILED(smInitialize())) svcExitProcess();
    if(R_FAILED(setsysInitialize())) svcExitProcess();
    SetSysFirmwareVersion fw{};
    if(R_FAILED(setsysGetFirmwareVersion(&fw))) svcExitProcess();
    if(fw.major<10) svcExitProcess(); // HID union layout uses Digitizer on 10.0.0+.
    hosversionSet(MAKEHOSVERSION(fw.major,fw.minor,fw.micro)); setsysExit();
    if(R_FAILED(fsInitialize()) || R_FAILED(fsdevMountSdmc())) svcExitProcess();
}
void __appExit() { smExit(); }
}
void *operator new(size_t size) { void *p=malloc(size?size:1); if(!p) svcExitProcess(); return p; }
void *operator new[](size_t size) { return ::operator new(size); }
void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p,size_t) noexcept { free(p); }
void operator delete[](void *p,size_t) noexcept { free(p); }
int main() {
    struct stat st{};
    const bool disabled=stat("/config/console-gyro-bridge/disabled",&st)==0;
    fsdevUnmountAll();
    fsExit();
    if(!disabled && R_SUCCEEDED(syscon::hid::mitm::Initialize()))
        syscon::hid::mitm::WaitForExit();
    return 0;
}
