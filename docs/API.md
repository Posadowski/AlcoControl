# AlcoControl HTTP API

> **Status:** API v1 contract - agreed; firmware implementation pending.
>
> This document is the canonical API specification for AlcoControl.
> It defines the expected HTTP API behavior and the compatibility contract for clients such as HeatControl.
>
> The specification may describe behavior that is not yet implemented in the current firmware. Implementation status must not be confused with the agreed API contract.

## 1. General

- Base URL: `http://<device-address>`
- Data format: JSON
- Temperatures: degrees Celsius (`°C`)
- Heater power: percent (`%`)
- API version: `1`
- The primary device status endpoint is `GET /api/status`.
- Existing specialized endpoints remain available for other clients and the device web interface.

### 1.1 HTTP behavior

- Unknown routes return HTTP `404`.
- A known route called with an unsupported HTTP method returns HTTP `405`.
- Successful API requests return the appropriate `2xx` status.
- Device-level faults, including sensor and heater faults, do not by themselves cause an HTTP error response.
- API errors use a JSON object with an `error` field:

```json
{
  "error": "invalid request"
}
```

Request parameters are read through `Request::param()`. The router accepts query-string parameters and `application/x-www-form-urlencoded` form parameters. Form parameters take precedence when the same parameter is supplied in both places.

### 1.2 Compatibility rules

- All required fields defined by API v1 must be present in a response.
- A field may be `null` only where this specification explicitly permits it.
- Clients must validate required fields and their types.
- Clients must ignore unknown additional fields.
- A client must reject an API version it does not explicitly support.
- Adding optional fields without changing existing field meanings is backward-compatible.
- Changing or removing a field, changing its type, or changing its meaning requires a new API version.

## 2. Device status endpoint

### `GET /api/status`

Returns a consolidated snapshot of the device, including the primary sensor, all known sensor readings, and heater state.

This is the recommended endpoint for applications that need the complete current device status. It allows a client to obtain the relevant information in a single HTTP request.

Example response:

```json
{
  "api_version": 1,
  "temperature": 25.5,
  "target_temperature": 80.0,
  "heater_enabled": true,
  "sensor_ok": true,
  "heater_power": 45.0,
  "heater_fault": "none",
  "primary_sensor_id": "sensor_1",
  "sensors": [
    {
      "id": "sensor_1",
      "value": 25.5,
      "age_ms": 1200
    },
    {
      "id": "sensor_2",
      "value": 28.3,
      "age_ms": 900
    }
  ]
}
```

### 2.1 Top-level fields

All fields in this table are required in API v1.

| Field | Type | Meaning |
|---|---|---|
| `api_version` | integer | API contract version. Currently `1`. |
| `temperature` | number or `null` | Last valid temperature reported by the primary sensor, in °C. |
| `target_temperature` | number | Current heater target temperature, in °C. |
| `heater_enabled` | boolean | Whether the heater controller is running. |
| `sensor_ok` | boolean | Whether the primary sensor currently has a valid, fresh reading. |
| `heater_power` | number | Effective heater output in percent (0–100). |
| `heater_fault` | string | Current latched heater safety fault code. |
| `primary_sensor_id` | string or `null` | Identifier of the primary sensor. |
| `sensors` | array | Latest reported state of every sensor known during the current device runtime. |

### 2.2 Temperature and primary sensor

The primary sensor is the first sensor that reports a reading during the current device runtime.

- The primary sensor drives the heater controller.
- The primary sensor remains selected until the device restarts.
- There is no automatic failover to another sensor if the primary sensor becomes unavailable.
- `primary_sensor_id` identifies the selected primary sensor.
- If no primary sensor has been selected, `primary_sensor_id` is `null`.

The `temperature` field represents the last valid temperature received from the primary sensor.

- A valid reading updates `temperature`.
- An invalid reading does not overwrite the last valid temperature.
- If no valid reading has ever been received from the primary sensor, `temperature` is `null`.
- A stale reading remains available as the last known temperature, but `sensor_ok` becomes `false`.

This distinction allows clients to display the last known temperature without incorrectly treating it as a currently valid measurement.

