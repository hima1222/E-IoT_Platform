#pragma once
/*
 * portal.h — the web portal (replaces the old dashboard.h / account pairing HTTP API).
 *
 *   Customer portal   http://192.168.4.1/        Wifi | User information | Sensor data
 *   System Admin      http://192.168.4.1/admin   MQTT data setting | Sensor data | Reset all
 *
 * Both live on the SAME IP (the SoftAP). "/admin" only answers after a
 * double reset (DRD); otherwise it replies 403.
 *
 * WiFiManager runs the AP + captive-portal DNS and keeps WiFi in AP+STA mode,
 * so the device stays on the router while the portal is open. Its own pages
 * are blocked; our pages and JS are read from LittleFS (folder /www), not flash.
 *
 * The AP closes on the "Exit from AP mode" button or PORTAL_TIMEOUT_MS after
 * the last user action. The portal opens at boot when no WiFi is saved (or
 * the saved one fails), after a double reset, and on a short button press.
 */

#include <Arduino.h>

namespace Portal {

// Function pointers keep this module independent of sensors / MQTT / reset code;
// main.cpp fills them in. Any may be left null.
struct Hooks {
    String (*sensorJson)()                    = nullptr;  // fresh reading as JSON
    void   (*actuatorCmd)(const String &)     = nullptr;  // "1" / "0"
    bool   (*actuatorOn)()                    = nullptr;
    void   (*onOpen)()                        = nullptr;  // AP just came up
    void   (*onClose)()                       = nullptr;  // AP just went down
    void   (*onWifiResult)(bool ok)           = nullptr;  // result of a "Save" in the Wifi tab
    void   (*onMqttCfgChanged)()              = nullptr;
    void   (*onSensorCfgChanged)()            = nullptr;
    void   (*onUserSaved)()                   = nullptr;
    void   (*onResetAll)()                    = nullptr;  // factory reset (must reboot)
};

void setHooks(const Hooks &hooks);

// Call once in setup(). Tries the saved WiFi (blocking up to WIFI_CONNECT_TIMEOUT_S);
// opens the AP if nothing is saved / it failed / adminUnlocked is true.
void begin(bool adminUnlocked);

// Call every loop(). Non-blocking apart from a WiFi connect after "Save".
void loop();

bool openAp();                     // open the AP now (button press); true if it is up
void closeAp(const char *reason);  // close the AP (never call from inside an HTTP handler)
bool isActive();
bool isAdminUnlocked();

// Same as the Wifi tab's "Save" — used by the BLE pairing path.
void submitWifi(const char *ssid, const char *pass);

}  // namespace Portal
