# Source provenance

HID0.3.3 publication correction is based on actual OLED/HOS23.5 capture: completed atomic guards are2*inner samples, readable count16 in17slots. Independent primary implementation/release evidence: https://git.eden-emu.dev/eden-emu/eden/raw/branch/master/src/hid_core/resources/ring_lifo.h (Eden GPL-3.0-or-later/yuzu GPL-2.0-or-later), and Citron release notes https://git.kintoki.dev/Kintoki/Emulator/releases explicitly describing BotW/TotK startup failures from the atomic sampling mismatch. No emulator code is copied; our mirror preserves captured native guards, synthetic motion uses the observed2*sample format. Dedupe and sequence ownership use the inner sample. Host tests validate the native contract/observed inactive NPAD fixture; they do not execute Nintendo SDK or prove device acceptance.

Transport derived from https://github.com/o0Zz/sys-con at 22375b2e054f78bb0c321f970fc0e9592e5d77ef (GPL-3.0), src/platform/libnx/HidMitmServer.cpp and sm_mitm.c/.h. Original LICENSE included. Complete adapted sources are in source/; build them directly with build.sh. Module is an independent experimental derivative, not an official sys-con or MissionControl release. Neither project needs to be installed at runtime.

Application range and process enumeration follow the upstream sys-con manager. Domain clone ownership checked against Atmosphere sf_hipc_server_domain_session_manager.cpp; process-list debug-mode requirement checked against Mesosphere kern_svc_process.cpp. No Atmosphere source code is bundled. v0.3.0 keeps the default application policy, private process-owned view, proxied clones and domain object copies.

SevenSixAxis transfer-memory layout and IPC command signatures follow https://github.com/switchbrew/libnx/blob/master/nx/source/services/hid.c (ISC). License for libnx v4.12.0: https://github.com/switchbrew/libnx/blob/v4.12.0/LICENSE.md

Copyright 2017-2018 libnx Authors. Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies. THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

Payload interpretation is based on a seven-stage OLED capture, not on undocumented field names: local acceleration g, local angular velocity turns/s, body-to-world quaternion xyzw.

Console Gyro Bridge 0.6.9, modified November 28, 2026. This version includes the sensor handoff fix and removes the runtime diagnostics.

The executable links the devkitA64 newlib runtime. Its upstream notices are in `distribution/COPYING.NEWLIB` (source: https://sourceware.org/newlib/COPYING.NEWLIB).

Console Gyro Bridge 0.6.10 reduces work on idle input buffers and preserves the input polling cadence.
