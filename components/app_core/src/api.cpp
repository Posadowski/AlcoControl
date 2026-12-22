#include "api.hpp"
#include "http_util.hpp"
#include <cmath>

namespace alco::web {

bool TelemetryStore::update(
    const std::string& id,
    float value,
    uint64_t tsMs,
    bool valid
) {
    std::lock_guard<std::mutex> lk(mtx_);

    if (mainId_.empty()) {
        mainId_ = id;
    }

    valid = valid && std::isfinite(value);

    SensorReading* reading = nullptr;

    for (auto& r : readings_) {
        if (r.id == id) {
            reading = &r;
            break;
        }
    }

    if (!reading) {
        readings_.push_back({});
        reading = &readings_.back();
        reading->id = id;
    }

    reading->tsMs = tsMs;
    reading->valid = valid;

    if (valid) {
        reading->value = value;
        reading->lastValidValue = value;
    } else {
        reading->value = std::numeric_limits<float>::quiet_NaN();
    }

    return id == mainId_;
}

std::vector<SensorReading> TelemetryStore::snapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return readings_;
}

bool TelemetryStore::mainReading(SensorReading& out) const {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& r : readings_) {
        if (r.id == mainId_) {
            out = r;
            return true;
        }
    }
    return false;
}

TelemetrySnapshot TelemetryStore::snapshotWithMain() const {
    std::lock_guard<std::mutex> lk(mtx_);

    TelemetrySnapshot result;
    result.readings = readings_;

    for (const auto& reading : readings_) {
        if (reading.id == mainId_) {
            result.mainReading = reading;
            result.hasMainReading = true;
            break;
        }
    }

    return result;
}

std::string sensorsJson(const std::vector<SensorReading>& readings) {
    std::string out = "{\"sensors\":[";
    bool first = true;
    for (const auto& r : readings) {
        if (!first) out += ",";
        first = false;
        out += "{\"id\":\"" + jsonEscape(r.id) + "\",\"value\":" + jsonNumber(r.value) +
               ",\"ts\":" + std::to_string(r.tsMs) + "}";
    }
    out += "]}";
    return out;
}


std::string heaterStatusJson(const IHeaterControl& heater, const TelemetryStore& telemetry) {
    SensorReading main{};
    const bool has = telemetry.mainReading(main);

    std::string out = "{\"running\":";
    out += heater.running() ? "true" : "false";
    out += ",\"temperature\":" + (has ? jsonNumber(main.lastValidValue) : std::string("null"));
    out += ",\"target\":" + jsonNumber(heater.target());
    out += ",\"power\":" + jsonNumber(heater.power());
    out += ",\"fault\":\"" + jsonEscape(heater.faultText()) + "\"}";
    return out;
}


std::string statusJson(
    const IHeaterControl& heater,
    const TelemetryStore& telemetry,
    uint64_t nowMs
) {
    constexpr uint64_t sensorTimeoutMs = 5000;

    const auto snapshot = telemetry.snapshotWithMain();

    const auto& readings = snapshot.readings;
    const auto& main = snapshot.mainReading;
    const bool hasMain = snapshot.hasMainReading;

    const uint64_t mainAgeMs = hasMain && nowMs >= main.tsMs
        ? nowMs - main.tsMs
        : 0;

    const bool sensorOk = hasMain
        && main.valid
        && mainAgeMs <= sensorTimeoutMs;

    std::string out = "{\"api_version\":1";

    out += ",\"temperature\":";
    out += hasMain ? jsonNumber(main.lastValidValue) : "null";

    out += ",\"target_temperature\":" + jsonNumber(heater.target());
    out += ",\"heater_enabled\":";
    out += heater.running() ? "true" : "false";

    out += ",\"sensor_ok\":";
    out += sensorOk ? "true" : "false";

    out += ",\"heater_power\":" + jsonNumber(heater.power());
    out += ",\"heater_fault\":\"" + jsonEscape(heater.faultCode()) + "\"";

    out += ",\"primary_sensor_id\":";
    out += hasMain ? "\"" + jsonEscape(main.id) + "\"" : "null";

    out += ",\"sensors\":[";

    for (size_t i = 0; i < readings.size(); ++i) {
        const auto& r = readings[i];

        if (i > 0) {
            out += ",";
        }

        const uint64_t ageMs = nowMs >= r.tsMs
            ? nowMs - r.tsMs
            : 0;

        out += "{\"id\":\"" + jsonEscape(r.id) + "\"";
        out += ",\"value\":" + jsonNumber(r.value);
        out += ",\"age_ms\":" + std::to_string(ageMs);
        out += "}";
    }

    out += "]}";
    return out;
}


void registerHeaterRoutes(
    Router& router,
    IHeaterControl& heater,
    const TelemetryStore& telemetry,
    std::function<uint64_t()> nowMsProvider
) {
    router.add(Method::Get, "/api/status",
    [&heater, &telemetry, nowMsProvider](const Request&) {
        return Response::json(
            statusJson(heater, telemetry, nowMsProvider())
        );
    }
    );

    router.add(Method::Get, "/api/sensors", [&telemetry](const Request&) {
        return Response::json(sensorsJson(telemetry.snapshot()));
    });

    router.add(Method::Get, "/api/heater/status", [&heater, &telemetry](const Request&) {
        return Response::json(heaterStatusJson(heater, telemetry));
    });

    router.add(Method::Post, "/api/heater/start", [&heater](const Request&) {
        heater.start();
        return Response::json(std::string("{\"running\":") + (heater.running() ? "true" : "false") + "}");
    });

    router.add(Method::Post, "/api/heater/stop", [&heater](const Request&) {
        heater.stop();
        return Response::json(std::string("{\"running\":") + (heater.running() ? "true" : "false") + "}");
    });

    router.add(Method::Post, "/api/heater/target", [&heater](const Request& req) {
        const std::string* v = req.param("value");
        float t = 0.0f;
        if (!v || !parseFloat(*v, t)) return Response::error(400, "value must be a number");
        if (!heater.setTarget(t)) return Response::error(400, "target out of range");
        return Response::json("{\"target\":" + jsonNumber(heater.target()) + "}");
    });
}

} // namespace alco::web
