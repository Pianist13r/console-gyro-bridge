#pragma once
#include <cstddef>
#include <cstdint>

namespace gyro {
constexpr uint64_t ModuleProgram = 0x4200000000475952ULL;
constexpr uint32_t HandheldHandle = 0x00022004; // style=4, public Handheld ID=0x20, device=2
constexpr uint64_t StaleNs = 50000000;
struct Input { uint64_t timestamp, sample; float raw[10]; };
struct Output {
    uint64_t delta_time, sampling_number;
    float acceleration[3], angular_velocity[3], angle[3], direction[3][3];
    uint32_t attributes, reserved;
};
static_assert(sizeof(Output) == 0x60);
bool targeted(uint64_t program);
bool handheld_handle(uint32_t handle);
bool accept_request(uint32_t command,const void *data,size_t size,uint64_t aruid);
// Confirm physical data before a newly appearing stream takes precedence.
class NativeStream {
public:
    bool observe(const Output &state, uint64_t now);
    bool fresh(uint64_t now) const;
private:
    bool seen_=false, live_=false;
    uint64_t sample_=0, changed_=0;
    float previous_acceleration_[3]{};
};
class Motion {
public:
    bool update(const Input &in, uint64_t now_ns, Output &out);
    bool fresh(uint64_t now_ns) const;
    void reset();
    void suspend(const Input *baseline=nullptr);
private:
    bool have_ = false, seen_ = false;
    bool confirming_restart_ = false;
    uint64_t candidate_sample_ = 0, candidate_timestamp_ = 0;
    uint64_t sample_ = 0, timestamp_ = 0, received_ = 0, output_ = 0;
    float angle_[3]{}, previous_rate_[3]{};
};
}
