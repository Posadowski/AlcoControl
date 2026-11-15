#include "ota_manager.hpp"

#include <cstring>
#include <memory>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "http_util.hpp"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#if defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
#include "esp_crt_bundle.h"
#endif

using alco::ota::OtaState;
using alco::ota::WifiLinkPolicy;

static const char* TAG = "OTA_MGR";

// NVS keys (the credentials are stored in plain text: enable NVS/flash encryption for a real product)
#define NVS_NAMESPACE "ota_config"
#define NVS_WIFI_SSID "wifi_ssid"
#define NVS_WIFI_PASS "wifi_pass"
#define NVS_OTA_SERVER "ota_server"

static constexpr int kMaxRetries = 5;
static constexpr size_t kMaxScanRecords = 20;
static constexpr EventBits_t kConnectedBit = BIT0;
static constexpr EventBits_t kFailedBit = BIT1;
static constexpr size_t kVersionBufSize = 80;

static EventGroupHandle_t s_events = nullptr;

namespace {

struct ConnectJob {
    std::string ssid;
    std::string password;
};

struct FlagGuard {
    std::atomic<bool>& flag;
    ~FlagGuard() { flag = false; }
};

void wifiEventTrampoline(void* arg, esp_event_base_t, int32_t id, void* data) {
    static_cast<OTAManager*>(arg)->onWifiEvent(id, data);
}

void ipEventTrampoline(void* arg, esp_event_base_t, int32_t id, void* data) {
    static_cast<OTAManager*>(arg)->onIpEvent(id, data);
}

void attachCertBundle(esp_http_client_config_t& cfg, const std::string& url) {
#if defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
    if (alco::ota::isHttpsUrl(url)) cfg.crt_bundle_attach = esp_crt_bundle_attach;
#else
    (void)cfg;
    (void)url;
#endif
}

wifi_config_t makeStaConfig(const std::string& ssid, const std::string& password) {
    wifi_config_t cfg = {};
    std::memcpy(cfg.sta.ssid, ssid.data(), ssid.size());              // sizes are validated by the callers
    std::memcpy(cfg.sta.password, password.data(), password.size());
    cfg.sta.threshold.authmode = password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    return cfg;
}

bool nvsReadString(nvs_handle_t h, const char* key, std::string& out) {
    size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len == 0) return false;
    std::string tmp(len, '\0');
    if (nvs_get_str(h, key, tmp.data(), &len) != ESP_OK) return false;
    tmp.resize(len > 0 ? len - 1 : 0);                                 // len includes the terminator
    out = std::move(tmp);
    return true;
}

std::string ssidOf(const wifi_ap_record_t& r) {
    return std::string(reinterpret_cast<const char*>(r.ssid));         // the driver terminates it
}

} // namespace

OTAManager& OTAManager::instance() {
    static OTAManager inst;
    return inst;
}

// ================================================================= WiFi

bool OTAManager::ensureWifiReady() {
    std::call_once(eventsOnce_, [this]() {
        s_events = xEventGroupCreate();
        const esp_err_t a = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                                &wifiEventTrampoline, this, nullptr);
        const esp_err_t b = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                                &ipEventTrampoline, this, nullptr);
        eventsOk_ = (s_events != nullptr && a == ESP_OK && b == ESP_OK);
        if (!eventsOk_) ESP_LOGE(TAG, "cannot register WiFi events (%d, %d)", (int)a, (int)b);
    });
    if (!eventsOk_) return false;

    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode == WIFI_MODE_NULL) return false;   // WifiManager::init() not done
    if (mode == WIFI_MODE_AP && esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) return false;
    return true;                                                       // APSTA/STA: leave the mode alone
}

void OTAManager::onWifiEvent(int32_t eventId, void* eventData) {
    if (eventId != WIFI_EVENT_STA_DISCONNECTED) return;
    const auto* d = static_cast<const wifi_event_sta_disconnected_t*>(eventData);
    if (d && d->reason == WIFI_REASON_ASSOC_LEAVE) return;            // caused by our own esp_wifi_disconnect()

    if (link_.onDisconnected()) {
        esp_wifi_connect();
    } else if (link_.phase() == WifiLinkPolicy::Phase::Failed && s_events) {
        xEventGroupSetBits(s_events, kFailedBit);
    }
}

void OTAManager::onIpEvent(int32_t eventId, void*) {
    if (eventId != IP_EVENT_STA_GOT_IP) return;
    link_.onGotIp();
    if (s_events) xEventGroupSetBits(s_events, kConnectedBit);
}

