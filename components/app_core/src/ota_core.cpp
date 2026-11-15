#include "ota_core.hpp"
#include <algorithm>

namespace alco::ota {

int percentOf(int64_t read, int64_t total) {
    if (total <= 0 || read <= 0) return 0;
    if (read >= total) return 100;
    return static_cast<int>(read * 100 / total);
}

const char* toString(OtaState s) {
    switch (s) {
        case OtaState::Idle:        return "idle";
        case OtaState::Checking:    return "checking";
        case OtaState::Downloading: return "downloading";
        case OtaState::Finalizing:  return "finalizing";
        case OtaState::Success:     return "success";
        case OtaState::Failed:      return "failed";
    }
    return "?";
}

// ---------------------------------------------------------------- OtaStatus
static bool isBusyState(OtaState s) {
    return s == OtaState::Checking || s == OtaState::Downloading || s == OtaState::Finalizing;
}

bool OtaStatus::tryBegin(OtaState running) {
    std::lock_guard<std::mutex> lk(m_);
    if (isBusyState(state_)) return false;
    state_ = running;
    percent_ = 0;
    message_ = (running == OtaState::Checking) ? "Checking for updates..." : "Starting update...";
    return true;
}

void OtaStatus::setState(OtaState s, std::string message) {
    std::lock_guard<std::mutex> lk(m_);
    state_ = s;
    message_ = std::move(message);
}

void OtaStatus::setProgress(int64_t read, int64_t total) {
    std::lock_guard<std::mutex> lk(m_);
    if (state_ != OtaState::Downloading) return;
    percent_ = std::min(percentOf(read, total), 99);
}

void OtaStatus::succeed(std::string message) {
    std::lock_guard<std::mutex> lk(m_);
    state_ = OtaState::Success;
    percent_ = 100;
    message_ = std::move(message);
}

void OtaStatus::fail(std::string message) {
    std::lock_guard<std::mutex> lk(m_);
    state_ = OtaState::Failed;
    message_ = std::move(message);
}

bool OtaStatus::busy() const {
    std::lock_guard<std::mutex> lk(m_);
    return isBusyState(state_);
}

OtaSnapshot OtaStatus::snapshot() const {
    std::lock_guard<std::mutex> lk(m_);
    return {state_, percent_, message_};
}

// ---------------------------------------------------------------- WifiLinkPolicy
void WifiLinkPolicy::beginAttempt(int maxRetries) {
    std::lock_guard<std::mutex> lk(m_);
    phase_ = Phase::Connecting;
    retries_ = 0;
    maxRetries_ = maxRetries < 0 ? 0 : maxRetries;
}

bool WifiLinkPolicy::onDisconnected() {
    std::lock_guard<std::mutex> lk(m_);
    switch (phase_) {
        case Phase::Idle:
        case Phase::Failed:
            return false;
        case Phase::Connecting:
            if (retries_ < maxRetries_) {
                ++retries_;
                return true;
            }
            phase_ = Phase::Failed;
            return false;
        case Phase::Connected:                       // the link was up and is lost: reconnect
            phase_ = Phase::Connecting;
            retries_ = 1;
            return true;
    }
    return false;
}

void WifiLinkPolicy::onGotIp() {
    std::lock_guard<std::mutex> lk(m_);
    phase_ = Phase::Connected;
    retries_ = 0;
}

void WifiLinkPolicy::giveUp() {
    std::lock_guard<std::mutex> lk(m_);
    phase_ = Phase::Failed;
}

WifiLinkPolicy::Phase WifiLinkPolicy::phase() const {
    std::lock_guard<std::mutex> lk(m_);
    return phase_;
}

// ---------------------------------------------------------------- scan results
std::vector<ScanEntry> mergeScan(const std::vector<ScanEntry>& raw, size_t maxEntries) {
    std::vector<ScanEntry> out;
    for (const auto& e : raw) {
        if (e.ssid.empty()) continue;
        auto it = std::find_if(out.begin(), out.end(), [&](const ScanEntry& x) { return x.ssid == e.ssid; });
        if (it == out.end()) {
            out.push_back(e);
        } else if (e.rssi > it->rssi) {
            *it = e;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const ScanEntry& a, const ScanEntry& b) { return a.rssi > b.rssi; });
    if (out.size() > maxEntries) out.resize(maxEntries);
    return out;
}

// ---------------------------------------------------------------- versions and URLs
std::string parseVersionText(std::string_view body) {
    const size_t nl = body.find_first_of("\r\n");
    std::string_view line = body.substr(0, nl);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
    if (line.empty() || line.size() > 64) return std::string();
    for (char c : line) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        c == '.' || c == '_' || c == '+' || c == '~' || c == '-';
        if (!ok) return std::string();
    }
    return std::string(line);
}

bool needsUpdate(std::string_view running, std::string_view remote) {
    return !remote.empty() && remote != running;
}

bool isHttpsUrl(std::string_view url) {
    return url.substr(0, 8) == "https://";
}

std::string normalizeBaseUrl(std::string_view url) {
    std::string s(url);
    const size_t scheme = s.find("://");
    const size_t minLen = (scheme == std::string::npos) ? 0 : scheme + 3;
    while (s.size() > minLen && s.back() == '/') s.pop_back();
    return s;
}

} // namespace alco::ota
