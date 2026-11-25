#pragma once

#include <Arduino.h>

namespace ActuatorControl {

// Configures gpioPin as OUTPUT.
void begin(uint8_t gpioPin);

// Call with the raw payload received on the command topic. "1" drives
// the GPIO HIGH, anything else drives it LOW. A changed state requests
// an immediate telemetry update.
void handleCommand(const String &payload);

bool isOn();

}  // namespace ActuatorControl