std::vector<WiFiNetwork> OTAManager::scanNetworks() {
    std::vector<WiFiNetwork> result;
    if (!ensureWifiReady()) return result;

    // Zero-initialise and set only what is needed: a designated initializer list breaks whenever
    // ESP-IDF adds a member to wifi_scan_config_t (it happened with max_scan_ap_num).
    wifi_scan_config_t scan = {};
    scan.ssid = nullptr;
    scan.bssid = nullptr;
    scan.channel = 0;
    scan.show_hidden = false;
    scan.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scan.scan_time.active.min = 100;
    scan.scan_time.active.max = 300;
    scan.scan_time.passive = 100;
    scan.home_chan_dwell_time = 30;
    scan.coex_background_scan = true;

    // Blocks for a few seconds and fails (instead of aborting like ESP_ERROR_CHECK did)
    // for example while a connection attempt is running.
    const esp_err_t err = esp_wifi_scan_start(&scan, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan failed: %s", esp_err_to_name(err));
        return result;
    }

    uint16_t count = 0;
    if (esp_wifi_scan_get_ap_num(&count) != ESP_OK || count == 0) return result;
    if (count > kMaxScanRecords) count = static_cast<uint16_t>(kMaxScanRecords);

    std::vector<wifi_ap_record_t> records(count);
    if (esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) return result;

    wifi_ap_record_t current = {};
    const bool haveCurrent = (esp_wifi_sta_get_ap_info(&current) == ESP_OK);
    const std::string currentSsid = haveCurrent ? ssidOf(current) : std::string();

    std::vector<alco::ota::ScanEntry> raw;
    raw.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        raw.push_back({ssidOf(records[i]), records[i].rssi, static_cast<int>(records[i].authmode)});
    }
    for (const auto& e : alco::ota::mergeScan(raw, kMaxScanRecords)) {
        result.push_back({e.ssid, e.rssi, static_cast<wifi_auth_mode_t>(e.authMode),
                          haveCurrent && e.ssid == currentSsid});
    }
    return result;
}

bool OTAManager::connectToWiFi(const std::string& ssid, const std::string& password, uint32_t timeoutMs) {
    if (ssid.empty() || ssid.size() > 32 || password.size() > 63) return false;
    if (!ensureWifiReady()) return false;
    if (connecting_.exchange(true)) return false;                      // one attempt at a time
    FlagGuard guard{connecting_};

    wifi_config_t cfg = makeStaConfig(ssid, password);

    link_.beginAttempt(kMaxRetries);
    xEventGroupClearBits(s_events, kConnectedBit | kFailedBit);

    esp_wifi_disconnect();                                             // drop the old association; mode stays APSTA
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK || esp_wifi_connect() != ESP_OK) {
        link_.giveUp();
        return false;
    }

    const EventBits_t bits = xEventGroupWaitBits(s_events, kConnectedBit | kFailedBit, pdFALSE, pdFALSE,
                                                 pdMS_TO_TICKS(timeoutMs));
    if (bits & kConnectedBit) {
        saveWiFiConfig(ssid, password);                                // only a working network is remembered
        return true;
    }
    link_.giveUp();                                                    // timeout or too many failures
    esp_wifi_disconnect();
    return false;
}

bool OTAManager::startConnectAsync(const std::string& ssid, const std::string& password) {
    if (connecting_) return false;
    auto* job = new ConnectJob{ssid, password};
    if (xTaskCreate(&OTAManager::connectTaskEntry, "wifi_connect", 6144, job, 4, nullptr) != pdPASS) {
        delete job;
        return false;
    }
    return true;
}

void OTAManager::connectTaskEntry(void* arg) {
    {
        std::unique_ptr<ConnectJob> job(static_cast<ConnectJob*>(arg));
        OTAManager::instance().connectToWiFi(job->ssid, job->password);
    }                                                                  // freed before the task deletes itself
    vTaskDelete(nullptr);
}

bool OTAManager::restoreSavedConnection() {
    std::string ssid, password;
    if (!loadWiFiConfig(ssid, password) || ssid.size() > 32 || password.size() > 63) return false;
    if (!ensureWifiReady()) return false;

    wifi_config_t cfg = makeStaConfig(ssid, password);
    link_.beginAttempt(kMaxRetries);
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK || esp_wifi_connect() != ESP_OK) {
        link_.giveUp();
        return false;
    }
    return true;                                                       // the result arrives through the events
}

