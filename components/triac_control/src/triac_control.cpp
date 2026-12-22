#include "triac_control.hpp"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char* TAG = "TRIAC";
static constexpr uint32_t kGatePulseUs = 100;

esp_err_t  TriacController::init() {
    gpio_config_t io = {};
    io.intr_type = GPIO_INTR_DISABLE;
    io.mode = GPIO_MODE_OUTPUT;
    io.pin_bit_mask = (1ULL << TRIAC_PIN);
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.pull_up_en = GPIO_PULLUP_DISABLE;

    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure TRIAC GPIO: %s",
                esp_err_to_name(err));
        return err;
    }

    err = gpio_set_level(TRIAC_PIN, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set TRIAC GPIO low: %s",
                esp_err_to_name(err));
        return err;
    }

    if (!task_) {
        const BaseType_t result = xTaskCreatePinnedToCore(
            &TriacController::fireTask,
            "triac_fire",
            2048,
            this,
            configMAX_PRIORITIES - 2,
            &task_,
            1
        );

        if (result != pdPASS) {
            task_ = nullptr;
            ESP_LOGE(TAG, "Failed to create gate task");
            return ESP_FAIL;
        }
    }

    ESP_LOGI(TAG, "Triac controller initialized on GPIO %d",
             static_cast<int>(TRIAC_PIN));
    return ESP_OK;
}

void TriacController::arm() {
    portENTER_CRITICAL(&mux_);

    ++generation_;
    armed_ = true;
    gpio_set_level(TRIAC_PIN, 0);

    portEXIT_CRITICAL(&mux_);
}

void TriacController::beginHalfCycle() {
    portENTER_CRITICAL_ISR(&mux_);
    ++generation_;
    portEXIT_CRITICAL_ISR(&mux_);
}

void TriacController::fire() {
    if (!task_) {
        return;
    }

    portENTER_CRITICAL_ISR(&mux_);

    if (!armed_) {
        portEXIT_CRITICAL_ISR(&mux_);
        return;
    }

    requestGeneration_ = generation_;

    portEXIT_CRITICAL_ISR(&mux_);

    BaseType_t woken = pdFALSE;

    xTaskNotifyFromISR(
        task_,
        kFireNotification,
        eSetBits,
        &woken
    );

    portYIELD_FROM_ISR(woken);
}

void TriacController::off() {
    portENTER_CRITICAL(&mux_);

    armed_ = false;
    ++generation_;
    gpio_set_level(TRIAC_PIN, 0);

    portEXIT_CRITICAL(&mux_);
}

void TriacController::offFromISR() {
    portENTER_CRITICAL_ISR(&mux_);

    ++generation_;
    gpio_set_level(TRIAC_PIN, 0);

    portEXIT_CRITICAL_ISR(&mux_);
}

void TriacController::fireTask(void* arg) {
    auto* self = static_cast<TriacController*>(arg);

    uint32_t lastHandledGeneration = 0;
    bool hasHandledGeneration = false;

    for (;;) {
        uint32_t notification = 0;

        xTaskNotifyWait(
            0,
            UINT32_MAX,
            &notification,
            portMAX_DELAY
        );

        if ((notification & kFireNotification) == 0) {
            continue;
        }

        uint32_t requestGeneration;

        portENTER_CRITICAL(&self->mux_);
        requestGeneration = self->requestGeneration_;
        portEXIT_CRITICAL(&self->mux_);

        // Do not execute the same request twice.
        if (hasHandledGeneration &&
            requestGeneration == lastHandledGeneration) {
            continue;
        }

        lastHandledGeneration = requestGeneration;
        hasHandledGeneration = true;

        const uint32_t delayUs =
            self->fireDelayUs_.load(std::memory_order_relaxed);

        if (delayUs > 0) {
            esp_rom_delay_us(delayUs);
        }

        portENTER_CRITICAL(&self->mux_);

        const bool requestIsCurrent =
            self->armed_ &&
            requestGeneration == self->generation_;

        if (requestIsCurrent) {
            gpio_set_level(TRIAC_PIN, 1);
        }

        portEXIT_CRITICAL(&self->mux_);

        if (!requestIsCurrent) {
            continue;
        }

        esp_rom_delay_us(kGatePulseUs);

        portENTER_CRITICAL(&self->mux_);
        gpio_set_level(TRIAC_PIN, 0);
        portEXIT_CRITICAL(&self->mux_);
    }
}
