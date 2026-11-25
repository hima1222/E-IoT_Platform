#include "storage.h"

#include <LittleFS.h>
#include <ArduinoJson.h>

namespace Storage {

namespace {
    constexpr const char *DIR_CFG  = "/cfg";
    constexpr const char *F_USER   = "/cfg/user.json";
    constexpr const char *F_MQTT   = "/cfg/mqtt.json";
    constexpr const char *F_SENSOR = "/cfg/sensor.json";

    UserInfo  gUser;
    MqttCfg   gMqtt;
    SensorCfg gSensor;
    bool      mounted = false;

    // Everything back to factory values (RAM only — files untouched).
    void setDefaults() {
        memset(&gUser, 0, sizeof(gUser));
        strlcpy(gMqtt.host, MQTT_BROKER_HOST, sizeof(gMqtt.host));
        gMqtt.port   = MQTT_BROKER_PORT;
        gMqtt.custom = false;
        gSensor.intervalSec = SENSOR_PUBLISH_INTERVAL_DEFAULT_MS / 1000;
    }

    bool readJson(const char *path, JsonDocument &doc) {
        File f = LittleFS.open(path, "r");
        if (!f) return false;
        DeserializationError err = deserializeJson(doc, f);
        f.close();
        return err == DeserializationError::Ok;
    }

    // Write to <path>.tmp, then swap in — a power cut mid-write leaves the old file intact.
    bool writeJson(const char *path, const JsonDocument &doc) {
        if (!mounted) return false;
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        File f = LittleFS.open(tmp, "w");
        if (!f) return false;
        size_t n = serializeJson(doc, f);
        f.close();
        if (n == 0) { LittleFS.remove(tmp); return false; }
        LittleFS.remove(path);
        return LittleFS.rename(tmp, path);
    }

    void loadAll() {
        setDefaults();
        JsonDocument d;

        if (readJson(F_USER, d)) {
            strlcpy(gUser.name,   d["name"]   | "", sizeof(gUser.name));
            strlcpy(gUser.email,  d["email"]  | "", sizeof(gUser.email));
            strlcpy(gUser.mobile, d["mobile"] | "", sizeof(gUser.mobile));
            gUser.savedAt = d["ts"] | 0u;
        }

        d.clear();
        if (readJson(F_MQTT, d)) {
            const char *h = d["host"] | "";
            int p = d["port"] | 0;
            if (h[0] != '\0' && p > 0 && p <= 65535) {
                strlcpy(gMqtt.host, h, sizeof(gMqtt.host));
                gMqtt.port   = (uint16_t)p;
                gMqtt.custom = true;
            }
        }

        d.clear();
        if (readJson(F_SENSOR, d)) {
            int s = d["interval"] | 0;
            if (s >= SENSOR_INTERVAL_MIN_SEC && s <= SENSOR_INTERVAL_MAX_SEC) gSensor.intervalSec = (uint16_t)s;
        }
    }
}  // namespace

bool begin() {
    mounted = LittleFS.begin(true);   // true = format on first boot
    if (!mounted) {
        DBGLN("[Storage] LittleFS mount FAILED — using defaults, nothing will be saved.");
        setDefaults();
        return false;
    }
    LittleFS.mkdir(DIR_CFG);          // returns false if it already exists — harmless
    loadAll();
    DBGF("[Storage] LittleFS ok: %u / %u bytes used. MQTT=%s:%u (%s), interval=%us, user=%s\n",
         (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes(),
         gMqtt.host, (unsigned)gMqtt.port, gMqtt.custom ? "custom" : "default",
         (unsigned)gSensor.intervalSec, gUser.savedAt ? "saved" : "none");
    return true;
}

const UserInfo&  user()   { return gUser; }
const MqttCfg&   mqtt()   { return gMqtt; }
const SensorCfg& sensor() { return gSensor; }

bool saveUser(const char *name, const char *email, const char *mobile, uint32_t savedAt) {
    JsonDocument d;
    d["name"] = name;
    d["email"] = email;
    d["mobile"] = mobile;
    d["ts"] = savedAt;
    if (!writeJson(F_USER, d)) return false;
    strlcpy(gUser.name, name, sizeof(gUser.name));
    strlcpy(gUser.email, email, sizeof(gUser.email));
    strlcpy(gUser.mobile, mobile, sizeof(gUser.mobile));
    gUser.savedAt = savedAt;
    return true;
}

bool saveMqtt(const char *host, uint16_t port) {
    if (host == nullptr || host[0] == '\0') {          // "use defaults"
        LittleFS.remove(F_MQTT);
        strlcpy(gMqtt.host, MQTT_BROKER_HOST, sizeof(gMqtt.host));
        gMqtt.port   = MQTT_BROKER_PORT;
        gMqtt.custom = false;
        return true;
    }
    JsonDocument d;
    d["host"] = host;
    d["port"] = port;
    if (!writeJson(F_MQTT, d)) return false;
    strlcpy(gMqtt.host, host, sizeof(gMqtt.host));
    gMqtt.port   = port;
    gMqtt.custom = true;
    return true;
}

bool saveSensor(uint16_t intervalSec) {
    JsonDocument d;
    d["interval"] = intervalSec;
    if (!writeJson(F_SENSOR, d)) return false;
    gSensor.intervalSec = intervalSec;
    return true;
}

void eraseAll() {
    if (mounted) {
        LittleFS.remove(F_USER);
        LittleFS.remove(F_MQTT);
        LittleFS.remove(F_SENSOR);
    }
    setDefaults();
    DBGLN("[Storage] All saved settings erased.");
}

}  // namespace Storage
