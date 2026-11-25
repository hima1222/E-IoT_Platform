#pragma once

#include <Arduino.h>

namespace ResetManager {

// Erases the saved WiFi credentials only (user info, MQTT and interval are kept),
// then reboots. With no WiFi saved, the portal AP opens by itself on the next boot.
void softReset();

// Factory reset: WiFi credentials + every saved portal setting, then reboots.
void hardReset();

}  // namespace ResetManager