bool OTAManager::isConnectedToStation() {
    return link_.phase() == WifiLinkPolicy::Phase::Connected;
}

// ================================================================= update server

bool OTAManager::setOTAServer(const std::string& server_url) {
    if (!alco::web::isValidHttpUrl(server_url)) return false;
    const std::string normalized = alco::ota::normalizeBaseUrl(server_url);
    {
        std::lock_guard<std::mutex> lk(cfgMtx_);
        serverUrl_ = normalized;
        serverLoaded_ = true;
    }
    return saveOTAConfig(normalized);
}

std::string OTAManager::getOTAServer() {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    if (!serverLoaded_) {
        loadOTAConfig(serverUrl_);
        serverLoaded_ = true;
    }
    return serverUrl_;
}

void OTAManager::setBeforeUpdateHook(std::function<void()> hook) {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    beforeUpdate_ = std::move(hook);
}

void OTAManager::setProgressCallback(std::function<void(int)> callback) {
    std::lock_guard<std::mutex> lk(cfgMtx_);
    progressCb_ = std::move(callback);
}

void OTAManager::runBeforeUpdateHook() {
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lk(cfgMtx_);
        hook = beforeUpdate_;
    }
    if (hook) hook();                                                  // outside the lock
}

void OTAManager::notifyProgress() {
    std::function<void(int)> cb;
    {
        std::lock_guard<std::mutex> lk(cfgMtx_);
        cb = progressCb_;
    }
    if (cb) cb(status_.snapshot().percent);
}

// ================================================================= update

OTAResult OTAManager::checkForUpdate() {
    // Claim first, then validate: every early exit leaves a message in the status, so the caller
    // never reads a stale one ("Idle", or the result of the previous check).
    if (!status_.tryBegin(OtaState::Checking)) return OTAResult::BUSY;

    if (!isConnectedToStation()) {
        status_.fail("Check failed: not connected to a WiFi network");
        return OTAResult::NOT_CONNECTED;
    }
    const std::string base = getOTAServer();
    if (base.empty()) {
        status_.fail("Check failed: the OTA server URL is not set");
        return OTAResult::NETWORK_ERROR;
    }

    const std::string url = base + "/version.txt";
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.timeout_ms = 5000;
    attachCertBundle(cfg, url);

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        status_.fail("Check failed: cannot create the HTTP client");
        return OTAResult::INTERNAL_ERROR;
    }

    std::string body;
    int httpStatus = 0;
    const esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
        esp_http_client_fetch_headers(client);
        httpStatus = esp_http_client_get_status_code(client);
        char buf[kVersionBufSize];
        size_t used = 0;
        int n = 0;
        while (used < sizeof(buf) - 1 &&
               (n = esp_http_client_read(client, buf + used, static_cast<int>(sizeof(buf) - 1 - used))) > 0) {
            used += static_cast<size_t>(n);
        }
        body.assign(buf, used);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        status_.fail(std::string("Check failed: ") + esp_err_to_name(err));
        return OTAResult::NETWORK_ERROR;
    }
    if (httpStatus != 200) {
        status_.fail("Check failed: the server answered HTTP " + std::to_string(httpStatus));
        return OTAResult::NETWORK_ERROR;
    }

    const std::string remote = alco::ota::parseVersionText(body);
    if (remote.empty()) {
        status_.fail("Check failed: version.txt does not contain a valid version");
        return OTAResult::NETWORK_ERROR;
    }

    const std::string running = esp_app_get_description()->version;
    if (alco::ota::needsUpdate(running, remote)) {
        status_.setState(OtaState::Idle, "Update available: " + remote + " (running " + running + ")");
        return OTAResult::SUCCESS;
    }
    status_.setState(OtaState::Idle, "Up to date (" + remote + ")");
    return OTAResult::UP_TO_DATE;
}

