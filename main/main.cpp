#include <cstdio>
#include <memory>
#include <string>
#include <vector>
#include <cmath>
#include <limits>
extern "C" void app_main();
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_err.h"

#include "DS18B20Sensor.hpp"
#include "GpioOneWireTempBus.hpp"
#include "HttpServer.hpp"
#include "SensorManager.hpp"
#include "WifiManager.hpp"
#include "api.hpp"
#include "heater_manager.hpp"
#include "http_util.hpp"
#include "ota_core.hpp"
#include "ota_manager.hpp"
#include "web_ui.hpp"

namespace {
    uint64_t nowMs() {
        return static_cast<uint64_t>(esp_timer_get_time()) / 1000ULL;
    }
}

using namespace alco::web;

namespace {

// The heater must not switch itself on after a reset or a power cut while nobody is watching.
// Set to true only for a supervised bench setup.
constexpr bool kAutoStartHeater = false;
constexpr uint32_t kAutoStartDelayMs = 10000;

// Adapter: the HTTP routes only know the small IHeaterControl interface.
class HeaterControl : public IHeaterControl {
public:
    explicit HeaterControl(HeaterManager& h) : h_(h) {}
    void start() override { h_.start(); }
    void stop() override { h_.stop(); }
    bool running() const override { return h_.isRunning(); }
    float power() const override { return h_.getCurrentPower(); }
    float target() const override { return h_.getTargetTemperature(); }
    bool setTarget(float celsius) override { return h_.setTargetTemperature(celsius); }
    std::string faultText() const override { return h_.faultText(); }
    std::string faultCode() const override { return h_.faultCode(); }

private:
    HeaterManager& h_;
};

void registerPageRoutes(Router& router) {
    router.add(Method::Get, "/", [](const Request&) { return Response::html(dashboardPage()); });
    router.add(Method::Get, "/wifi", [](const Request&) { return Response::html(wifiPage()); });
    router.add(Method::Get, "/ota", [](const Request&) { return Response::html(otaPage()); });
}

void registerNetworkRoutes(Router& router) {
    router.add(Method::Get, "/api/wifi/scan", [](const Request&) {
        const auto networks = OTAManager::instance().scanNetworks();
        std::string out = "{\"networks\":[";
        bool first = true;
        for (const auto& n : networks) {
            if (!first) out += ",";
            first = false;
            out += "{\"ssid\":\"" + jsonEscape(n.ssid) + "\",\"rssi\":" + std::to_string(n.rssi) +
                   ",\"secure\":" + (n.auth_mode != WIFI_AUTH_OPEN ? "true" : "false") +
                   ",\"connected\":" + (n.connected ? "true" : "false") + "}";
        }
        out += "]}";
        return Response::json(out);
    });

    // Joining a network takes seconds and can make the access point change channel, so it runs
    // in its own task (owned by OTAManager) and the request is answered right away.
    router.add(Method::Post, "/api/wifi/connect", [](const Request& req) {
        const std::string* ssid = req.param("ssid");
        const std::string* pass = req.param("password");
        if (!ssid || ssid->empty() || ssid->size() > 32) return Response::error(400, "invalid ssid");
        if (pass && pass->size() > 63) return Response::error(400, "password too long");
        if (!OTAManager::instance().startConnectAsync(*ssid, pass ? *pass : std::string())) {
            return Response::error(409, "a connection attempt is already running");
        }
        return Response::json(
            "{\"message\":\"Connecting. The access point may change channel while the device joins the network.\"}", 202);
    });

    router.add(Method::Get, "/api/ota/server", [](const Request&) {
        return Response::json("{\"server_url\":\"" + jsonEscape(OTAManager::instance().getOTAServer()) + "\"}");
    });

    router.add(Method::Post, "/api/ota/server", [](const Request& req) {
        const std::string* url = req.param("server_url");
        if (!url || !isValidHttpUrl(*url)) return Response::error(400, "invalid server URL (http:// or https://)");
        if (!OTAManager::instance().setOTAServer(*url)) return Response::error(500, "cannot save the server URL");
        return Response::json("{\"message\":\"Server URL saved\"}");
    });

    router.add(Method::Get, "/api/ota/check", [](const Request&) {
        auto& ota = OTAManager::instance();
        const OTAResult result = ota.checkForUpdate();
        const std::string msg = jsonEscape(ota.getUpdateStatus());
        switch (result) {
            case OTAResult::SUCCESS:       return Response::json("{\"available\":true,\"message\":\"" + msg + "\"}");
            case OTAResult::UP_TO_DATE:    return Response::json("{\"available\":false,\"message\":\"" + msg + "\"}");
            case OTAResult::NOT_CONNECTED: return Response::error(409, "not connected to a WiFi network");
            case OTAResult::BUSY:          return Response::error(409, "a check or an update is already running");
            default:                       return Response::error(502, ota.getUpdateStatus());
        }
    });

    // The heater is switched off by the hook registered in app_main(), whoever starts the update.
    router.add(Method::Post, "/api/ota/update", [](const Request&) {
        switch (OTAManager::instance().startUpdateAsync()) {
            case OTAResult::SUCCESS:
                return Response::json("{\"success\":true,\"message\":\"Update started, the heater will be switched off\"}");
            case OTAResult::NOT_CONNECTED: return Response::error(409, "not connected to a WiFi network");
            case OTAResult::BUSY:          return Response::error(409, "an update is already running");
            case OTAResult::NETWORK_ERROR: return Response::error(400, "the OTA server URL is not set");
            default:                       return Response::error(500, "cannot start the update task");
        }
    });

    router.add(Method::Get, "/api/ota/progress", [](const Request&) {
        const auto s = OTAManager::instance().updateSnapshot();
        return Response::json("{\"progress\":" + std::to_string(s.percent) + ",\"state\":\"" +
                              alco::ota::toString(s.state) + "\",\"status\":\"" + jsonEscape(s.message) + "\"}");
    });
}

} // namespace

