#include "zero_cross.hpp"
#include "esp_timer.h"
#include "esp_log.h"

static const char* TAG = "ZERO_CROSS";
static constexpr uint32_t kMinGapUs = 5000;   // crossings are 10 ms apart at 50 Hz; reject glitches

void IRAM_ATTR ZeroCrossDetector::isr(void* arg) {
    auto* self = static_cast<ZeroCrossDetector*>(arg);
    const uint32_t now = static_cast<uint32_t>(esp_timer_get_time());
    if (now - self->lastUs_.load(std::memory_order_relaxed) < kMinGapUs) return;
    self->lastUs_.store(now, std::memory_order_relaxed);
    if (self->cb_) self->cb_(self->cbArg_);
}

esp_err_t ZeroCrossDetector::init(Callback cb, void* arg) {
    gpio_config_t io = {};
    io.intr_type = GPIO_INTR_NEGEDGE;
    io.mode = GPIO_MODE_INPUT;
    io.pin_bit_mask = (1ULL << ZERO_CROSS_PIN);
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.pull_up_en = GPIO_PULLUP_ENABLE;

    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GPIO configuration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "ISR service installation failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    cb_ = cb;
    cbArg_ = arg;

    err = gpio_isr_handler_add(
        ZERO_CROSS_PIN,
        &ZeroCrossDetector::isr,
        this
    );

    if (err != ESP_OK) {
        cb_ = nullptr;
        cbArg_ = nullptr;
        ESP_LOGE(TAG, "ISR handler registration failed: %s",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Zero-cross detector initialized on GPIO %d",
             static_cast<int>(ZERO_CROSS_PIN));

    return ESP_OK;
}