OTAResult OTAManager::performUpdate(bool restart) {
    if (!status_.tryBegin(OtaState::Downloading)) return OTAResult::BUSY;

    if (!isConnectedToStation()) {
        status_.fail("Update failed: not connected to a WiFi network");
        return OTAResult::NOT_CONNECTED;
    }
    const std::string base = getOTAServer();
    if (base.empty()) {
        status_.fail("Update failed: the OTA server URL is not set");
        return OTAResult::NETWORK_ERROR;
    }

    runBeforeUpdateHook();                                             // e.g. the heater is switched off here

    const std::string url = base + "/firmware.bin";
    esp_http_client_config_t http = {};
    http.url = url.c_str();
    http.timeout_ms = 15000;
    http.keep_alive_enable = true;
    attachCertBundle(http, url);

    esp_https_ota_config_t ota = {};
    ota.http_config = &http;

    status_.setState(OtaState::Downloading, "Downloading firmware...");
    esp_https_ota_handle_t handle = nullptr;
    esp_err_t err = esp_https_ota_begin(&ota, &handle);
    if (err != ESP_OK) {
        status_.fail(std::string("Update failed: ") + esp_err_to_name(err));
        return OTAResult::DOWNLOAD_FAILED;
    }

    // Refuse an image built for another project before anything is written to flash.
    esp_app_desc_t incoming = {};
    if (esp_https_ota_get_img_desc(handle, &incoming) != ESP_OK) {
        esp_https_ota_abort(handle);
        status_.fail("Update failed: cannot read the image header");
        return OTAResult::DOWNLOAD_FAILED;
    }
    const esp_app_desc_t* running = esp_app_get_description();
    if (std::strncmp(incoming.project_name, running->project_name, sizeof(incoming.project_name)) != 0) {
        const std::string name(incoming.project_name, strnlen(incoming.project_name, sizeof(incoming.project_name)));
        esp_https_ota_abort(handle);
        status_.fail("Update failed: the image belongs to project \"" + name + "\"");
        return OTAResult::DOWNLOAD_FAILED;
    }

    while ((err = esp_https_ota_perform(handle)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        status_.setProgress(esp_https_ota_get_image_len_read(handle), esp_https_ota_get_image_size(handle));
        notifyProgress();
    }
    if (err == ESP_OK && !esp_https_ota_is_complete_data_received(handle)) err = ESP_FAIL;   // truncated download

    if (err != ESP_OK) {
        esp_https_ota_abort(handle);
        status_.fail(std::string("Update failed: ") + esp_err_to_name(err));
        return OTAResult::DOWNLOAD_FAILED;
    }

    status_.setState(OtaState::Finalizing, "Verifying image...");
    err = esp_https_ota_finish(handle);                                // validates the image, selects the new slot
    if (err != ESP_OK) {
        status_.fail(err == ESP_ERR_OTA_VALIDATE_FAILED ? std::string("Update failed: image validation failed")
                                                        : std::string("Update failed: ") + esp_err_to_name(err));
        return OTAResult::DOWNLOAD_FAILED;
    }

    status_.succeed(restart ? "Update completed, restarting..." : "Update completed");
    notifyProgress();
    if (restart) {
        vTaskDelay(pdMS_TO_TICKS(2000));                               // let the HTTP clients read the final status
        esp_restart();
    }
    return OTAResult::SUCCESS;
}

OTAResult OTAManager::startUpdateAsync() {
    if (status_.busy()) return OTAResult::BUSY;
    if (!isConnectedToStation()) return OTAResult::NOT_CONNECTED;
    if (getOTAServer().empty()) return OTAResult::NETWORK_ERROR;
    // The claim happens inside performUpdate(): two quick requests cannot both run an update.
    if (xTaskCreate(&OTAManager::updateTaskEntry, "ota_update", 10240, this, 5, nullptr) != pdPASS) {
        return OTAResult::INTERNAL_ERROR;
    }
    return OTAResult::SUCCESS;
}

void OTAManager::updateTaskEntry(void* arg) {
    static_cast<OTAManager*>(arg)->performUpdate(true);
    vTaskDelete(nullptr);
}

// ================================================================= NVS

bool OTAManager::saveWiFiConfig(const std::string& ssid, const std::string& password) {
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_str(h, NVS_WIFI_SSID, ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, NVS_WIFI_PASS, password.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

bool OTAManager::loadWiFiConfig(std::string& ssid, std::string& password) {
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    std::string s, p;
    const bool haveSsid = nvsReadString(h, NVS_WIFI_SSID, s);
    nvsReadString(h, NVS_WIFI_PASS, p);                                // an open network has no password
    nvs_close(h);
    if (!haveSsid || s.empty()) return false;
    ssid = std::move(s);
    password = std::move(p);
    return true;
}

bool OTAManager::saveOTAConfig(const std::string& server_url) {
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_str(h, NVS_OTA_SERVER, server_url.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

bool OTAManager::loadOTAConfig(std::string& server_url) {
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    std::string s;
    const bool ok = nvsReadString(h, NVS_OTA_SERVER, s);
    nvs_close(h);
    if (ok) server_url = std::move(s);
    return ok && !server_url.empty();
}