### 2.3 Sensor validity and freshness

`sensor_ok` is `true` only when all of the following conditions are met:

1. A primary sensor has been selected.
2. The primary sensor has reported a valid reading.
3. The latest report from the primary sensor is valid.
4. The age of that report does not exceed the sensor timeout threshold.

Otherwise, `sensor_ok` is `false`.

The sensor timeout threshold is **5000 ms**.

- A reading is fresh when `age_ms <= 5000`.
- A reading is stale when `age_ms > 5000`.
- An invalid report makes `sensor_ok` false immediately, even if the last valid temperature is retained.
- A subsequent valid report restores `sensor_ok` to true if it is fresh and no other condition prevents it.

The API reports sensor validity independently of whether the heater controller is running.

### 2.4 Sensor array

Each item in `sensors` contains exactly these three required fields:

| Field | Type | Meaning |
|---|---|---|
| `id` | string | Non-empty sensor identifier. |
| `value` | finite number or `null` | Latest reported sensor value in °C. |
| `age_ms` | integer | Time elapsed since the latest report from this sensor, in milliseconds. |

Rules:

- The array contains every sensor that has reported at least once during the current device runtime.
- Sensors that have never reported are omitted.
- Sensor entries remain present even when their readings become stale or invalid.
- `value` is `null` when the latest report from that sensor is invalid.
- `age_ms` is measured from the latest report, whether that report contains a valid or invalid value.
- A new report resets that sensor's `age_ms`.
- The array is empty if no sensor has reported.
- Sensor entries are ordered by the time of their first report. Updates do not change their order.
- The collection is reset when the device restarts.

A sensor's `value` describes its latest report. The top-level `temperature` field has different semantics: it retains the last valid reading from the primary sensor.

### 2.5 Snapshot consistency

The response must be constructed using:

- One telemetry snapshot.
- The current heater state obtained from the existing heater controller getters.
- One common device uptime reference for calculating sensor ages.

The HTTP handler must not trigger additional physical sensor readings.

All sensor ages in one response must be calculated relative to the same snapshot moment.

The API reports the state available when the response is constructed. It does not guarantee that the state remains unchanged after the response is sent.

### 2.6 Empty telemetry

When no sensor has reported a reading:

```json
{
  "api_version": 1,
  "temperature": null,
  "target_temperature": 80.0,
  "heater_enabled": false,
  "sensor_ok": false,
  "heater_power": 0.0,
  "heater_fault": "none",
  "primary_sensor_id": null,
  "sensors": []
}
```

The example shows one possible initial device state. Actual heater fields depend on the controller state.

## 3. Heater behavior and safety

### 3.1 Heater status fields

| Field | Type | Meaning |
|---|---|---|
| `heater_enabled` | boolean | Whether the heater controller is running. |
| `heater_power` | number | Effective output percentage after burst-scheduler quantization. |
| `heater_fault` | string | Latched safety fault code, or `none`. |
| `target_temperature` | number | Current target temperature in °C. |

`heater_enabled` and `heater_power` must not be treated as synonyms.

The controller may be running while `heater_power` is `0`. For example, it may be waiting for a valid temperature reading or the regulator may currently request no heating.

`heater_power` is not a measurement of electrical power or energy consumption.

### 3.2 Heater fault codes

API v1 uses stable machine-readable fault codes:

| `heater_fault` | Meaning |
|---|---|
| `none` | No latched safety fault. |
| `invalid_reading` | The primary sensor produced too many consecutive invalid readings. |
| `too_low` | Temperature was below the minimum accepted safety temperature. |
| `overtemperature` | Temperature exceeded the maximum accepted safety temperature. |
| `sensor_timeout` | No valid primary sensor reading arrived within the timeout threshold. |

These codes are part of the API contract. They must not be replaced with human-readable messages or implementation-specific strings.

### 3.3 Safety configuration

The active safety configuration specified for the current firmware is:

| Setting | Value |
|---|---:|
| Minimum valid temperature | -20°C |
| Maximum valid temperature | 105°C |
| Sensor timeout | 5000 ms |
| Invalid reading threshold | 3 consecutive invalid readings |

