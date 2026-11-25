#include "account_pairing.h"
#include "config.h"

#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_system.h>
#if ENABLE_BLE_PAIRING
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#endif

namespace AccountPairing {

// ============================================================
//  Part A — Device identity
// ============================================================
namespace {
    Preferences prefs;
    String deviceMac;
    String deviceUuid;
    String modelName = "smart-device";
    String fwVersion = "0.1.0";
    bool identityInitialized = false;

    // Random v4-style UUID, generated once and persisted in NVS.
    String generateUuid() {
        uint8_t b[16];
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)esp_random();
        b[6] = (b[6] & 0x0F) | 0x40;  // version 4
        b[8] = (b[8] & 0x3F) | 0x80;  // variant 10

        char buf[37];
        snprintf(buf, sizeof(buf),
            "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
            b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
        return String(buf);
    }
}  // namespace

// Reads the MAC, loads (or creates + saves) the UUID.
void initIdentity() {
    if (identityInitialized) return;
    identityInitialized = true;

    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        char formatted[18];
        snprintf(formatted, sizeof(formatted), "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        deviceMac = formatted;
    } else {
        deviceMac = WiFi.macAddress();
        DBGLN("[AccountPairing] Could not read station MAC directly; using WiFi fallback.");
    }

    prefs.begin("dev_id", false);
    deviceUuid = prefs.getString("uuid", "");
    if (deviceUuid.length() == 0) {
        deviceUuid = generateUuid();
        prefs.putString("uuid", deviceUuid);
    }
    prefs.end();
}

String getMac()  { return deviceMac; }
String getUuid() { return deviceUuid; }

void setModelInfo(const String &model, const String &fw) {
    modelName = model;
    fwVersion = fw;
}

String getRegistrationPayload() {
    String json = "{";
    json += "\"mac\":\"" + deviceMac + "\",";
    json += "\"uuid\":\"" + deviceUuid + "\",";
    json += "\"model\":\"" + modelName + "\",";
    json += "\"fw\":\"" + fwVersion + "\"";
    json += "}";
    return json;
}

// ============================================================
//  Part B — BLE pairing (optional)
// ============================================================
namespace {
    BleCredsCallback credsCallback = nullptr;
    char blePendingSsid[SSID_MAX_LEN + 1];
    char blePendingPass[PASS_MAX_LEN + 1];
    volatile bool bleHasCandidate = false;   // set from the BLE task, read from loop()
}  // namespace

void setBleCredsCallback(BleCredsCallback cb) { credsCallback = cb; }

#if ENABLE_BLE_PAIRING
namespace {
    const char *BLE_SERVICE_UUID   = "8c9a0001-6b1e-4a6a-9a6a-1e6b1e6b1e6b";
    const char *BLE_IDENTITY_UUID  = "8c9a0002-6b1e-4a6a-9a6a-1e6b1e6b1e6b";
    const char *BLE_CREDS_UUID     = "8c9a0003-6b1e-4a6a-9a6a-1e6b1e6b1e6b";
    const char *BLE_STATUS_UUID    = "8c9a0004-6b1e-4a6a-9a6a-1e6b1e6b1e6b";

    BLEServer *bleServer = nullptr;
    BLECharacteristic *bleStatusChar = nullptr;
    bool bleActive = false;

    class CredsWriteCallback : public BLECharacteristicCallbacks {
        void onWrite(BLECharacteristic *c) override {
            // Expected write format: "ssid,password"
            String value = String(c->getValue().c_str());
            int comma = value.indexOf(',');
            if (comma < 1 || comma > SSID_MAX_LEN) {
                bleReportStatus("failed");
                return;
            }
            strlcpy(blePendingSsid, value.substring(0, comma).c_str(), sizeof(blePendingSsid));
            strlcpy(blePendingPass, value.substring(comma + 1).c_str(), sizeof(blePendingPass));
            bleHasCandidate = true;
            bleReportStatus("connecting");
        }
    };
    CredsWriteCallback bleCredsCallback;
}  // namespace

void bleReportStatus(const char *s) {
    if (!bleStatusChar) return;
    bleStatusChar->setValue(s);
    bleStatusChar->notify();
}

// Brings up the BLE GATT service (identity / creds / status characteristics).
void bleStart() {
    if (bleActive) return;
    String devName = String(BLE_DEVICE_NAME_PREFIX) + deviceMac.substring(9);
    BLEDevice::init(devName.c_str());

    bleServer = BLEDevice::createServer();
    BLEService *service = bleServer->createService(BLE_SERVICE_UUID);

    BLECharacteristic *identityChar = service->createCharacteristic(
        BLE_IDENTITY_UUID, BLECharacteristic::PROPERTY_READ);
    identityChar->setValue(getRegistrationPayload().c_str());

    BLECharacteristic *credsChar = service->createCharacteristic(
        BLE_CREDS_UUID, BLECharacteristic::PROPERTY_WRITE);
    credsChar->setCallbacks(&bleCredsCallback);

    bleStatusChar = service->createCharacteristic(
        BLE_STATUS_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
    bleStatusChar->addDescriptor(new BLE2902());
    bleStatusChar->setValue("idle");

    service->start();

    BLEAdvertising *advertising = BLEDevice::getAdvertising();
    advertising->addServiceUUID(BLE_SERVICE_UUID);
    advertising->setScanResponse(true);
    advertising->setMinPreferred(0x06);   // helps iOS connection stability
    advertising->setMaxPreferred(0x12);

    BLEDevice::startAdvertising();
    DBGLN("[BLE] Radio advertising successfully started!");
    bleActive = true;
}

// Stops advertising and frees the BLE stack's memory.
void bleStop() {
    if (!bleActive) return;
    BLEDevice::getAdvertising()->stop();
    BLEDevice::deinit(true);
    bleStatusChar = nullptr;
    bleActive = false;
}
#else
// BLE compiled out (ENABLE_BLE_PAIRING 0): the BLE library is never included.
void bleReportStatus(const char *) {}
void bleStart() {}
void bleStop() {}
#endif

// Forwards BLE-supplied credentials to the portal's WiFi connect, outside the BLE task.
void loop() {
    if (!bleHasCandidate) return;
    bleHasCandidate = false;
    DBGF("[BLE] Credentials received for \"%s\" — connecting.\n", blePendingSsid);
    if (credsCallback) credsCallback(blePendingSsid, blePendingPass);
    memset(blePendingPass, 0, sizeof(blePendingPass));
}

}  // namespace AccountPairing
