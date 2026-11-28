# E-IoT Platform — ESP32 Firmware

One module per numbered section of `esp32_firmware_checklist.docx`.
Each section is a `src/<name>.h` + `src/<name>.cpp` pair (or, for
Section 10, a single header-only file) with one public API;
`main.cpp` only calls into that API and never touches a section's
internals. Section 9 (Offline Buffering) is descoped by product
decision and not implemented.

## Module map

| Section | Files | Covers |
|---|---|---|
| 1 — Account & Pairing | `portal.h/.cpp`, `storage.h/.cpp`, `account_pairing.h/.cpp`, `data/www/*` | WiFiManager AP+STA portal (customer + System Admin), LittleFS settings, device identity (MAC/UUID), BLE alt-pairing |
| 2 — LED States | `led_states.h/.cpp` | Power/status LED patterns for every connection state |
| 3 — Ownership Flow | `ownership_flow.h/.cpp` | MQTT birth/LWT and attributes using portal settings; HTTP telemetry runs while Wi-Fi is connected |
| 4 — On-Demand Portal | `on_demand_portal.h/.cpp` | Button press classification (short/long/very-long) |
| 5 — Reset | `reset.h/.cpp` | Soft reset (WiFi creds only) / hard reset (all user config) |
| 6 — MQTT | `mqtt_manager.h/.cpp` | Generic MQTT engine (QoS 0/1/2, TLS, Will) other sections build on |
| 7 — Sensor Data | `sensor_data.h/.cpp` | Dummy-stage telemetry: 5 fixed-key values, published on interval |
| 8 — Actuator Control | `actuator_control.h/.cpp` | Local GPIO control; MQTT command topic awaits backend definition |
| 10 — FOTA | `fota.h` (single file) | Task-based OTA: partitioning, SHA-256 verify, rollback safety, version reporting |
| 11 — Edge/SmartConfig Variant | `edge_smartconfig.h/.cpp` | Alternate path: SmartConfig pairing + Firebase RTDB instead of AP-portal + MQTT |
| 12 — Backend Alignment | `docs/BACKEND_CONTRACT.md` (if present) | Topic/payload contract reference, not firmware code |

Plus two cross-cutting pieces that aren't numbered sections:

- **`config.h`** — every constant, credential placeholder, and
  feature toggle in one place. Includes the `DEBUG_ENABLE` / `DBG*`
  macro system (see below) and two compile-time size toggles:
  `ENABLE_BLE_PAIRING` and `USE_EDGE_SMARTCONFIG_VARIANT`.
- **`health_check.h/.cpp`** — periodic heap and per-task stack
  logging. Tracks the main loop task automatically; other tasks
  (currently just Section 10's FOTA task) are registered via
  `HealthCheck::trackTask()`.

## Two build variants, one compile-time flag

`config.h`'s `USE_EDGE_SMARTCONFIG_VARIANT` picks between:
- **0 (default): the primary path** — Sections 1–8 + 10, AP-portal/BLE
  pairing, MQTT backend.
- **1: the Edge/SmartConfig variant** — Section 11 only, SmartConfig
  pairing, Firebase backend.

They're mutually exclusive at both runtime (`main.cpp`'s `#if`
branches) and compile time (`edge_smartconfig.cpp`'s FirebaseClient
dependency is entirely excluded from the binary when this is 0 — see
"Storage" below).

## Debug logging

Every `Serial.print*` call in the project goes through `config.h`'s
`DBG` / `DBGLN` / `DBGF` macros (and `Serial.begin()` through
`DBG_INIT`), gated by a single `DEBUG_ENABLE` flag. Set it to `0` for
a release build with zero logging overhead — the macros compile to
nothing, rather than just going silent at runtime.

## Storage

Two things keep this project's flash footprint under control on the
default 4MB ESP32:
- `platformio.ini` sets `board_build.partitions = min_spiffs.csv`
  (bigger OTA app partitions than the default table — settings live in
  LittleFS, while device identity and FOTA version use NVS).
- `ENABLE_BLE_PAIRING` and `USE_EDGE_SMARTCONFIG_VARIANT` in
`config.h` aren't just runtime switches — set them appropriately
to exclude optional code at build time.
- The default release build disables BLE (`ENABLE_BLE_PAIRING = 0`)
and the Edge/Firebase variant (`USE_EDGE_SMARTCONFIG_VARIANT = 0`)
to minimize flash usage. FirebaseClient is not in `lib_deps` in
the default build; restore it and enable the Edge variant together
when that variant is required.

