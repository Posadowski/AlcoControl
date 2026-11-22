#include "boot_guard.hpp"

#include <cstring>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

using alco::ota::BootInfo;
using alco::ota::BootValidator;

static const char* TAG = "BOOT_GUARD";

static uint64_t nowMs() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }

static const char* stateName(esp_ota_img_states_t s) {
    switch (s) {
        case ESP_OTA_IMG_NEW:            return "new";
        case ESP_OTA_IMG_PENDING_VERIFY: return "pending";
        case ESP_OTA_IMG_VALID:          return "valid";
        case ESP_OTA_IMG_INVALID:        return "invalid";
        case ESP_OTA_IMG_ABORTED:        return "aborted";
        case ESP_OTA_IMG_UNDEFINED:      return "undefined";
    }
    return "unknown";
}

static std::string versionOf(const esp_app_desc_t& d) {
    return std::string(d.version, strnlen(d.version, sizeof(d.version)));
}

BootGuard& BootGuard::instance() {
    static BootGuard inst;
    return inst;
}

bool BootGuard::imagePending() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return running != nullptr && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool BootGuard::begin(const std::vector<std::string>& requiredChecks, BootValidator::Config cfg) {
    if (!imagePending()) {
        pending_ = false;                                   // a normal boot or a serial flash: nothing to do
        return false;
    }

    validator_.reset(cfg);
    for (const auto& name : requiredChecks) validator_.require(name);
    validator_.begin(nowMs());
    pending_ = true;

    if (xTaskCreate(&BootGuard::taskEntry, "boot_guard", 4096, this, 3, nullptr) != pdPASS) {
        // Nothing would ever validate this image, so do not run it.
        rollback("cannot start the validation task");
    }
    return true;
}

void BootGuard::ok(const std::string& check) {
    if (pending_) validator_.markOk(check);
}

void BootGuard::failed(const std::string& check) {
    if (!pending_) return;
    ESP_LOGE(TAG, "check failed: %s", check.c_str());
    validator_.markFailed(check);
}

void BootGuard::setBeforeRollbackHook(std::function<void()> hook) {
    std::lock_guard<std::mutex> lk(hookMtx_);
    beforeRollback_ = std::move(hook);
}

void BootGuard::taskEntry(void* arg) {
    static_cast<BootGuard*>(arg)->run();
    vTaskDelete(nullptr);
}

void BootGuard::run() {
    bool done = false;
    while (!done) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        switch (validator_.evaluate(nowMs())) {
            case BootValidator::Verdict::Pending:
                break;
            case BootValidator::Verdict::Passed:
                if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
                    pending_ = false;
                    ESP_LOGI(TAG, "firmware validated");
                    done = true;
                } else {
                    ESP_LOGE(TAG, "cannot mark the image valid, retrying");
                }
                break;
            case BootValidator::Verdict::Failed:
                rollback(validator_.reason());
        }
    }
}

void BootGuard::rollback(const std::string& why) {
    ESP_LOGE(TAG, "validation failed (%s), rolling back", why.c_str());
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lk(hookMtx_);
        hook = beforeRollback_;
    }
    if (hook) hook();                                       // outside the lock: the heater goes off first

    esp_ota_mark_app_invalid_rollback_and_reboot();         // returns only if there is nothing to go back to
    ESP_LOGE(TAG, "rollback is not possible, restarting");
    esp_restart();
}

BootInfo BootGuard::info() const {
    BootInfo b;
    b.version = versionOf(*esp_app_get_description());

    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    b.state = (running != nullptr && esp_ota_get_state_partition(running, &state) == ESP_OK) ? stateName(state)
                                                                                           : "unknown";
    b.validated = !pending_;
    b.rollbackPossible = esp_ota_check_rollback_is_possible();

    const esp_partition_t* bad = esp_ota_get_last_invalid_partition();
    if (bad != nullptr) {
        esp_app_desc_t desc = {};
        if (esp_ota_get_partition_description(bad, &desc) == ESP_OK) b.rolledBackVersion = versionOf(desc);
    }
    return b;
}
