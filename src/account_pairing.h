#pragma once
/*
 * SECTION 1 — ACCOUNT & PAIRING (device identity + BLE alternative)
 *
 * The WiFi pairing portal (AP, captive portal, web pages) now lives in
 * portal.h / portal.cpp. This module keeps what is NOT web-related:
 *   - device identity: MAC + persistent UUID, registration payload
 *   - optional BLE pairing (ENABLE_BLE_PAIRING in config.h): a phone writes
 *     "ssid,password" over BLE; this module hands it to a callback.
 *     main.cpp points that callback at Portal::submitWifi().
 */

#include <Arduino.h>

namespace AccountPairing {

// ---- Device identity (used by Sections 3, 10, 11 and the portal) ----
// Call once in setup(). Idempotent. Needs no WiFi/BLE.
void initIdentity();
String getMac();
String getUuid();
String getRegistrationPayload();   // JSON: {"mac":...,"uuid":...,"model":...,"fw":...}
void setModelInfo(const String &model, const String &fwVersion);

// ---- BLE pairing (no-ops when ENABLE_BLE_PAIRING is 0) ----
using BleCredsCallback = void (*)(const char *ssid, const char *pass);
void setBleCredsCallback(BleCredsCallback cb);

void bleStart();                        // begin advertising (call when the AP opens)
void bleStop();                         // stop + free the BLE stack (call when the AP closes)
void bleReportStatus(const char *s);    // "connected" / "failed" -> BLE status characteristic
void loop();                            // call every loop(); forwards BLE credentials

}  // namespace AccountPairing
