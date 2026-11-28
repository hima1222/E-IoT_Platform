/* SECTION 3 — OWNERSHIP FLOW (implementation)
  Part A — MQTT: connect, birth/LWT and attributes; HTTP telemetry runs independently
  Part B — public begin()/loop() and the "something changed" hooks

  Settings come from Storage (LittleFS): broker host/port, user info, interval.
  WiFi credentials are owned by WiFiManager (see portal.cpp).
  Requires the 256dpi/MQTT library (via mqtt_manager.h/.cpp).
 */

#include "ownership_flow.h"
#include "account_pairing.h"
#include "led_states.h"
#include "config.h"
#include "storage.h"
#include "sensor_data.h"
#include "actuator_control.h"
#include "mqtt_manager.h"
#include "fota.h"

#include <ArduinoJson.h>
#include <WiFi.h>

namespace OwnershipFlow {

// Part A — MQTT
namespace {
    String topicStatus, topicAttributes, topicFotaDeployRequest;
    bool mqttConnected = false;
    bool onlineStatusPublished = false;
    uint32_t lastStatusPublishMs = 0;
    uint32_t lastStatusPublishAttemptMs = 0;

    bool     wifiWasUp = false;
    uint32_t wifiUpAt = 0;
    uint32_t lastReconnectAttempt = 0;
    constexpr uint32_t RECONNECT_INTERVAL_MS = 5000;
    constexpr uint32_t MQTT_SETTLE_MS = 1000;   // let the WiFi link settle before MQTT (avoids lwmqtt error -5)
    constexpr uint32_t STATUS_INTERVAL_MS = 30000;
    constexpr uint32_t STATUS_RETRY_INTERVAL_MS = 5000;

    void buildTopics() {
        const String prefix = "v1/devices/" DEVICE_TOKEN "/";
        topicStatus = prefix + "status";
        topicAttributes = prefix + "attributes";
        topicFotaDeployRequest = "v2/operators/devices/" + Fota::getBackendDeviceId() +
                                 "/fota/deploy/request";
    }

    void onMqttMessage(const String &topic, const String &payload) {
        if (topic != topicFotaDeployRequest) return;

        JsonDocument request;
        DeserializationError err = deserializeJson(request, payload);
        if (err || !request["request_id"].is<const char *>() ||
            !request["version"].is<const char *>()) {
            DBGLN("[OwnershipFlow] Ignoring malformed FOTA deployment notification.");
            return;
        }

        DBGF("[OwnershipFlow] FOTA deployment notification received for v%s.\n",
             request["version"].as<const char *>());
        Fota::requestUpdateCheck();
    }

    void publishAttributes() {
        if (!mqttConnected || !MqttManager::isConnected()) return;

        const Storage::UserInfo &user = Storage::user();
        const Storage::MqttCfg &mqtt = Storage::mqtt();
        const Storage::SensorCfg &sensor = Storage::sensor();
        String ip = WiFi.localIP().toString();
        String mac = AccountPairing::getMac();

        JsonDocument doc;
        doc["user_name"] = user.name;
        doc["user_email"] = user.email;
        doc["user_mobile"] = user.mobile;
        doc["wifi_ssid"] = WiFi.SSID();
        doc["wifi_rssi"] = WiFi.RSSI();
        doc["wifi_ip"] = ip;
        doc["wifi_mac"] = mac;
        doc["mqtt_host"] = mqtt.host;
        doc["mqtt_port"] = mqtt.port;
        doc["interval_s"] = sensor.intervalSec;
        doc["fw_version"] = Fota::getCurrentVersion();

        char payload[513];
        size_t payloadSize = measureJson(doc);
        if (payloadSize > 512 || serializeJson(doc, payload, sizeof(payload)) != payloadSize) {
            DBGF("[OwnershipFlow] Attributes payload is too large (%u bytes); not published.\n",
                 (unsigned)payloadSize);
            return;
        }
        bool published = MqttManager::publish(topicAttributes, payload, /*retained=*/false, /*qos=*/1);
        DBGF("[OwnershipFlow] Attributes publish %s (%u bytes).\n",
             published ? "queued" : "FAILED", (unsigned)payloadSize);
    }

