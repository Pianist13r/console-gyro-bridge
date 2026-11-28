#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
: "${DEVKITPRO:?Reuse the existing devkitPro SDK}"
export PATH="$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH"
mkdir -p build/exefs
COMMON=(-O2 -g -Wall -Wextra -Werror -Werror=frame-larger-than=4096 -Wno-missing-field-initializers -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -ffunction-sections -fdata-sections -D__SWITCH__ -Isource -isystem "$DEVKITPRO/libnx/include")
source_root=$(pwd -P)
if command -v cygpath >/dev/null 2>&1; then source_root=$(cygpath -aw .); fi
COMMON+=("-ffile-prefix-map=$source_root=.")
for name in motion ring bridge runtime HidMitmServer; do
    aarch64-none-elf-g++ "${COMMON[@]}" -std=gnu++17 -fno-exceptions -fno-rtti -c "source/$name.cpp" -o "build/$name.o"
done
for name in sm_mitm mitm_bootstrap; do
    aarch64-none-elf-gcc "${COMMON[@]}" -std=gnu11 -c "source/$name.c" -o "build/$name.o"
done
aarch64-none-elf-g++ -specs="$DEVKITPRO/libnx/switch.specs" -march=armv8-a+crc+crypto -mtp=soft -fPIE -L"$DEVKITPRO/libnx/lib" -Wl,-Map,build/console-gyro-bridge.map -o build/console-gyro-bridge.elf build/motion.o build/ring.o build/bridge.o build/runtime.o build/HidMitmServer.o build/sm_mitm.o build/mitm_bootstrap.o -Wl,--start-group -lnx -lc -lm -lgcc -lsysbase -Wl,--end-group
elf2nso build/console-gyro-bridge.elf build/exefs/main
npdmtool bridge.json build/exefs/main.npdm
build_pfs0 build/exefs build/exefs.nsp
aarch64-none-elf-size build/console-gyro-bridge.elf
sha256sum build/exefs.nsp
