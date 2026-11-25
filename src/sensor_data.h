#pragma once

#include <Arduino.h>

namespace SensorData {

// Call once after Storage has loaded the publish interval.
void begin(uint32_t intervalMs);

// Update the interval at runtime (e.g. if the app changes it later
// via a config message — not implemented yet, but the hook exists).
void setInterval(uint32_t intervalMs);

// Gate HTTP publishing on/off. Ownership Flow enables it when WiFi connects.
void setEnabled(bool enabled);

// Requests a telemetry packet on the next connected loop after the actuator changes.
void actuatorChanged();

// Call every loop() iteration. Posts at most once per interval while WiFi is connected.
void loop();

// Generates and returns a fresh reading as JSON, independent of the
// HTTP publish cycle above — used by the dashboard's Sensor Data card.
// Safe to call anytime.
String getCurrentReading();

}  // namespace SensorData