    // Connects and starts publishing immediately; no registration/ack handshake is defined by the backend.
    bool connectMqtt() {
        if (DEVICE_TOKEN[0] == '\0') {
            DBGLN("[OwnershipFlow] MQTT device token is empty; set DEVICE_TOKEN in config.h.");
            return false;
        }
        DBGF("[OwnershipFlow] Using config.h device token (%u characters).\n",
             (unsigned)strlen(DEVICE_TOKEN));

        buildTopics();

        const Storage::MqttCfg &m = Storage::mqtt();   // static storage: the client keeps this pointer
        DBGF("[OwnershipFlow] MQTT connecting to %s:%u (%s)\n", m.host, (unsigned)m.port, m.custom ? "custom" : "default");
        MqttManager::begin(m.host, m.port, MQTT_USE_TLS, onMqttMessage);

        MqttManager::WillConfig will;
        will.topic = topicStatus;
        will.payload = "{\"status\":\"offline\"}";
        will.retained = true;
        will.qos = 1;
        MqttManager::setWill(will);

        String mac = AccountPairing::getMac();
        mac.replace(":", "");
        String clientId = "eiot_" + mac;
        if (!MqttManager::connect(clientId)) {
            DBGLN("[OwnershipFlow] MQTT connect failed.");
            return false;
        }

        lastStatusPublishAttemptMs = millis();
        onlineStatusPublished = MqttManager::publishBirth(topicStatus, "{\"status\":\"online\"}");
        if (onlineStatusPublished) {
            lastStatusPublishMs = lastStatusPublishAttemptMs;
        } else {
            DBGLN("[OwnershipFlow] Initial online status publish failed.");
        }
        MqttManager::subscribe(topicFotaDeployRequest, 1);
        DBGF("[OwnershipFlow] Subscribed to FOTA deployment notifications for device %s.\n",
             Fota::getBackendDeviceId().c_str());
        mqttConnected = true;
        LedStates::setState(LedStates::State::CLOUD_CONFIRMED);
        publishAttributes();
        return true;
    }

    void markMqttDown() {
        mqttConnected = false;
        onlineStatusPublished = false;
        LedStates::setState(LedStates::State::CLOUD_DISCONNECTED);
    }

    // Drops the broker link and schedules a fresh connect (new network / new broker).
    void reconnectSoon() {
        if (mqttConnected) {
            MqttManager::disconnect();
            markMqttDown();
        }
        lastReconnectAttempt = 0;
        wifiUpAt = millis();
        LedStates::setState(LedStates::State::CLOUD_PENDING);
    }
}  // namespace

// Part B — public API
void begin() {
    buildTopics();
    SensorData::begin((uint32_t)Storage::sensor().intervalSec * 1000UL);
    ActuatorControl::begin(GPIO_ACTUATOR_PIN);
}

void onWifiResult(bool ok) {
    if (!ok) return;
    DBGLN("[OwnershipFlow] WiFi saved — reconnecting MQTT to publish network attributes.");
    reconnectSoon();
}
void onMqttCfgChanged()   { DBGLN("[OwnershipFlow] Broker settings changed — reconnecting MQTT."); reconnectSoon(); }
void onSensorCfgChanged() {
    uint32_t ms = (uint32_t)Storage::sensor().intervalSec * 1000UL;
    SensorData::setInterval(ms);
    DBGF("[OwnershipFlow] Telemetry interval now %lu ms.\n", (unsigned long)ms);
    publishAttributes();
}
void onUserSaved() { publishAttributes(); }

// WiFi up -> HTTP telemetry + retry MQTT connection and pump MQTT client.
void loop() {
    bool up = WiFi.status() == WL_CONNECTED;
    if (up && !wifiWasUp) {
        wifiWasUp = true;
        SensorData::setEnabled(true);
        wifiUpAt = millis();
        WiFi.setSleep(false);
        LedStates::setState(LedStates::State::CLOUD_PENDING);
    } else if (!up && wifiWasUp) {
        wifiWasUp = false;
        SensorData::setEnabled(false);
        DBGLN("[OwnershipFlow] WiFi lost.");
    }

    if (!up) {
        if (mqttConnected) markMqttDown();
        return;
    }

    SensorData::loop();

    if (!mqttConnected) {
        if (millis() - wifiUpAt < MQTT_SETTLE_MS) return;
        if (lastReconnectAttempt != 0 && millis() - lastReconnectAttempt < RECONNECT_INTERVAL_MS) return;
        lastReconnectAttempt = millis();
        connectMqtt();
        return;
    }

    MqttManager::loop();
    if (!MqttManager::isConnected()) {
        markMqttDown();
        return;
    }

    uint32_t now = millis();
    if ((!onlineStatusPublished &&
         now - lastStatusPublishAttemptMs >= STATUS_RETRY_INTERVAL_MS) ||
        (onlineStatusPublished &&
         now - lastStatusPublishMs >= STATUS_INTERVAL_MS)) {
        lastStatusPublishAttemptMs = now;
        onlineStatusPublished = MqttManager::publishBirth(topicStatus, "{\"status\":\"online\"}");
        if (onlineStatusPublished) {
            lastStatusPublishMs = now;
        } else {
            DBGLN("[OwnershipFlow] Online status heartbeat publish failed; will retry.");
        }
    }
}

}  // namespace OwnershipFlow
