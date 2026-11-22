#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "boot_validator.hpp"

// Keeps or rolls back a firmware that was just installed over the air.
//
// Needs CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y. After an OTA update the new image boots in the state
// "pending verify". If the application is reset before esp_ota_mark_app_valid_cancel_rollback() is
// called (crash, watchdog, power loss), the bootloader marks the image aborted and boots the previous
// one. BootGuard adds the part the bootloader cannot know: is the new firmware actually healthy?
//
//   BootGuard::instance().begin({"wifi_ap", "sensor", ...});   // first thing in app_main()
//   ... each component calls ok("name") when it works, failed("name") when it never will ...
//
// The image is kept after every required check is OK and it has run for minRunMs; otherwise it is
// rolled back (immediately on failed(), or after timeoutMs for a check that never reports).
// On a normal boot (no update pending) nothing is started and validated() is true.
class BootGuard {
public:
    static BootGuard& instance();

    // Returns true if this image is waiting for validation.
    bool begin(const std::vector<std::string>& requiredChecks,
               alco::ota::BootValidator::Config cfg = alco::ota::BootValidator::Config());

    void ok(const std::string& check);
    void failed(const std::string& check);

    bool pending() const { return pending_; }
    bool validated() const { return !pending_; }

    void setBeforeRollbackHook(std::function<void()> hook);     // e.g. switch the heater off
    alco::ota::BootInfo info() const;

private:
    BootGuard() = default;

    static bool imagePending();
    static void taskEntry(void* arg);
    void run();
    [[noreturn]] void rollback(const std::string& why);

    alco::ota::BootValidator validator_;
    std::atomic<bool> pending_{false};
    mutable std::mutex hookMtx_;
    std::function<void()> beforeRollback_;
};
