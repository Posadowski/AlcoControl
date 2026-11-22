#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Decides whether a freshly installed firmware is healthy enough to be kept.
// Pure logic (time is passed in), so it is unit-tested without hardware.
//
//  - every required check must be reported OK by some part of the application
//  - the firmware must also have run for minRunMs (a crash a few seconds after "all OK" still rolls back)
//  - a check that fails for good fails the validation immediately
//  - if not everything is OK after timeoutMs, the validation fails
//  - once Passed or Failed the verdict is latched
namespace alco::ota {

class BootValidator {
public:
    enum class Verdict { Pending, Passed, Failed };
    struct Config {
        uint32_t minRunMs = 30000;
        uint32_t timeoutMs = 90000;      // raised to minRunMs if smaller
    };

    BootValidator();
    explicit BootValidator(Config cfg);

    void reset(Config cfg);                         // forgets all checks and the verdict
    void require(const std::string& name);          // duplicates are ignored
    void begin(uint64_t nowMs);
    bool markOk(const std::string& name);           // false if the check is not required
    bool markFailed(const std::string& name);       // false if the check is not required
    Verdict evaluate(uint64_t nowMs);

    std::vector<std::string> missing() const;       // required checks that are not OK yet, in registration order
    std::string reason() const;                     // why it failed; empty otherwise

private:
    enum class State { Pending, Ok, Failed };
    struct Check {
        std::string name;
        State state;
    };

    mutable std::mutex m_;
    std::vector<Check> checks_;
    Config cfg_;
    bool started_{false};
    uint64_t start_{0};
    Verdict verdict_{Verdict::Pending};
    std::string reason_;
};

// What the web UI shows about the running firmware.
struct BootInfo {
    std::string version;
    std::string state;                  // "valid", "pending", "undefined", ...
    bool validated{true};
    bool rollbackPossible{false};
    std::string rolledBackVersion;      // version of the image that was rolled back; empty if none
};

std::string bootInfoJson(const BootInfo& info);

} // namespace alco::ota
