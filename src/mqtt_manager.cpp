#include "mqtt_manager.h"
#include "config.h"

#include <WiFiClientSecure.h>
#include <WiFiClient.h>
#include <MQTT.h>  // 256dpi/MQTT

namespace MqttManager {

namespace {
    WiFiClientSecure secureClient;
    WiFiClient plainClient;
    bool usingTls = false;

    MQTTClient client(768);  // leaves packet overhead beyond the 512-byte attributes payload
    MessageCallback userCallback = nullptr;
    bool hasWill = false;
    WillConfig will;
    bool connected = false;

    // Adapts the library's callback signature to ours, forwards to whoever called begin().
    void onRawMessage(String &topic, String &payload) {
        if (userCallback) userCallback(topic, payload);
    }
}  // namespace

// Sets up TLS or plaintext transport, wires the message callback. Call once before connect().
void begin(const char *host, uint16_t port, bool useTls, MessageCallback onMessage) {
    usingTls = useTls;
    userCallback = onMessage;

    if (usingTls) {
#if defined(MQTT_CA_CERT)
        secureClient.setCACert(MQTT_CA_CERT);
#else
        // No CA cert configured — falls back to no server verification.
        // Fine for bring-up, NOT fine for production. Define
        // MQTT_CA_CERT in config.h with your broker's real CA cert.
        secureClient.setInsecure();
        DBGLN("[MqttManager] WARNING: TLS enabled but no CA cert set — connection is unverified.");
#endif
        client.begin(host, port, secureClient);
    } else {
        client.begin(host, port, plainClient);
    }

    client.onMessage(onRawMessage);

    DBG("[MqttManager] Configured for broker protocol ");
    DBG(MQTT_BROKER_PROTOCOL);
    DBGLN(" (256dpi/MQTT client — v3.1.1 only; see mqtt_manager.h for the v5.0 caveat).");
}

// Stores the Last Will; sent to the broker on the next connect() call.
void setWill(const WillConfig &w) {
    will = w;
    hasWill = true;
}

// Applies the Will (if any), then connects. Logs the lwmqtt error + broker
// return code on failure so a bad connect is diagnosable, not just "failed".
bool connect(const String &clientId) {
    if (hasWill) {
        client.setWill(will.topic.c_str(), will.payload.c_str(), will.retained, will.qos);
    }

    if (!client.connect(clientId.c_str())) {
        DBGF("[MqttManager] Connect failed. lwmqtt error=%d, return code=%d\n",
            (int)client.lastError(), (int)client.returnCode());
        connected = false;
        return false;
    }

    DBGLN("[MqttManager] Connected successfully.");   
    connected = true;
    return true;
}

bool publishBirth(const String &topic, const String &payload) {
    return publish(topic, payload, /*retained=*/true, /*qos=*/1);
}

bool publish(const String &topic, const String &payload, bool retained, uint8_t qos) {
    return client.publish(topic, payload, retained, qos);
}

void subscribe(const String &topic, uint8_t qos) {
    client.subscribe(topic, qos);
}

// Pumps the underlying client; detects a drop so isConnected() stays accurate.
void loop() {
    client.loop();
    if (connected && !client.connected()) {
        connected = false;  // caller's next isConnected() check will see the drop
    }
}

void disconnect() {
    client.disconnect();
    connected = false;
}

bool isConnected() {
    return connected && client.connected();
}

}  // namespace MqttManager
