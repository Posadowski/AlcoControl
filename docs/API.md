# AlcoControl HTTP API

> **Status:** Draft — prepared from the current firmware implementation.
>
> This document describes the API currently implemented by AlcoControl. It is not yet a
> finalized compatibility contract for HeatControl. Confirm all open questions before
> relying on it in a released client.

## 1. General

- Base URL: `http://<device-address>`
- Data format: JSON
- Temperatures: degrees Celsius (`°C`)
- Heater power: percent (`%`)
- Unknown routes return HTTP `404`.
- A known route called with an unsupported HTTP method returns HTTP `405`.
- API errors use a JSON object with an `error` field, for example:
  ```json
  {"error":"invalid ssid"}
  ```
- Request parameters are read through `Request::param()`. The router accepts query-string
  parameters and `application/x-www-form-urlencoded` form parameters; form parameters take
  precedence when the same parameter is supplied in both places.

## 2. Sensor endpoints

### `GET /api/sensors`

Returns the latest reading stored for each sensor.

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
| `sensors` | array | Latest stored reading for each known sensor |
| `sensors[].id` | string | Sensor identifier |
| `sensors[].value` | number | Temperature in °C |
| `sensors[].ts` | integer | Device uptime when the reading was taken, in milliseconds |

Notes:

- The array may be empty when no sensor reading has been stored.
- The telemetry store retains the latest reading per sensor.
- The first sensor that reports a reading becomes the main sensor for the lifetime of the
  current device runtime. That sensor drives the heater controller.
- The response does not currently include reading age or an explicit freshness flag.

## 3. Heater endpoints

### `GET /api/heater/status`

Returns the current heater-controller state and the latest stored reading from the main sensor.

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
| `running` | boolean | Whether the heater controller is running |
| `temperature` | number or `null` | Latest stored main-sensor temperature in °C |
| `target` | number | Target temperature in °C |
| `power` | number | Effective heater output in percent (0–100) |
| `fault` | string | Current latched safety fault, or `"none"` |

Notes:

- `temperature` is `null` if the telemetry store has no reading for the main sensor.
- The telemetry store keeps its last reading; this endpoint does not currently expose its age
  or mark it stale. The heater safety logic separately detects stale readings.
- `power` is the effective output after the burst scheduler rounds it to the available
  switching resolution. It is not a measurement of electrical power or energy consumption.
- `running` and `power` are different values and must not be treated as synonyms.

### `POST /api/heater/start`

Starts the heater controller.

Successful response:

```json
{"running": true}
```

Notes:

- Starting clears a previously latched safety fault and arms the safety logic.
- The controller does not apply heating power until it has received a valid temperature
  reading.
- The controller can subsequently stop itself if a safety fault occurs.

### `POST /api/heater/stop`

Stops the heater controller.

Successful response:

```json
{"running": false}
```

Notes:

- Stopping sets the output to zero and switches the TRIAC off.
- Stopping disarms safety monitoring but does not clear an already latched fault.

### `POST /api/heater/target`

Sets the target temperature.

Parameter:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `value` | number encoded as text | yes | Target temperature in °C |

Example request parameter: `value=80`

Successful response:

```json
{"target": 80.0}
```

Errors:

| HTTP status | Condition | Error |
|---|---|---|
| `400` | Missing or non-numeric `value` | `value must be a number` |
| `400` | Target outside the accepted range | `target out of range` |

Accepted range in the current firmware: **-20°C to 105°C**, inclusive.

Non-finite values are rejected.

## 4. Heater safety behavior

The active safety configuration in `HeaterManager` is:

| Setting | Value |
|---|---:|
| Minimum valid temperature | -20°C |
| Maximum valid temperature / overtemperature threshold | 105°C |
| Sensor timeout threshold | 5000 ms (fault is triggered when elapsed time exceeds this value) |

The safety component can report these fault strings:

| `fault` value | Meaning |
|---|---|
| `none` | No latched fault |
| `invalid reading` | Temperature was NaN or infinite |
| `temperature too low` | Temperature was below -20°C |
| `overtemperature` | Temperature was above 105°C |
| `sensor timeout` | No valid reading arrived within the timeout |

Behavior:

- A fault is latched.
- A latched fault prevents further heating.
- `POST /api/heater/stop` does not clear a fault.
- `POST /api/heater/start` clears the fault before arming safety monitoring again.
- On startup, the heater is not automatically started (`kAutoStartHeater` is `false`).

