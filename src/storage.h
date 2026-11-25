#pragma once
/*
 * storage.h — everything the portal saves lives here, as small JSON files
 * on LittleFS (/cfg/user.json, /cfg/mqtt.json, /cfg/sensor.json).
 *
 * WiFi credentials are NOT stored here — WiFiManager/ESP32 keep those in
 * their own flash area. Everything else the web portal edits is.
 *
 * Every string is a fixed-size char array (sizes in config.h) — no
 * String objects held long-term, so RAM use is known at compile time.
 */

#include <Arduino.h>
#include "config.h"

namespace Storage {

struct UserInfo {
    char     name[USER_NAME_MAX_LEN + 1];
    char     email[EMAIL_MAX_LEN + 1];
    char     mobile[MOBILE_MAX_LEN + 1];
    uint32_t savedAt;            // unix seconds (phone clock); 0 = never saved
};

struct MqttCfg {
    char     host[MQTT_HOST_MAX_LEN + 1];
    uint16_t port;
    bool     custom;             // false = config.h defaults are in use
};

struct SensorCfg {
    uint16_t intervalSec;        // telemetry publish interval
};

// Mounts LittleFS (formats it on first boot) and loads every saved
// setting, falling back to the config.h defaults. Returns false if the
// filesystem could not be mounted (defaults are used, nothing persists).
bool begin();

const UserInfo&  user();
const MqttCfg&   mqtt();
const SensorCfg& sensor();

bool saveUser(const char *name, const char *email, const char *mobile, uint32_t savedAt);
bool saveMqtt(const char *host, uint16_t port);   // empty host -> back to the config.h defaults
bool saveSensor(uint16_t intervalSec);

// Deletes every saved setting (the web files under /www are kept).
void eraseAll();

}  // namespace Storage
