#include "heater_manager.hpp"
#include "esp_log.h"
#include "esp_timer.h"

using alco::heater::Fault;
using alco::heater::SafetyConfig;

static const char* TAG = "HEATER_MGR";

static constexpr float PID_KP = 2.0f;
static constexpr float PID_KI = 0.02f;
static constexpr float PID_KD = 0.5f;
static constexpr uint32_t CONTROL_PERIOD_MS = 1000;

static SafetyConfig makeSafety() {
    SafetyConfig c;
    c.minValidC = -20.0f;
    c.maxValidC = 105.0f;     // hard cut-off; adjust to your process
    c.timeoutMs = 5000;       // no valid reading for 5 s -> heater off
    return c;
}

static uint64_t nowMs() { return esp_timer_get_time() / 1000ULL; }

HeaterManager::HeaterManager()
: controller(triac, PID_KP, PID_KI, PID_KD, makeSafety()) {}

esp_err_t HeaterManager::init() {
    if (task_) return ESP_OK;

    esp_err_t err = triac.init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TRIAC initialization failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    controller.setTarget(PRODUCTION_TEMPERATURE_C);

    err = zero_cross.init(&HeaterManager::onZeroCross, this);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Zero-cross initialization failed: %s",
                 esp_err_to_name(err));
        triac.off();
        return err;
    }

    const BaseType_t result = xTaskCreatePinnedToCore(
        &HeaterManager::controlTask,
        "heater_control",
        4096,
        this,
        5,
        &task_,
        1
    );

    if (result != pdPASS) {
        task_ = nullptr;
        ESP_LOGE(TAG, "Failed to create heater control task");
        triac.off();
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Heater manager initialized. Target: %.1f C",
             PRODUCTION_TEMPERATURE_C);

    return ESP_OK;
}

bool HeaterManager::setTargetTemperature(float target) {
        if (!controller.setTarget(target)) {
            ESP_LOGE(TAG, "Rejected target %.1f C", target);
            return false;
        }
        return true;
    }

float HeaterManager::getTargetTemperature() { return controller.target(); }

void HeaterManager::updateTemperature(float t) { controller.onTemperature(t, nowMs()); }
void HeaterManager::start()                    { controller.start(nowMs()); }
void HeaterManager::stop()                     { controller.stop(); }
bool HeaterManager::isRunning()                { return controller.running(); }
float HeaterManager::getCurrentPower()         { return controller.power(); }
const char* HeaterManager::faultText()         { return toString(controller.fault()); }

void HeaterManager::setPIDTunings(float kp, float ki, float kd) {
    if (!controller.setTunings(kp, ki, kd)) ESP_LOGE(TAG, "Rejected PID tunings");
}
void HeaterManager::getPIDTunings(float* kp, float* ki, float* kd) {
    controller.getTunings(*kp, *ki, *kd);
}

void HeaterManager::onZeroCross(void* arg) {
    static_cast<HeaterManager*>(arg)->controller.onHalfCycle();
}

void HeaterManager::controlTask(void* arg) {
    static_cast<HeaterManager*>(arg)->controlLoop();
}

void HeaterManager::controlLoop() {
    TickType_t last = xTaskGetTickCount();
    int64_t lastUs = esp_timer_get_time();
    Fault lastFault = Fault::None;

    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(CONTROL_PERIOD_MS));
        const int64_t nowUs = esp_timer_get_time();
        const float dt = static_cast<float>(nowUs - lastUs) / 1e6f;
        lastUs = nowUs;

        controller.step(static_cast<uint64_t>(nowUs / 1000), dt);
        ++ticks_;
        
        // Your sdkconfig has log level ERROR, so faults must be logged with ESP_LOGE.
        const Fault f = controller.fault();
        if (f != lastFault) {
            if (f != Fault::None) ESP_LOGE(TAG, "Heater stopped: %s", toString(f));
            lastFault = f;
        }
    }
}

const char* HeaterManager::faultCode() {
    switch (controller.fault()) {
        case Fault::None:           return "none";
        case Fault::InvalidReading: return "invalid_reading";
        case Fault::TooLow:         return "too_low";
        case Fault::Overtemp:       return "overtemperature";
        case Fault::SensorTimeout:  return "sensor_timeout";
    }

    return "unknown";
}
