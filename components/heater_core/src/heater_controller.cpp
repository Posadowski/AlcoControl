#include "heater_controller.hpp"
#include <cmath>

using namespace alco::heater;

HeaterController::HeaterController(ITriac& triac, float kp, float ki, float kd,
                                   SafetyConfig safety, uint32_t windowHalfCycles,
                                   uint32_t watchdogHalfCycles)
: triac_(triac),
  scheduler_(windowHalfCycles),
  safety_(safety),
  pid_(kp, ki, kd),
  cfg_(safety),
  kp_(kp), ki_(ki), kd_(kd),
  watchdog_(watchdogHalfCycles) {}

void HeaterController::start(uint64_t nowMs) {
    std::lock_guard<std::mutex> stateLock(stateMtx_);

    running_ = false;
    triac_.off();

    {
        std::lock_guard<std::mutex> pidLock(pidMtx_);
        pid_.reset();
        pid_.setTarget(target_);
    }

    scheduler_.reset();
    applyPower(0.0f);

    safety_.clear();
    safety_.arm(nowMs);

    portENTER_CRITICAL(&watchdogMux_);
    sinceStep_ = 0;
    watchdogTripped_ = false;
    portEXIT_CRITICAL(&watchdogMux_);

    triac_.arm();
    running_ = true;
}

void HeaterController::stop() {
    std::lock_guard<std::mutex> stateLock(stateMtx_);

    running_ = false;
    triac_.off();

    applyPower(0.0f);
    safety_.disarm();
}

bool HeaterController::setTarget(float c) {
    if (!std::isfinite(c) || c < cfg_.minValidC || c > cfg_.maxValidC) return false;
    std::lock_guard<std::mutex> lk(pidMtx_);
    pid_.setTarget(c);
    target_ = c;
    return true;
}

bool HeaterController::setTunings(float kp, float ki, float kd) {
    std::lock_guard<std::mutex> lk(pidMtx_);
    if (!pid_.setTunings(kp, ki, kd)) return false;
    kp_ = kp; ki_ = ki; kd_ = kd;
    return true;
}

void HeaterController::getTunings(float& kp, float& ki, float& kd) const {
    std::lock_guard<std::mutex> lk(pidMtx_);
    kp = kp_; ki = ki_; kd = kd_;
}

void HeaterController::onTemperature(float c, uint64_t nowMs) {
    if (std::isfinite(c) &&
        c >= cfg_.minValidC &&
        c <= cfg_.maxValidC) {
        temperature_ = c;
    }

    if (!running_) return;

    safety_.onTemperature(c, nowMs);

    if (safety_.fault() != Fault::None) {
        trip();
    }
}

void HeaterController::step(uint64_t nowMs, float dtSec) {
    portENTER_CRITICAL(&watchdogMux_);
    watchdogTripped_ = false;
    sinceStep_ = 0;
    portEXIT_CRITICAL(&watchdogMux_);

    if (!running_) {
        applyPower(0.0f);
        return;
    }

    if (!safety_.check(nowMs)) {
        applyPower(0.0f);
        if (safety_.fault() != Fault::None) trip();
        return;
    }

    float out;
    {
        std::lock_guard<std::mutex> lk(pidMtx_);
        out = pid_.compute(safety_.lastTemperature(), dtSec);
    }

    applyPower(out);
}

// ISR context: atomics only.
void HeaterController::onHalfCycle() {
    triac_.beginHalfCycle();

    if (!running_.load(std::memory_order_relaxed)) return;

    bool watchdogExpired = false;

    portENTER_CRITICAL_ISR(&watchdogMux_);

    if (sinceStep_ >= watchdog_) {
        watchdogTripped_ = true;
        watchdogExpired = true;
    } else {
        ++sinceStep_;
    }

    portEXIT_CRITICAL_ISR(&watchdogMux_);

    if (watchdogExpired) {
        triac_.offFromISR();
        return;
    }

    if (scheduler_.nextHalfCycle()) {
        triac_.fire();
    }
}

void HeaterController::applyPower(float percent) {
    scheduler_.setPower(percent);
    power_ = scheduler_.power();
}

void HeaterController::trip() {
    applyPower(0.0f);
    running_ = false;
    triac_.off();
    safety_.disarm();
}