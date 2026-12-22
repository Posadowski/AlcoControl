#pragma once
#include <atomic>
#include <cstdint>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "heater_hw.hpp"

#define TRIAC_PIN GPIO_NUM_26   // CHECK: GPIO2 is a strapping pin, prefer another one

class TriacController : public alco::heater::ITriac {
public:
    esp_err_t  init();
    void arm() override;
    void beginHalfCycle() override;
    void fire() override;     // ISR-safe: wakes the gate task
    void off() override;
    void offFromISR() override;
    void setFireDelayUs(uint32_t us) { fireDelayUs_ = us; }   // delay after the zero-cross edge

private:
    static void fireTask(void* arg);

    static constexpr uint32_t kFireNotification = 1U;

    TaskHandle_t task_{nullptr};

    // Shared between the ISR, the control task and the gate task.
    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;

    // Protected by mux_.
    uint32_t generation_{0};
    uint32_t requestGeneration_{0};
    bool armed_{false};

    std::atomic<uint32_t> fireDelayUs_{300};
};