extern "C" void app_main() {
    using alco::core::OneWireRom;

    // --- WiFi (access point + station) ---
    WifiManager::instance().init();

    // --- Heater ---
    static HeaterManager heater_manager;

    const esp_err_t err = heater_manager.init();
    if (err != ESP_OK) {
        ESP_LOGE("APP", "Heater manager initialization failed: %s",
                esp_err_to_name(err));
    }
    static HeaterControl heaterControl(heater_manager);
    static TelemetryStore telemetry;

    // --- OTA: never flash firmware with the heater on, whoever starts the update ---
    OTAManager::instance().setBeforeUpdateHook([] { heater_manager.stop(); });
    // Rejoin the network that worked last time (non-blocking; the result arrives through events).
    OTAManager::instance().restoreSavedConnection();

    // --- DS18B20 bus ---
    auto bus = std::make_shared<alco::onewire::GpioOneWireTempBus>(
        GPIO_NUM_4, /*resolutionBits*/ 12, /*parasite*/ false, "1w-gpio4");
    std::vector<OneWireRom> found;
    auto st = bus->search(found);
    if (!st) printf("No DS18B20 found: %s\n", st.message.c_str());

    // --- Sensors ---
    static alco::core::SensorManager mgr("sensor_mgr", 1000);
    for (auto& dev : found) {
        mgr.add(std::make_unique<alco::ds18b20::DS18B20Sensor>(bus, dev, dev.rom));
    }
    mgr.subscribe([](
        const std::string& id,
        const alco::core::Reading& r,
        const alco::core::Status& status
    ) {
        const bool valid = status && std::isfinite(r.value);

        if (telemetry.update(id, r.value, r.ts.ms, valid)) {
            heater_manager.updateTemperature(
                valid ? r.value : std::numeric_limits<float>::quiet_NaN()
            );
        }

        if (!status) {
            printf("[READ] %s failed: %s\n", id.c_str(), status.message.c_str());
            return;
        }

        if (!valid) {
            printf("[READ] %s returned invalid temperature\n", id.c_str());
            return;
        }

        printf("[READ] %s = %.2f C @ %llu ms\n",
            id.c_str(),
            static_cast<double>(r.value),
            static_cast<unsigned long long>(r.ts.ms));
    });
    mgr.start();

    // --- HTTP: add all routes first, then start the server ---
    auto& http = HttpServer::instance();
    registerPageRoutes(http.router());
    registerHeaterRoutes(
        http.router(),
        heaterControl,
        telemetry,
        []() {
            return nowMs();
        }
    );
    registerNetworkRoutes(http.router());
    if (http.start() != ESP_OK) printf("HTTP server failed to start\n");

    if (kAutoStartHeater) {
        vTaskDelay(pdMS_TO_TICKS(kAutoStartDelayMs));
        heater_manager.start();
    }

    printf("AlcoControl started. AP: %s\n", WifiManager::instance().getApSsid().c_str());
    while (true) vTaskDelay(pdMS_TO_TICKS(1000));
}
