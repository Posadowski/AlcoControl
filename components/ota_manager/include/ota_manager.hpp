#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "esp_wifi.h"
#include "ota_core.hpp"

enum class OTAResult {
    SUCCESS,          // checkForUpdate(): an update is available; startUpdateAsync(): started; performUpdate(): done
    UP_TO_DATE,       // checkForUpdate(): the server offers the version that is already running
    NETWORK_ERROR,    // no server URL, server unreachable, bad answer
    DOWNLOAD_FAILED,  // the download or the image verification failed
    NOT_CONNECTED,    // the station is not connected to a WiFi network
    BUSY,             // a check or an update is already running
    INTERNAL_ERROR
};

struct WiFiNetwork {
    std::string ssid;
    int rssi;
    wifi_auth_mode_t auth_mode;
    bool connected;
};

// WiFi station + firmware update over HTTP(S).
//
//  - The access point started by WifiManager stays up: this class never changes the mode to
//    STA-only, it only (re)configures the STA interface in APSTA mode. (ESP32 has one radio, so
//    when the station joins a router the AP follows its channel and clients may reconnect once.)
//  - Everything that is read by the HTTP task and written by the update task goes through
//    OtaStatus / a mutex.
//  - Event handlers are registered once, not on every connect call.
class OTAManager {
public:
    static OTAManager& instance();

    // ---- WiFi station ----
    std::vector<WiFiNetwork> scanNetworks();        // empty on failure; no longer aborts the chip
    bool connectToWiFi(const std::string& ssid, const std::string& password, uint32_t timeoutMs = 15000);
    bool startConnectAsync(const std::string& ssid, const std::string& password);   // false: busy or no task
    bool restoreSavedConnection();                  // non-blocking: reconnect with the credentials in NVS
    bool isConnectedToStation();                    // true only with an IP address

    // ---- update server ----
    bool setOTAServer(const std::string& server_url);    // false if it is not a valid http(s) URL
    std::string getOTAServer();

    // ---- firmware update ----
    OTAResult checkForUpdate();                     // compares <server>/version.txt with the running version
    OTAResult performUpdate(bool restart = true);   // blocking; restarts the chip on success
    OTAResult startUpdateAsync();                   // runs performUpdate() in its own task
    void setBeforeUpdateHook(std::function<void()> hook);   // e.g. switch the heater off
    void setProgressCallback(std::function<void(int)> callback);

    alco::ota::OtaSnapshot updateSnapshot() const { return status_.snapshot(); }
    std::string getUpdateStatus() { return status_.snapshot().message; }
    int getUpdateProgress() { return status_.snapshot().percent; }

    // Called by the event loop trampolines; not for general use.
    void onWifiEvent(int32_t eventId, void* eventData);
    void onIpEvent(int32_t eventId, void* eventData);

private:
    OTAManager() = default;

    bool ensureWifiReady();
    void runBeforeUpdateHook();
    void notifyProgress();

    static void connectTaskEntry(void* arg);
    static void updateTaskEntry(void* arg);

    bool saveWiFiConfig(const std::string& ssid, const std::string& password);
    bool loadWiFiConfig(std::string& ssid, std::string& password);
    bool saveOTAConfig(const std::string& server_url);
    bool loadOTAConfig(std::string& server_url);

    alco::ota::OtaStatus status_;
    alco::ota::WifiLinkPolicy link_;

    std::once_flag eventsOnce_;
    bool eventsOk_{false};
    std::atomic<bool> connecting_{false};

    mutable std::mutex cfgMtx_;                     // guards the fields below
    std::string serverUrl_;
    bool serverLoaded_{false};
    std::function<void()> beforeUpdate_;
    std::function<void(int)> progressCb_;
};