## Health check monitor

Logs free heap, min-ever-free heap, largest allocatable block, and
stack high-water mark for the main loop task + any tracked task,
once every `HEALTH_CHECK_INTERVAL_MS` (`config.h`, default 60s).
Warns if a task's free stack drops below `STACK_WARN_WORDS`. Register
additional tasks to watch with `HealthCheck::trackTask(name, handle)`.

## Build

```
pio run
pio run -t upload
pio device monitor
```

Before building, fill in Firebase credentials if using the Edge
variant, any production TLS certificate, and actual GPIO assignments.
The primary path uses broker `206.189.145.41:1883`; paste the server-issued
device token into `DEVICE_TOKEN` in `src/config.h` before building and
uploading the firmware. The token is not entered in the admin portal.
MQTT is unencrypted on port 1883 and FOTA uses plain HTTP by default, so
do not treat those links as confidential.

The admin portal's **Check for updates now** button queues an immediate
device-side deployment check. The firmware polls the controlled-deployment
exchange at `POST /api/v1/fota/control/<device UUID>/exchange` every minute.
Sync requests contain the device token, current version, and a unique request
ID; the returned deployment command supplies its ID, version, SHA-256, and
download URL. The device downloads with the `X-Device-Token` header and reports
`ACKNOWLEDGED`, `DOWNLOADING`, `DOWNLOADED`, `VERIFIED`, `UPDATING`, then
`UPDATED` after reboot through the same exchange endpoint.

The device also subscribes to
`v2/operators/devices/<device UUID>/fota/deploy/request` for prompt deployment
checks; polling remains the fallback. The UUID in the backend deployment must
match the backend device ID and the device token must be registered for that
backend device. By default, the firmware uses its local UUID and `DEVICE_TOKEN`;
set `FOTA_DEVICE_ID` and `FOTA_DEVICE_TOKEN` in `src/config.h` when the backend
uses a separate FOTA identity. This project currently uses
`http://206.189.145.41:5173` as its FOTA API base URL.
Uploading a binary to the firmware repository alone does not deploy it; start
a controlled deployment for the matching device in the dashboard.

MQTT status and attributes use `v1/devices/<token>/status` and
`v1/devices/<token>/attributes`. Online status is retained and refreshed every
30 seconds; the retained offline Last Will is published by the broker after an
unexpected disconnect. Telemetry uses the demonstrated HTTP
ingestion endpoint `http://206.189.145.41:5173/api/v1/telemetry` with
the `X-Device-Token` header. The payload contains `sensor1` through
`sensor5`, `actuator`, `wifi_ssid`, and `rssi` (Wi-Fi signal strength in
dBm; `0` when disconnected). Sensor values remain dummy samples until the
hardware channel pin/type/ranges are supplied. The
backend has not documented an actuator-command topic, so remote MQTT
actuation is not enabled.


## Web portals (WiFiManager + LittleFS)

Both portals share the SoftAP IP **192.168.4.1** (SSID/password in `config.h`).

| URL | Tabs | Available |
|---|---|---|
| `/` | Wifi · User information · Sensor data (+ actuator) | whenever the AP is open |
| `/admin` | MQTT data setting · Sensor data (+ interval) · Firmware update · Reset all | only after a **double reset (DRD)**, then user/password login |

- The AP opens: at boot with no saved WiFi (or a failed one), after a double
  reset, and on a short button press. It closes on **Exit from AP mode** or
  `PORTAL_TIMEOUT_MS` (15 min) after the last action.
- AP and STA run together (`WIFI_AP_STA`), so the device stays on the router
  while the portal is open.
- Saving a tab shows the saved data read-only in that tab (with an Edit button).
- Pages/JS live in `data/www/` and are flashed to LittleFS:
  `pio run -t uploadfs` (after every change to `data/`), then `pio run -t upload`.
- Settings are JSON files in LittleFS `/cfg/` (`user`, `mqtt`, `sensor`); WiFi
  credentials are kept by WiFiManager/ESP32.
- Every buffer has an explicit size — see "Buffer sizes" in `config.h`.
- Portal actions are logged on serial with the `[Portal]` prefix.
