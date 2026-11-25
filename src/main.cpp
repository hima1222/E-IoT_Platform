#include <Arduino.h>
#include "config.h"
#include "storage.h"           // LittleFS settings (user info, MQTT, interval)
#include "portal.h"             // Section 1 — web portals (WiFiManager + LittleFS pages)
#include "account_pairing.h"    // Section 1 — device identity + BLE alternative
#include "led_states.h"          // Section 2 — LED States
#include "ownership_flow.h"       // Section 3 — Ownership Flow
#include "on_demand_portal.h"      // Section 4 — On-Demand Portal (button)
#include "reset.h"                  // Section 5 — Reset
#include "fota.h"
#include "edge_smartconfig.h"
#include "health_check.h"
#include "sensor_data.h"
#include "actuator_control.h"

// Wires the modules together — each is called through its own public API only.

// Section 4 press classification -> portal / Section 5 reset.
void onButtonPress(OnDemandPortal::PressType type) {
    switch (type) {
        case OnDemandPortal::PressType::SHORT:
            DBGLN("[Section 4] Button short-press — opening the AP portal.");
            Portal::openAp();
            break;
        case OnDemandPortal::PressType::LONG:
            ResetManager::softReset();   // reboots internally
            break;
        case OnDemandPortal::PressType::VERY_LONG:
            ResetManager::hardReset();    // reboots internally
            break;
    }
}

// Connects the portal to the rest of the firmware.
void wirePortal() {
    Portal::Hooks h;
    h.sensorJson   = SensorData::getCurrentReading;
    h.actuatorCmd  = ActuatorControl::handleCommand;
    h.actuatorOn   = ActuatorControl::isOn;
    h.onOpen = []() {
        LedStates::setPortalOverlay(true);
        AccountPairing::bleStart();
    };
    h.onClose = []() {
        LedStates::setPortalOverlay(false);
        AccountPairing::bleStop();
    };
    h.onWifiResult = [](bool ok) {
        AccountPairing::bleReportStatus(ok ? "connected" : "failed");
        OwnershipFlow::onWifiResult(ok);
    };
    h.onMqttCfgChanged   = OwnershipFlow::onMqttCfgChanged;
    h.onSensorCfgChanged = OwnershipFlow::onSensorCfgChanged;
    h.onUserSaved        = OwnershipFlow::onUserSaved;
    h.onResetAll         = ResetManager::hardReset;
    Portal::setHooks(h);
    AccountPairing::setBleCredsCallback(Portal::submitWifi);
}

// Boot order matters: FOTA self-test first (may reboot before anything else
// starts), then health check, then the primary path or the Firebase variant.
void setup() {
    DBG_INIT(115200);
    delay(300);

    Fota::begin();  // boot info, double-reset detection, self-test/confirm

    HealthCheck::begin();
    HealthCheck::trackTask("TaskFota", Fota::getTaskHandle());

    // Primary path and the Firebase/SmartConfig variant (Section 11) are mutually exclusive.
    #if USE_EDGE_SMARTCONFIG_VARIANT
        AccountPairing::initIdentity();   // still want stable MAC/UUID under this variant
        EdgeSmartConfig::begin();
    #else
        Storage::begin();                   // mount LittleFS + load saved settings first
        LedStates::begin();
        AccountPairing::setModelInfo("smart-device-v1", "0.1.0");
        AccountPairing::initIdentity();
        OwnershipFlow::begin();
        OnDemandPortal::begin(BUTTON_PIN, onButtonPress);
        wirePortal();

        DBGLN("=== Device Identity ===");
        DBGLN("MAC:  " + AccountPairing::getMac());
        DBGLN("UUID: " + AccountPairing::getUuid());
        DBGLN(AccountPairing::getRegistrationPayload());

        LedStates::setState(LedStates::State::CONNECTING_WIFI);
        Portal::begin(Fota::drdTriggered());   // saved WiFi -> connect; else/DRD -> open the AP
    #endif
}

void loop() {
    HealthCheck::loop();

    #if USE_EDGE_SMARTCONFIG_VARIANT
        EdgeSmartConfig::loop();
    #else
        Portal::loop();
        AccountPairing::loop();
        LedStates::loop();
        OwnershipFlow::loop();
        OnDemandPortal::loop();
    #endif
}
