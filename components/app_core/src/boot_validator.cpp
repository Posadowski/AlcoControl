#include "boot_validator.hpp"
#include <algorithm>
#include "http_util.hpp"

namespace alco::ota {

static BootValidator::Config sane(BootValidator::Config c) {
    if (c.timeoutMs < c.minRunMs) c.timeoutMs = c.minRunMs;
    return c;
}

BootValidator::BootValidator() : cfg_(sane(Config())) {}
BootValidator::BootValidator(Config cfg) : cfg_(sane(cfg)) {}

void BootValidator::reset(Config cfg) {
    std::lock_guard<std::mutex> lk(m_);
    checks_.clear();
    cfg_ = sane(cfg);
    started_ = false;
    start_ = 0;
    verdict_ = Verdict::Pending;
    reason_.clear();
}

void BootValidator::require(const std::string& name) {
    std::lock_guard<std::mutex> lk(m_);
    for (const auto& c : checks_) {
        if (c.name == name) return;
    }
    checks_.push_back({name, State::Pending});
}

void BootValidator::begin(uint64_t nowMs) {
    std::lock_guard<std::mutex> lk(m_);
    started_ = true;
    start_ = nowMs;
}

bool BootValidator::markOk(const std::string& name) {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& c : checks_) {
        if (c.name == name) {
            if (c.state != State::Failed) c.state = State::Ok;      // a failure is final
            return true;
        }
    }
    return false;
}

bool BootValidator::markFailed(const std::string& name) {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& c : checks_) {
        if (c.name == name) {
            c.state = State::Failed;
            return true;
        }
    }
    return false;
}

BootValidator::Verdict BootValidator::evaluate(uint64_t nowMs) {
    std::lock_guard<std::mutex> lk(m_);
    if (verdict_ != Verdict::Pending || !started_) return verdict_;

    for (const auto& c : checks_) {
        if (c.state == State::Failed) {
            verdict_ = Verdict::Failed;
            reason_ = "check failed: " + c.name;
            return verdict_;
        }
    }

    const uint64_t elapsed = nowMs >= start_ ? nowMs - start_ : 0;
    const bool allOk = std::all_of(checks_.begin(), checks_.end(), [](const Check& c) { return c.state == State::Ok; });

    if (allOk && elapsed >= cfg_.minRunMs) {
        verdict_ = Verdict::Passed;
    } else if (!allOk && elapsed >= cfg_.timeoutMs) {
        verdict_ = Verdict::Failed;
        reason_ = "timeout, missing:";
        bool first = true;
        for (const auto& c : checks_) {
            if (c.state != State::Ok) {
                reason_ += first ? " " : ", ";
                reason_ += c.name;
                first = false;
            }
        }
    }
    return verdict_;
}

std::vector<std::string> BootValidator::missing() const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::string> out;
    for (const auto& c : checks_) {
        if (c.state != State::Ok) out.push_back(c.name);
    }
    return out;
}

std::string BootValidator::reason() const {
    std::lock_guard<std::mutex> lk(m_);
    return reason_;
}

std::string bootInfoJson(const BootInfo& b) {
    using alco::web::jsonEscape;
    return "{\"version\":\"" + jsonEscape(b.version) + "\",\"state\":\"" + jsonEscape(b.state) +
           "\",\"validated\":" + (b.validated ? "true" : "false") +
           ",\"rollback_possible\":" + (b.rollbackPossible ? "true" : "false") +
           ",\"rolled_back_version\":\"" + jsonEscape(b.rolledBackVersion) + "\"}";
}

} // namespace alco::ota