The accepted target temperature range is also -20°C to 105°C, inclusive.

### 3.4 Invalid readings

A transient invalid reading must not immediately stop the heater.

The firmware must tolerate up to two consecutive invalid readings from the primary sensor.

| Consecutive invalid reading | Required behavior |
|---|---|
| First | Record the invalid report. Do not trigger `invalid_reading`. |
| Second | Continue tolerating the invalid reports. Do not trigger `invalid_reading`. |
| Third | Trigger the `invalid_reading` safety fault and stop the heater. |

Additional rules:

- A valid reading resets the consecutive invalid reading counter.
- Invalid values must never be passed to the PID controller as temperatures.
- The last valid primary temperature must be retained until another valid reading arrives.
- An invalid report makes `sensor_ok` false immediately.
- An invalid sensor report is represented as `null` in the corresponding `sensors[].value`.
- `heater_fault` remains `none` during the first two consecutive invalid readings, unless another safety fault occurs.
- After the third consecutive invalid reading, `heater_fault` becomes `invalid_reading`.
- A latched fault remains latched even if subsequent sensor readings become valid.
- A valid reading after a fault may restore `sensor_ok` to true, but it does not automatically restart the heater or clear the fault.

The invalid reading threshold applies to the primary sensor used by the heater controller. Invalid readings from other sensors must not independently trigger the heater safety fault.

**Important:** This three-reading tolerance is an agreed API and firmware behavior requirement. The existing firmware implementation must be updated and tested to comply with it.

### 3.5 Out-of-range temperatures

Finite but unsafe temperature readings are distinct from invalid readings.

- A temperature below -20°C triggers `too_low`.
- A temperature above 105°C triggers `overtemperature`.
- These safety faults must not be delayed by the three-invalid-reading tolerance.
- The accepted boundary values, -20°C and 105°C, are not out of range.

### 3.6 Sensor timeout

The sensor timeout is an independent safety mechanism.

- The timeout is 5000 ms.
- The timeout fault is triggered only when elapsed time is greater than 5000 ms.
- A valid reading updates the last-valid-reading timestamp.
- An invalid report does not count as a valid reading and must not extend the last-valid-reading timeout.
- The timeout is evaluated independently of the invalid reading counter.

### 3.7 Fault latching and recovery

- A safety fault is latched.
- A latched fault prevents further heating.
- Stopping the heater does not clear an already latched fault.
- Starting the heater clears the previously latched fault and arms safety monitoring again.
- After a fault, receiving a valid sensor reading alone does not clear the fault.
- The heater must not automatically resume heating after a safety trip.

On device startup, the heater is not automatically started.

## 4. Sensor endpoints

The specialized sensor endpoint remains available.

### `GET /api/sensors`

Returns the latest stored reading for each sensor.

Example:

```json
{
  "sensors": [
    {
      "id": "sensor_1",
      "value": 25.5,
      "ts": 123456
    }
  ]
}
```

Fields:

| Field | Type | Meaning |
|---|---|---|
| `sensors` | array | Latest stored reading for each known sensor. |
| `sensors[].id` | string | Sensor identifier. |
| `sensors[].value` | number | Temperature in °C. |
| `sensors[].ts` | integer | Device uptime when the reading was taken, in milliseconds. |

Notes:

- The array may be empty when no sensor reading has been stored.
- The telemetry store retains the latest reading per sensor.
- The first sensor that reports a reading becomes the primary sensor for the current runtime.
- This endpoint is retained for existing clients. Applications requiring freshness and validity information should use `GET /api/status`.

## 5. Heater endpoints

The specialized heater endpoints remain available.

### `GET /api/heater/status`

Returns the current heater-controller state and the latest stored reading from the primary sensor.

Example:

```json
{
  "running": true,
  "temperature": 25.5,
  "target": 80.0,
  "power": 45.0,
  "fault": "none"
}
```

Fields:

