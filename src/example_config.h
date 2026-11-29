#pragma once
// config.h — every setting and feature toggle for this firmware, in one
// place. Logging macros (DBG/DBGLN/DBGF) live in logger.h, not here.

#include "logger.h"

// ---- Compile-time feature toggles (also affect flash usage — see README) ----

#define ENABLE_BLE_PAIRING          0   // 0 = drop the whole ESP32 BLE Arduino library from the build
#define USE_EDGE_SMARTCONFIG_VARIANT 0  // 1 = build the Firebase/SmartConfig variant instead of the primary path;
                                          // when 0, FirebaseClient + its bundled TLS stack are excluded entirely

// ---- Section 1 — Account & Pairing: SoftAP portal (WiFiManager) + BLE ----
#define AP_SSID        "ap portal"        // portal WiFi network name
#define AP_PASSWORD    "password"   // must be 8-63 chars (WPA2 minimum)
#define PORTAL_TIMEOUT_MS      (15UL * 60UL * 1000UL)  // AP closes itself this long after the last user action
#define WIFI_CONNECT_TIMEOUT_S 30                       // STA connect attempt limit (boot + "Save" in the portal)

// System Admin login (portal "/admin"). Only reachable after a double reset (DRD).
// Plain HTTP, so this is a convenience gate, not strong security — change both.
#define ADMIN_USER             "admin"
#define ADMIN_PASS             "admin123"
#define ADMIN_MAX_LOGIN_FAILS  5                        // locked until the next double reset

// ---- Buffer sizes — every string / JSON buffer in the portal + storage has an explicit size ----
#define SSID_MAX_LEN       32     // WiFi standard
#define PASS_MAX_LEN       63     // WPA2 standard
#define USER_NAME_MAX_LEN  40
#define EMAIL_MAX_LEN      64
#define MOBILE_MAX_LEN     16
#define MQTT_HOST_MAX_LEN  64
#define HTTP_BODY_MAX      320    // largest accepted JSON request body (bytes)
#define JSON_OUT_MAX       1024   // largest JSON reply (bytes) — sized for the network list
#define PORTAL_NET_MAX     16     // networks kept from a scan
#define SENSOR_INTERVAL_MIN_SEC 1
#define SENSOR_INTERVAL_MAX_SEC 3600

// DRD (double reset) now opens the System Admin portal. 1 = also do the old
// FOTA manual rollback on a double reset (not recommended — one gesture, two meanings).
#define FOTA_DRD_ROLLBACK  0

#define BLE_DEVICE_NAME_PREFIX "SD-"       // advertised name becomes "SD-<last 4 MAC bytes>"

// ---- Section 2 — LED States ----
#define LED_PIN_POWER   2   // red — solid whenever the board has power
#define LED_PIN_STATUS  4   // blue — animated per connection state

// ---- Section 3/6 — Ownership Flow + MQTT broker ----
#define MQTT_BROKER_HOST   "broker.example.com"   // your MQTT broker hostname or IP
#define MQTT_BROKER_PORT   1883
#define MQTT_USE_TLS       0                        // 1 = TLS (needs MQTT_CA_CERT below), 0 = plaintext
#define DEVICE_TOKEN       "paste the server-issued device token here"
#define SENSOR_PUBLISH_INTERVAL_DEFAULT_MS 10000   // default telemetry interval, overridden by the app during pairing
#define GPIO_ACTUATOR_PIN  26                        // Section 8 actuator pin

// ---- Section 4/5 — shared provisioning button (short/long/very-long press) ----
#define BUTTON_PIN                 0     // ESP32 DevKit BOOT button (active-low); adjust for your board
#define BUTTON_DEBOUNCE_MS         50
#define BUTTON_LONG_PRESS_MS       3000   // held this long -> soft reset (Section 5)
#define BUTTON_VERY_LONG_PRESS_MS  8000   // held this long -> hard reset (Section 5)

// ---- Section 6 — MQTT client details ----
#define MQTT_BROKER_PROTOCOL "3.1.1"   // logged at connect time; this client only implements 3.1.1, not v5
// NOTE: must be a #define (macro), not `static const char*` — mqtt_manager.cpp
// checks it with #if defined(...), which only works on macros.
#define MQTT_CA_CERT \
"-----BEGIN CERTIFICATE-----\n" \
"REPLACE_WITH_YOUR_BROKER_CA_CERT\n" \
"-----END CERTIFICATE-----\n"

// ---- Section 10 — FOTA ----
#define HW_ID                   "esp32-devkit-v1"
#define FOTA_BASE_URL           "http://your-fota-server.example.com"
#define FOTA_DEVICE_ID          ""       // optional backend device ID; blank uses the local UUID
#define FOTA_DEVICE_TOKEN       ""       // optional FOTA token; blank reuses DEVICE_TOKEN
#define FOTA_CHECK_INTERVAL_MS  (60UL * 1000UL)                // poll controlled deployments every minute
#define FOTA_HTTP_TIMEOUT_MS    15000
#define FOTA_TASK_STACK_WORDS   8192
#define FOTA_TASK_PRIORITY      1
#define FOTA_TASK_CORE          1

// ---- Section 11 — Edge/SmartConfig Variant (Firebase) ----
#define FIREBASE_API_KEY       "your-web-api-key"    // Firebase Console → Project Settings → Web API Key
#define FIREBASE_USER_EMAIL    "devices@yourapp.example"   // TODO — a dedicated Firebase Auth user for this device fleet
#define FIREBASE_USER_PASSWORD "..."                         // TODO
#define FIREBASE_DATABASE_URL  "https://your-project-id-default-rtdb.firebaseio.com/"

#define SMARTCONFIG_TIMEOUT_MS           60000
#define WIFI_CONNECT_TIMEOUT_MS_FALLBACK 15000
#define FIREBASE_CONFIG_POLL_MS          (5UL * 60UL * 1000UL)

// ---- Health Check Monitor — heap/stack logging, not a numbered section ----
#define HEALTH_CHECK_INTERVAL_MS   (60UL * 1000UL)   // how often to log heap/stack stats
#define STACK_WARN_WORDS           256                // warn if a task's free stack drops below this (~1KB on ESP32)
