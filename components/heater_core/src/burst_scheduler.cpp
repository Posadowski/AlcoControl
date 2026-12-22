
#include "burst_scheduler.hpp"

using namespace alco::heater;

BurstScheduler::BurstScheduler(uint32_t windowHalfCycles)
    : window_(windowHalfCycles ? windowHalfCycles : 1) {}

void BurstScheduler::setPower(float p) {
    if (!(p > 0.0f)) {
        onCount_ = 0;
        return;
    }

    if (p >= 100.0f) {
        onCount_ = window_;
        return;
    }

    onCount_ = static_cast<uint32_t>(
        p * window_ / 100.0f + 0.5f
    );
}

float BurstScheduler::power() const {
    return 100.0f * static_cast<float>(onCount_.load())
         / static_cast<float>(window_);
}

void BurstScheduler::enable() {
    portENTER_CRITICAL(&mux_);
    enabled_ = true;
    portEXIT_CRITICAL(&mux_);
}

void BurstScheduler::disable() {
    portENTER_CRITICAL(&mux_);
    enabled_ = false;
    portEXIT_CRITICAL(&mux_);
}

bool BurstScheduler::nextHalfCycle() {
    portENTER_CRITICAL_ISR(&mux_);

    if (!enabled_) {
        portEXIT_CRITICAL_ISR(&mux_);
        return false;
    }

    acc_ += onCount_.load(std::memory_order_relaxed);

    const bool fire = acc_ >= window_;

    if (fire) {
        acc_ -= window_;
    }

    portEXIT_CRITICAL_ISR(&mux_);

    return fire;
}

void BurstScheduler::reset() {
    portENTER_CRITICAL(&mux_);
    acc_ = 0;
    portEXIT_CRITICAL(&mux_);
}