| Field | Type | Meaning |
|---|---|---|
| `running` | boolean | Whether the heater controller is running. |
| `temperature` | number or `null` | Latest stored primary sensor temperature in °C. |
| `target` | number | Target temperature in °C. |
| `power` | number | Effective heater output in percent (0–100). |
| `fault` | string | Current heater safety fault code, using the same machine-readable values as `heater_fault` in API v1. |

Notes:

- `temperature` is `null` if the telemetry store has no reading for the primary sensor.
- This legacy endpoint does not expose sensor age or freshness.
- `power` is the effective output after burst-scheduler quantization. It is not measured electrical power or energy consumption.
- `running` and `power` are different values and must not be treated as synonyms.
- New clients should use `GET /api/status` for the versioned status contract.

### `POST /api/heater/start`

Starts the heater controller.

Successful response:

```json
{
  "running": true
}
```

Notes:

- Starting clears a previously latched safety fault and arms safety monitoring.
- The controller does not apply heating power until it has received a valid temperature reading.
- The controller can subsequently stop itself if a safety fault occurs.
- The response reports the immediate controller state.

### `POST /api/heater/stop`

Stops the heater controller.

Successful response:

```json
{
  "running": false
}
```

Notes:

- Stopping sets the output to zero and switches the TRIAC off.
- Stopping disarms safety monitoring but does not clear an already latched fault.
- The response reports the immediate controller state.

### `POST /api/heater/target`

Sets the target temperature.

Parameter:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `value` | number encoded as text | yes | Target temperature in °C. |

Example request parameter: `value=80`

Successful response:

```json
{
  "target": 80.0
}
```

Errors:

| HTTP status | Condition | Error |
|---|---|---|
| `400` | Missing or non-numeric `value` | `value must be a number` |
| `400` | Target outside the accepted range | `target out of range` |

Accepted range: **-20°C to 105°C**, inclusive.

Non-finite values are rejected.

## 6. Wi-Fi endpoints

### `GET /api/wifi/scan`

Returns the networks found by the device.

Example:

```json
{
  "networks": [
    {
      "ssid": "ExampleNetwork",
      "rssi": -55,
      "secure": true,
      "connected": false
    }
  ]
}
```

Fields:

| Field | Type | Meaning |
|---|---|---|
| `networks` | array | Networks found. |
| `networks[].ssid` | string | Network name. |
| `networks[].rssi` | integer | Received signal strength. |
| `networks[].secure` | boolean | Whether the network is not open. |
| `networks[].connected` | boolean | Whether the device is connected to this network. |

### `POST /api/wifi/connect`

Starts an asynchronous connection attempt.

Parameters:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `ssid` | string | yes | Wi-Fi network name. |
| `password` | string | no | Network password; omitted for an open network. |

Responses:

- `202 Accepted` when the connection attempt starts:

```json
{
  "message": "Connecting. The access point may change channel while the device joins the network."
}
```

- `400 Bad Request` when SSID is missing, empty, or longer than 32 bytes, or password is longer than 63 bytes.
- `409 Conflict` when another connection attempt is already running.

The request returns immediately. Joining the network runs asynchronously.

## 7. OTA endpoints

### `GET /api/ota/server`

Returns the configured OTA server URL.

Example:

```json
{
  "server_url": "https://example.invalid/firmware"
}
```

### `POST /api/ota/server`

Stores the OTA server URL.

Parameter:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `server_url` | string | yes | HTTP or HTTPS URL. |

Responses:

- `200 OK`: `{"message":"Server URL saved"}`
- `400 Bad Request`: invalid or missing URL.
- `500 Internal Server Error`: URL could not be saved.

### `GET /api/ota/check`

Checks whether a firmware update is available.

Responses:

- `200 OK`, update available:

```json
{
  "available": true,
  "message": "..."
}
```

- `200 OK`, device already up to date:

```json
{
  "available": false,
  "message": "..."
}
```

- `409 Conflict` when not connected to Wi-Fi or another check/update is running.
- `502 Bad Gateway` for other update-check failures.

### `POST /api/ota/update`

Starts an asynchronous firmware update.

Successful response:

```json
{
  "success": true,
  "message": "Update started, the heater will be switched off"
}
```

Errors:

