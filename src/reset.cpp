#include "reset.h"
#include "config.h"
#include "storage.h"
#include <WiFi.h>

namespace ResetManager {

namespace {
    // Erases the WiFi credentials WiFiManager/ESP32 keep in flash.
    // persistent(true) first: WiFiManager switches it off after saving.
    void eraseWifiCreds() {
        WiFi.persistent(true);
        WiFi.mode(WIFI_STA);
        WiFi.disconnect(true, true);   // (turn radio off, erase stored AP config)
    }
}  // namespace

// Clears the WiFi credentials only — user info, MQTT and interval survive.
void softReset() {
    eraseWifiCreds();
    DBGLN("[ResetManager] Soft reset done — WiFi creds cleared. Rebooting.");
    delay(200);
    ESP.restart();
}

// Factory reset: WiFi credentials + every saved portal setting (LittleFS /cfg).
void hardReset() {
    eraseWifiCreds();
    Storage::eraseAll();
    DBGLN("[ResetManager] Hard reset done — all user-configured data erased. Rebooting.");
    delay(200);
    ESP.restart();
}

}  // namespace ResetManager
