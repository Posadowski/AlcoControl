#pragma once
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Pure logic used by OTAManager. No ESP-IDF dependency, so it is unit-tested without hardware.
namespace alco::ota {

// ---------------------------------------------------------------- progress
// 0..100; 0 while the total size is unknown (chunked transfer) or invalid.
int percentOf(int64_t read, int64_t total);

enum class OtaState { Idle, Checking, Downloading, Finalizing, Success, Failed };
const char* toString(OtaState s);

struct OtaSnapshot {
    OtaState state;
    int percent;
    std::string message;
};

// State shared between the update task and the HTTP task. Everything goes through one mutex,
// so a reader never sees a half-written message (the old code shared a bare std::string).
class OtaStatus {
public:
    // Claims the slot. False if a check or an update is already running.
    bool tryBegin(OtaState running);
    void setState(OtaState s, std::string message);
    void setProgress(int64_t read, int64_t total);    // Downloading only; never reports 100 before success
    void succeed(std::string message);
    void fail(std::string message);
    bool busy() const;
    OtaSnapshot snapshot() const;

private:
    mutable std::mutex m_;
    OtaState state_{OtaState::Idle};
    int percent_{0};
    std::string message_{"Idle"};
};

// ---------------------------------------------------------------- WiFi link policy
// Decides whether to call esp_wifi_connect() again after a disconnect event.
//  - an attempt started by the user retries at most maxRetries times, then fails
//  - a link that was up and got lost is re-established (fresh budget)
//  - with no attempt and no link nothing is retried
class WifiLinkPolicy {
public:
    enum class Phase { Idle, Connecting, Connected, Failed };

    void beginAttempt(int maxRetries);
    bool onDisconnected();          // true: the caller should call esp_wifi_connect() again
    void onGotIp();
    void giveUp();                  // e.g. a timeout
    Phase phase() const;

private:
    mutable std::mutex m_;
    Phase phase_{Phase::Idle};
    int retries_{0};
    int maxRetries_{5};
};

// ---------------------------------------------------------------- scan results
struct ScanEntry {
    std::string ssid;
    int rssi;
    int authMode;
};

// Drops hidden networks (empty SSID), keeps the strongest access point per SSID,
// sorts by signal (strongest first) and keeps at most maxEntries.
std::vector<ScanEntry> mergeScan(const std::vector<ScanEntry>& raw, size_t maxEntries);

// ---------------------------------------------------------------- versions and URLs
// First line of version.txt, trimmed. Empty if it does not look like a version (an HTML error page,
// a captive portal answer, too long, odd characters). Allowed: letters, digits . _ + ~ -
std::string parseVersionText(std::string_view body);

// Versions are git-describe strings and cannot be ordered, so "different" means "update".
bool needsUpdate(std::string_view running, std::string_view remote);

bool isHttpsUrl(std::string_view url);
std::string normalizeBaseUrl(std::string_view url);   // removes trailing '/' after the host part

} // namespace alco::ota