- `409 Conflict` when not connected to Wi-Fi or an update is already running.
- `400 Bad Request` when the OTA server URL is not set.
- `500 Internal Server Error` when the update task cannot be started.

The firmware registers a pre-update hook that switches the heater off before flashing.

### `GET /api/ota/progress`

Returns the current OTA progress snapshot.

Example:

```json
{
  "progress": 35,
  "state": "downloading",
  "status": "..."
}
```

Fields:

| Field | Type | Meaning |
|---|---|---|
| `progress` | number | Progress percentage. |
| `state` | string | Machine-readable OTA state. |
| `status` | string | Human-readable status message. |

The exact set of possible `state` values must be confirmed from the OTA state implementation before clients rely on them.

## 8. Web pages

The firmware also serves these HTML pages:

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/` | Dashboard. |
| `GET` | `/wifi` | Wi-Fi page. |
| `GET` | `/ota` | OTA page. |

These are browser pages, not JSON API endpoints.

## 9. Security considerations

The API currently has no authentication mechanism specified by the documented handlers.

Control endpoints, including heater start/stop, target temperature changes, Wi-Fi configuration, and OTA operations, can affect device operation.

The device should be used only in a trusted network environment unless an appropriate security mechanism is implemented.

The device must not be exposed directly to an untrusted network or the public Internet without additional security measures.

Authentication and transport security requirements remain a separate design decision.

## 10. API versioning

The consolidated status endpoint includes the `api_version` field.

For API v1:

- `api_version` must be the integer `1`.
- Clients must explicitly check the version before processing the response.
- A client that does not support the returned version must reject the response.
- New optional fields may be added without increasing the version.
- Existing required fields must not be removed.
- Existing field types and meanings must not change.
- A breaking change requires a new API version.

The API version describes the contract, not the firmware release number.

## 11. Implementation requirements and compatibility

The following requirements must be implemented and verified in firmware before declaring full API v1 compliance:

1. Register `GET /api/status`.
2. Construct a consistent status response using one telemetry snapshot, the current heater state obtained from the existing heater controller getters, and one common device uptime reference.
3. Report sensor ages using device uptime in milliseconds.
4. Retain the last valid primary temperature when an invalid report arrives.
5. Report invalid latest sensor values as JSON `null`.
6. Report `sensor_ok=false` immediately after an invalid primary sensor report.
7. Implement tolerance of two consecutive invalid primary sensor readings and trigger `invalid_reading` on the third.
8. Ensure invalid readings are never passed to the PID controller.
9. Keep the 5000 ms timeout independent of the invalid reading counter.
10. Preserve immediate protection against temperatures below -20°C or above 105°C.
11. Map internal safety faults to the stable API v1 fault codes.
12. Verify that every required top-level field is present and has the specified type.
13. Verify empty telemetry and sensor recovery behavior.
14. Add automated tests for the status endpoint and the safety behavior described above.

The existing specialized endpoints should remain available and retain their existing behavior unless a separate change explicitly updates them.

### 11.1 HeatControl compatibility

HeatControl should use:

```http
GET /api/status
```

The HeatControl client must expect the API v1 field names:

- `api_version`
- `temperature`
- `target_temperature`
- `heater_enabled`
- `sensor_ok`
- `heater_power`
- `heater_fault`
- `primary_sensor_id`
- `sensors`

The client must reject unsupported API versions and invalid or incomplete responses.

The HeatControl client implementation is documented separately in `HeatControl/docs/API.md`. That document describes the client-side implementation and links to this canonical specification.

The two repositories do not synchronize files automatically.

## 12. Change policy

- This file is the canonical API specification in the AlcoControl repository.
- Changes to endpoint paths, methods, parameter names, field names, units, or field meanings must be reflected here in the same change as the firmware implementation.
- Prefer additive, backward-compatible changes where possible.
- A breaking change must be explicitly identified and accompanied by an API versioning decision.
- Firmware behavior and its tests must be updated together with the specification.
- HeatControl should document its client-side implementation separately and link to this canonical specification.
- API changes affecting both repositories should be coordinated, but each repository must be committed independently.
