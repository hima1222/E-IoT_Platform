#pragma once

#include <Arduino.h>

namespace OwnershipFlow {

// Call once from setup(), after Storage::begin() and AccountPairing::initIdentity().
// Builds the MQTT topics and loads the interval from Storage. Does not touch WiFi:
// WiFi is Portal's job; this module just notices when it is up.
void begin();

// Call every loop(). Once WiFi is up: connects MQTT (retrying every 5 s), sends
// birth + attributes, pumps the client and telemetry publishing.
void loop();

// Portal save hooks.
void onWifiResult(bool ok);
void onMqttCfgChanged();      // new broker host/port
void onSensorCfgChanged();    // new telemetry interval
void onUserSaved();

}  // namespace OwnershipFlow
