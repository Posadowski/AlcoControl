
#pragma once

#include <atomic>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

namespace alco::heater {

// Integral-cycle ("burst fire") power control.
class BurstScheduler {
public:
    explicit BurstScheduler(uint32_t windowHalfCycles = 100);

    void setPower(float percent);
    float power() const;

    void enable();
    void disable();

    bool nextHalfCycle();
    void reset();

private:
    uint32_t window_;
    std::atomic<uint32_t> onCount_{0};

    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    uint32_t acc_{0};
    bool enabled_{true};
};

} // namespace alco::heater
