#include "sensor_data.h"
#include "logger.h"
#include "config.h"
#include "actuator_control.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <HTTPClient.h>

namespace SensorData {

namespace {
    uint32_t intervalMs = 10000;
    uint32_t lastPublishAt = 0;
    bool enabled = false;
    bool publishRequested = false;

    String buildPayload() {
        JsonDocument doc;
        doc["sensor1"] = random(0, 4096);
        doc["sensor2"] = random(0, 4096);
        doc["sensor3"] = random(0, 4096) / 100.0;
        doc["sensor4"] = random(0, 4096) / 100.0;
        doc["sensor5"] = random(0, 4096);
        doc["actuator"] = ActuatorControl::isOn() ? 1 : 0;
        bool wifiConnected = WiFi.status() == WL_CONNECTED;
        doc["wifi_ssid"] = wifiConnected ? WiFi.SSID() : "";
        doc["rssi"] = wifiConnected ? WiFi.RSSI() : 0;

        String out;
        serializeJson(doc, out);
        return out;
    }
}  // namespace

// Call once settings are loaded — starts the interval timer.
void begin(uint32_t interval) {
    intervalMs = interval;
    lastPublishAt = 0;  // publish on first eligible loop() rather than waiting a full interval
    publishRequested = false;
}

void setInterval(uint32_t interval) {
    intervalMs = interval;
}

void setEnabled(bool e) {
    enabled = e;
}

void actuatorChanged() {
    publishRequested = true;
}

// Posts one dummy reading per interval to the backend's HTTP ingestion endpoint.
void loop() {
    if (!enabled || WiFi.status() != WL_CONNECTED) return;
    if (!publishRequested && millis() - lastPublishAt < intervalMs) return;

    lastPublishAt = millis();
    publishRequested = false;
    String payload = buildPayload();
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    if (!http.begin(client, TELEMETRY_HTTP_URL)) {
        DBGLN("[SensorData] Could not open HTTP telemetry endpoint.");
        return;
    }

    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-Token", DEVICE_TOKEN);
    DBGF("[SensorData] Sending telemetry: %s\n", payload.c_str());
    int status = http.POST(payload);
    http.end();
    if (status >= 200 && status < 300) {
        DBGF("[SensorData] HTTP %d telemetry accepted (%u bytes).\n",
             status, (unsigned)payload.length());
    } else if (status < 0) {
        DBGF("[SensorData] HTTP telemetry error: %s\n",
             HTTPClient::errorToString(status).c_str());
    } else {
        DBGF("[SensorData] HTTP %d telemetry rejected.\n", status);
    }
}

String getCurrentReading() {
    String reading = buildPayload();
    DBGF("[SensorData] Portal reading: %s\n", reading.c_str());
    return reading;
}

}  // namespace SensorData
