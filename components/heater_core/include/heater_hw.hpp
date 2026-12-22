#pragma once

namespace alco::heater {

class ITriac {
public:
    virtual ~ITriac() = default;

    // Arm the TRIAC output.
    virtual void arm() {}

    // Begin a new half-cycle and invalidate previous pending requests.
    // Must be ISR-safe and non-blocking.
    virtual void beginHalfCycle() {}

    // Request a gate pulse for the current half-cycle.
    // Must be ISR-safe and non-blocking.
    virtual void fire() = 0;

    // Force the gate low.
    virtual void off() = 0;

    // Force the gate low from an ISR.
    // Must be ISR-safe and non-blocking.
    virtual void offFromISR() {
        off();
    }
};

} // namespace alco::heater