## 5. Wi-Fi endpoints

### `GET /api/wifi/scan`

Returns the networks found by the device.

Example response shape:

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
| `networks` | array | Networks found |
| `networks[].ssid` | string | Network name |
| `networks[].rssi` | integer | Received signal strength |
| `networks[].secure` | boolean | Whether the network is not open |
| `networks[].connected` | boolean | Whether the device is connected to this network |

### `POST /api/wifi/connect`

Starts an asynchronous connection attempt.

Parameters:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `ssid` | string | yes | Wi-Fi network name |
| `password` | string | no | Network password; omitted for an open network |

Responses:

- `202 Accepted`:
  ```json
  {
    "message": "Connecting. The access point may change channel while the device joins the network."
  }
  ```
- `400 Bad Request` when SSID is missing, empty, or longer than 32 bytes, or password is
  longer than 63 bytes.
- `409 Conflict` when another connection attempt is already running.

The request returns immediately; joining the network runs asynchronously.

## 6. OTA endpoints

### `GET /api/ota/server`

Returns the configured OTA server URL.

Example:

```json
{"server_url":"https://example.invalid/firmware"}
```

### `POST /api/ota/server`

Stores the OTA server URL.

Parameter:

| Name | Type | Required | Meaning |
|---|---|---|---|
| `server_url` | string | yes | HTTP or HTTPS URL |

Responses:

- `200 OK`: `{"message":"Server URL saved"}`
- `400 Bad Request`: invalid or missing URL
- `500 Internal Server Error`: URL could not be saved

### `GET /api/ota/check`

Checks whether a firmware update is available.

Responses:

- `200 OK`, update available:
  ```json
  {"available":true,"message":"..."}
  ```
- `200 OK`, device already up to date:
  ```json
  {"available":false,"message":"..."}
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

Example response shape:

```json
{
  "progress": 35,
  "state": "downloading",
  "status": "..."
}
```

| Field | Type | Meaning |
|---|---|---|
| `progress` | number | Progress percentage |
| `state` | string | Machine-readable OTA state |
| `status` | string | Human-readable status message |

The exact set of possible `state` values must be confirmed from the OTA state implementation
before this document is treated as a final contract.

## 7. Web pages

The firmware also serves these HTML pages:

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/` | Dashboard |
| `GET` | `/wifi` | Wi-Fi page |
| `GET` | `/ota` | OTA page |

These are browser pages, not JSON API endpoints.

## 8. Current limitations and items to settle before finalizing the contract

1. **API versioning:** There is currently no `api_version` field or versioned API path.
2. **Sensor freshness:** `/api/sensors` and `/api/heater/status` do not expose reading age or
   freshness. The heater controller has a 5-second safety timeout, but the telemetry response
   can continue showing the last stored value.
3. **Main sensor selection:** The first sensor to report becomes the main sensor for the
   current runtime. There is no API endpoint to select a different main sensor.
4. **Power semantics:** `power` is the effective TRIAC burst-scheduler output percentage, not
   measured electrical power.
5. **Command semantics:** Start and stop return the controller's immediate `running` state.
   They do not provide a long-running operation identifier.
6. **OTA states:** Enumerate the exact `state` strings from the OTA implementation.
7. **Error schema:** Confirm whether every error path consistently uses the same JSON shape.
8. **HTTP authentication/security:** No authentication mechanism is described by the handlers
   documented here. Confirm the intended network threat model before exposing control endpoints
   beyond a trusted local network.
9. **Compatibility with HeatControl:** The existing HeatControl client expects
   `GET /api/status` and fields named `target_temperature`, `heater_enabled`, and `sensor_ok`.
   Those do not match the currently implemented `/api/heater/status` response. The client and
   firmware contract must be reconciled before hardware integration.

## 9. Change policy

- This file is the canonical API specification in the AlcoControl repository.
- Changes to endpoint paths, methods, parameter names, field names, units, or field meanings
  must be reflected here in the same change as the firmware implementation.
- Prefer additive changes where possible.
- A breaking change must be explicitly identified and accompanied by an API versioning decision.
- HeatControl should document its client-side implementation separately and link to this
  canonical specification; the two repositories do not synchronize files automatically.
