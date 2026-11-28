#include <ArduinoJson.h>
#include <MQTT.h>
#include <WiFi.h>
#include <WiFiClient.h>

// Replace these values with the Wi-Fi credentials and device token from your server.
const char *WIFI_SSID = "YOUR_WIFI_SSID";
const char *WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
const char *MQTT_BROKER = "206.189.145.41";
const uint16_t MQTT_PORT = 1883;
const char *DEVICE_TOKEN = "PASTE_DEVICE_TOKEN_FROM_SERVER";

const unsigned long PUBLISH_INTERVAL_MS = 5000;
const unsigned long STATUS_INTERVAL_MS = 30000;
const unsigned long MQTT_RETRY_INTERVAL_MS = 3000;
const unsigned long WIFI_RETRY_INTERVAL_MS = 10000;

WiFiClient wifiClient;
MQTTClient mqtt(512);

String statusTopic;
String telemetryTopic;
String attributesTopic;
unsigned long lastPublishMs = 0;
unsigned long lastStatusPublishMs = 0;
unsigned long lastMqttAttemptMs = 0;
unsigned long lastWifiAttemptMs = 0;
unsigned long lastStatusAttemptMs = 0;
bool configurationValid = false;
bool wifiWasConnected = false;
bool onlineStatusPublished = false;

bool publishAttributes();

bool publishOnlineStatus() {
  if (!mqtt.publish(statusTopic, "{\"status\":\"online\"}", true, 1)) {
    Serial.println("Connected, but publishing online status failed.");
    return false;
  }
  Serial.println("Published retained online status.");
  return true;
}

bool connectMqtt() {
  String macAddress = WiFi.macAddress();
  macAddress.replace(":", "");
  const String clientId = "eiot_" + macAddress;

  mqtt.setWill(statusTopic.c_str(), "{\"status\":\"offline\"}", true, 1);
  if (!mqtt.connect(clientId.c_str())) {
    Serial.printf("MQTT connection failed (error=%d, code=%d)\n",
                  static_cast<int>(mqtt.lastError()),
                  static_cast<int>(mqtt.returnCode()));
    return false;
  }

  lastStatusAttemptMs = millis();
  onlineStatusPublished = publishOnlineStatus();
  if (onlineStatusPublished) {
    lastStatusPublishMs = lastStatusAttemptMs;
  }
  publishAttributes();
  Serial.println("Connected to the E-IoT MQTT broker.");
  return true;
}

bool publishTelemetry() {
  JsonDocument doc;
  doc["wifi_ssid"] = WiFi.SSID();
  doc["rssi"] = WiFi.RSSI();
  doc["sensor1"] = 231;
  doc["sensor2"] = 308;
  doc["sensor3"] = 9.16;
  doc["sensor4"] = 12.9;
  doc["sensor5"] = 1338;
  doc["actuator"] = 0;

  char payload[256];
  const size_t payloadSize = measureJson(doc);
  if (payloadSize >= sizeof(payload) ||
      serializeJson(doc, payload, sizeof(payload)) != payloadSize) {
    Serial.println("Telemetry payload does not fit in the output buffer.");
    return false;
  }

  if (!mqtt.publish(telemetryTopic, payload)) {
    Serial.println("Telemetry publish failed.");
    return false;
  }

  Serial.printf("Published %s: %s\n", telemetryTopic.c_str(), payload);
  return true;
}

bool publishAttributes() {
  JsonDocument doc;
  doc["wifi_ssid"] = WiFi.SSID();
  doc["wifi_rssi"] = WiFi.RSSI();
  doc["wifi_ip"] = WiFi.localIP().toString();

  char payload[192];
  const size_t payloadSize = measureJson(doc);
  if (payloadSize >= sizeof(payload) ||
      serializeJson(doc, payload, sizeof(payload)) != payloadSize) {
    Serial.println("Attributes payload does not fit in the output buffer.");
    return false;
  }

  if (!mqtt.publish(attributesTopic, payload, false, 1)) {
    Serial.println("Attributes publish failed.");
    return false;
  }

  Serial.printf("Published %s: %s\n", attributesTopic.c_str(), payload);
  return true;
}

void setup() {
  Serial.begin(115200);

  if (DEVICE_TOKEN[0] == '\0' ||
      String(DEVICE_TOKEN) == "PASTE_DEVICE_TOKEN_FROM_SERVER") {
    Serial.println("Set DEVICE_TOKEN to the token issued by your E-IoT server.");
    return;
  }

  statusTopic = String("v1/devices/") + DEVICE_TOKEN + "/status";
  telemetryTopic = String("v1/devices/") + DEVICE_TOKEN + "/telemetry";
  attributesTopic = String("v1/devices/") + DEVICE_TOKEN + "/attributes";
  configurationValid = true;

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  mqtt.begin(MQTT_BROKER, MQTT_PORT, wifiClient);
  Serial.println("Connecting to Wi-Fi...");
}

void loop() {
  if (!configurationValid) return;

  const unsigned long now = millis();

  if (WiFi.status() != WL_CONNECTED) {
    wifiWasConnected = false;
    if (now - lastWifiAttemptMs >= WIFI_RETRY_INTERVAL_MS) {
      lastWifiAttemptMs = now;
      WiFi.reconnect();
      Serial.println("Retrying Wi-Fi connection...");
    }
    return;
  }

  if (!wifiWasConnected) {
    wifiWasConnected = true;
    Serial.print("Wi-Fi connected: ");
    Serial.println(WiFi.localIP());
  }

  if (!mqtt.connected()) {
    onlineStatusPublished = false;
    if (now - lastMqttAttemptMs >= MQTT_RETRY_INTERVAL_MS) {
      lastMqttAttemptMs = now;
      connectMqtt();
    }
    return;
  }

  mqtt.loop();
  if (!mqtt.connected()) {
    onlineStatusPublished = false;
    return;
  }

  if ((!onlineStatusPublished &&
       now - lastStatusAttemptMs >= MQTT_RETRY_INTERVAL_MS) ||
      (onlineStatusPublished &&
       now - lastStatusPublishMs >= STATUS_INTERVAL_MS)) {
    lastStatusAttemptMs = now;
    onlineStatusPublished = publishOnlineStatus();
    if (onlineStatusPublished) {
      lastStatusPublishMs = now;
    }
  }

  if (now - lastPublishMs >= PUBLISH_INTERVAL_MS) {
    lastPublishMs = now;
    publishTelemetry();
  }
}
