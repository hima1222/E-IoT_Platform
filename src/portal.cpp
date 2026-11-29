#include "portal.h"
#include "config.h"
#include "storage.h"
#include "account_pairing.h"
#include "fota.h"

#include <WiFi.h>
#include <WiFiManager.h>      // tzapu/WiFiManager 2.x
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <esp_system.h>

namespace Portal {

// ============================================================
//  Part A — WiFiManager setup + module state
// ============================================================
namespace {

// Two small changes to stock WiFiManager:
//  1. _disableSTAConn = false -> STA stays enabled while the AP is up, so AP and STA
//     really run together (stock WiFiManager switches STA off when it is not connected).
//  2. connectWifi() is protected upstream; re-exposed so the Wifi tab can connect + save
//     new credentials without WiFiManager's own pages.
class PortalWM : public WiFiManager {
public:
    PortalWM() { _disableSTAConn = false; }
    using WiFiManager::connectWifi;
};

PortalWM wm;
Hooks    hooks;

// ---- portal state ----
bool     active        = false;   // AP + web server up
bool     adminUnlocked = false;   // set by a double reset, cleared when the AP closes
bool     adminLoggedIn = false;
uint8_t  loginFails    = 0;
char     adminToken[17] = {0};    // 16 hex chars, new on every login
uint32_t lastActionAt  = 0;       // millis() of the last user action (drives the 15-min timeout)
bool     exitRequested  = false;  // set inside handlers, acted on in loop() — closing the AP
bool     resetRequested = false;  // from inside a handler would free the server we are running in
bool     fwRestartRequested = false;
uint32_t fwRestartAt = 0;
String   fwUploadVersion;
String   fwUploadError;
bool     fwUploadStarted = false;
bool     fwUploadComplete = false;

// ---- WiFi connect requested from the Wifi tab (or BLE) ----
enum : uint8_t { WS_IDLE, WS_CONNECTING, WS_OK, WS_FAIL };
uint8_t wifiState   = WS_IDLE;
bool    wifiPending = false;
char    pendSsid[SSID_MAX_LEN + 1];
char    pendPass[PASS_MAX_LEN + 1];

// ---- STA uptime, for "connected since" ----
bool     staWasUp = false;
uint32_t staUpAt  = 0;

// ---- scan cache (sorted strongest first) ----
struct Net { char ssid[SSID_MAX_LEN + 1]; int8_t rssi; };
Net     nets[PORTAL_NET_MAX];
uint8_t netCount = 0;
bool    scanning = false;
bool    scanFinished = false;
bool    scanFailed = false;
bool    scanReconnectPaused = false;
bool    scanAutoReconnect = true;

char devName[12];                 // "SD-8D28"
char devMac[18];                  // "EC:94:CB:50:8D:28", cached once
char apUrl[24];                   // "http://192.168.4.1/", cached when the AP opens
char jsonOut[JSON_OUT_MAX];       // shared reply buffer (single-threaded server)

// WiFiManager's own routes — all redirected home so nobody reaches its OTA /update, /erase, /restart...
const char *const WM_ROUTES[] = {"/wifi", "/0wifi", "/wifisave", "/info", "/param", "/paramsave",
                                  "/restart", "/exit", "/close", "/erase", "/status", "/update", "/u"};
// Connectivity-check URLs phones/PCs probe to decide "is there internet?" — redirecting them
// to the portal is what makes the page pop up automatically after joining the AP.
const char *const PROBE_ROUTES[] = {"/generate_204", "/gen_204", "/hotspot-detect.html",
                                     "/library/test/success.html", "/ncsi.txt", "/connecttest.txt",
                                     "/redirect", "/canonical.html", "/success.txt", "/favicon.ico", "/ncc.txt"};

WebServer &srv() { return *wm.server; }

void touch() { lastActionAt = millis(); }

uint32_t secondsLeft() {
    uint32_t idle = millis() - lastActionAt;
    return idle >= PORTAL_TIMEOUT_MS ? 0 : (PORTAL_TIMEOUT_MS - idle) / 1000;
}

// ============================================================
//  Part B — small helpers (replies, validation)
// ============================================================
void sendJson(const JsonDocument &doc, int code = 200) {
    if (measureJson(doc) >= sizeof(jsonOut)) {
        srv().send(500, "application/json", "{\"err\":\"reply too large\"}");
        return;
    }
    serializeJson(doc, jsonOut, sizeof(jsonOut));
    srv().sendHeader("Cache-Control", "no-store");
    srv().send(code, "application/json", (const char *)jsonOut);
}

// msg must not contain quotes.
void sendErr(int code, const char *msg) {
    char b[64];
    snprintf(b, sizeof(b), "{\"err\":\"%s\"}", msg);
    srv().send(code, "application/json", (const char *)b);
}

// Small fixed success reply, e.g. {"ok":1}. body must be valid JSON.
void sendOk(int code, const char *body) {
    srv().send(code, "application/json", body);
}

void redirectHome() {
    srv().sendHeader("Location", apUrl, true);
    srv().send(302, "text/plain", "redirecting");
}

// Streams a file from LittleFS. no-cache: the files are tiny and may change after "uploadfs".
void sendFile(const char *path, const char *mime) {
    File f = LittleFS.open(path, "r");
    if (!f) {
        DBGF("[Portal] MISSING FILE %s — run: pio run -t uploadfs\n", path);
        srv().send(503, "text/plain", "UI files missing. Run: pio run -t uploadfs");
        return;
    }
    srv().sendHeader("Cache-Control", "no-cache");
    srv().streamFile(f, mime);
    f.close();
}

bool readBody(JsonDocument &doc) {
    if (!srv().hasArg("plain")) return false;
    const String &body = srv().arg("plain");   // reference: no heap copy
    if (body.length() == 0 || body.length() > HTTP_BODY_MAX) return false;
    return deserializeJson(doc, body.c_str()) == DeserializationError::Ok;
}

bool validHost(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n > MQTT_HOST_MAX_LEN) return false;
    for (; *s; s++) {
        char c = *s;
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
}

bool validEmail(const char *s) {
    const char *at = strchr(s, '@');
    return at && at != s && strchr(at + 1, '.') && strlen(s) <= EMAIL_MAX_LEN;
}

bool validMobile(const char *s) {
    size_t n = strlen(s);
    if (n < 6 || n > MOBILE_MAX_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if (!(isdigit((unsigned char)s[i]) || (i == 0 && s[i] == '+'))) return false;
    }
    return true;
}

// Admin API gate: portal unlocked by DRD + logged in + matching X-Token header.
bool needAdmin() {
    if (!adminUnlocked) { sendErr(403, "locked"); return false; }
    if (!adminLoggedIn || !srv().hasHeader("X-Token") ||
        strcmp(srv().header("X-Token").c_str(), adminToken) != 0) {
        sendErr(401, "login required");
        return false;
    }
    touch();
    return true;
}

// ============================================================
//  Part C — pages (read from LittleFS)
// ============================================================
void hRoot()    { DBGLN("[Portal] Customer page requested."); sendFile("/www/index.html", "text/html"); }
void hCss()     { sendFile("/www/style.css", "text/css"); }
void hAppJs()   { sendFile("/www/app.js", "application/javascript"); }
void hAdminJs() { sendFile("/www/admin.js", "application/javascript"); }

void hAdminPage() {
    if (!adminUnlocked) {
        DBGLN("[Portal] /admin refused — locked (double-reset the device to unlock).");
        srv().send(403, "text/plain", "System Admin is locked. Double-reset the device to unlock it.");
        return;
    }
    DBGLN("[Portal] System Admin page requested.");
    sendFile("/www/admin.html", "text/html");
}

void hProbe()   { redirectHome(); }   // captive-portal connectivity checks
void hBlocked() { redirectHome(); }   // WiFiManager's built-in pages

// ============================================================
//  Part D — customer API
// ============================================================
void hInfo() {
    JsonDocument d;
    d["dev"]   = devName;
    d["mac"]   = devMac;
    d["admin"] = adminUnlocked;
    d["left"]  = secondsLeft();
    sendJson(d);
}

// ---- Wifi tab ----
void hWifiGet() {
    JsonDocument d;
    bool up = WiFi.status() == WL_CONNECTED;
    d["state"] = wifiState == WS_CONNECTING ? "connecting" : wifiState == WS_OK ? "ok" : wifiState == WS_FAIL ? "fail" : "idle";
    d["connected"] = up;
    d["mac"] = devMac;
    d["saved"] = wm.getWiFiIsSaved();
    if (up) {
        d["ssid"]  = WiFi.SSID();
        d["rssi"]  = WiFi.RSSI();
        d["since"] = (millis() - staUpAt) / 1000;
    } else {
        d["ssid"] = wm.getWiFiSSID(true);
    }
    sendJson(d);
}

void hWifiPost() {
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    const char *s = d["ssid"] | "";
    const char *p = d["pass"] | "";
    size_t sl = strlen(s), pl = strlen(p);
    if (sl == 0 || sl > SSID_MAX_LEN)                  { sendErr(400, "SSID must be 1-32 characters"); return; }
    if (pl != 0 && (pl < 8 || pl > PASS_MAX_LEN))      { sendErr(400, "Password must be 8-63 characters"); return; }
    if (wifiPending || wifiState == WS_CONNECTING)      { sendErr(409, "busy"); return; }
    submitWifi(s, p);
    sendOk(202, "{\"state\":\"connecting\"}");
}

// Copies a scan into nets[]: no empty/oversized names, one row per SSID (strongest wins), sorted by RSSI.
void collectScan(int n) {
    netCount = 0;
    for (int i = 0; i < n; i++) {
        const String s = WiFi.SSID(i);
        if (s.length() == 0 || s.length() > SSID_MAX_LEN) continue;
        int r = WiFi.RSSI(i);
        int8_t rssi = (int8_t)constrain(r, -127, 0);

        int dup = -1;
        for (uint8_t k = 0; k < netCount; k++) {
            if (strcmp(s.c_str(), nets[k].ssid) == 0) { dup = k; break; }
        }
        if (dup >= 0) { if (rssi > nets[dup].rssi) nets[dup].rssi = rssi; continue; }
        if (netCount >= PORTAL_NET_MAX) continue;

        strlcpy(nets[netCount].ssid, s.c_str(), sizeof(nets[0].ssid));
        nets[netCount].rssi = rssi;
        netCount++;
    }
    for (uint8_t i = 1; i < netCount; i++) {          // insertion sort, strongest first
        Net t = nets[i];
        int j = (int)i - 1;
        while (j >= 0 && nets[j].rssi < t.rssi) { nets[j + 1] = nets[j]; j--; }
        nets[j + 1] = t;
    }
}

void pauseStaReconnectForScan() {
    if (WiFi.status() == WL_CONNECTED) return;

    scanAutoReconnect = WiFi.getAutoReconnect();
    WiFi.setAutoReconnect(false);
    scanReconnectPaused = true;
    if (!WiFi.disconnect(false, false)) {
        DBGLN("[Portal] STA disconnect before WiFi scan did not complete.");
    }
    delay(100);
}

void resumeStaReconnectAfterScan() {
    if (!scanReconnectPaused) return;

    WiFi.setAutoReconnect(scanAutoReconnect);
    scanReconnectPaused = false;
    if (scanAutoReconnect && wm.getWiFiIsSaved() && WiFi.status() != WL_CONNECTED) {
        WiFi.reconnect();
    }
}

// Async scan so the page never blocks: the page re-asks while "scanning" is true.
void hNetworks() {
    bool refresh = srv().hasArg("refresh");
    int n = WiFi.scanComplete();
    if (n >= 0) {
        collectScan(n);
        WiFi.scanDelete();
        scanning = false;
        scanFinished = true;
        scanFailed = false;
        resumeStaReconnectAfterScan();
    } else if (n == WIFI_SCAN_RUNNING) {
        scanning = true;
    } else if (scanning) {
        scanning = false;
        scanFinished = true;
        scanFailed = true;
        resumeStaReconnectAfterScan();
        DBGLN("[Portal] WiFi scan failed or timed out.");
    } else if (refresh || (!scanFinished && netCount == 0)) {
        pauseStaReconnectForScan();
        int started = WiFi.scanNetworks(true);
        scanFinished = started != WIFI_SCAN_RUNNING;
        scanning = started == WIFI_SCAN_RUNNING;
        scanFailed = started == WIFI_SCAN_FAILED;
        if (started >= 0) {
            collectScan(started);
            WiFi.scanDelete();
            scanFinished = true;
            resumeStaReconnectAfterScan();
        }
        if (scanFailed) {
            DBGLN("[Portal] WiFi scan failed to start.");
            resumeStaReconnectAfterScan();
        } else {
            DBGLN("[Portal] WiFi scan started.");
        }
    }
    JsonDocument d;
    d["scanning"] = scanning;
    d["scanFailed"] = scanFailed;
    JsonArray a = d["list"].to<JsonArray>();
    for (uint8_t i = 0; i < netCount; i++) {
        JsonObject o = a.add<JsonObject>();
        o["s"] = nets[i].ssid;
        o["r"] = nets[i].rssi;
    }
    sendJson(d);
}

// ---- User information tab ----
void sendUser() {
    const Storage::UserInfo &u = Storage::user();
    JsonDocument d;
    d["saved"]  = u.savedAt != 0;
    d["name"]   = u.name;
    d["email"]  = u.email;
    d["mobile"] = u.mobile;
    d["ts"]     = u.savedAt;
    sendJson(d);
}

void hUserGet() { sendUser(); }

void hUserPost() {
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    const char *name   = d["name"]   | "";
    const char *email  = d["email"]  | "";
    const char *mobile = d["mobile"] | "";
    uint32_t ts = d["ts"] | 0u;
    if (strlen(name) == 0 || strlen(name) > USER_NAME_MAX_LEN) { sendErr(400, "Name must be 1-40 characters"); return; }
    if (!validEmail(email))   { sendErr(400, "Enter a valid email"); return; }
    if (!validMobile(mobile)) { sendErr(400, "Mobile must be 6-16 digits"); return; }
    if (ts == 0) ts = 1;
    if (!Storage::saveUser(name, email, mobile, ts)) { sendErr(500, "could not save"); return; }
    touch();
    DBGF("[Portal] User info saved: name=\"%s\" email=%s mobile=%s\n", name, email, mobile);
    if (hooks.onUserSaved) hooks.onUserSaved();
    sendUser();
}

// ---- Sensor data tab ----
void hSensors() {
    JsonDocument d;
    if (hooks.sensorJson) {
        String s = hooks.sensorJson();
        deserializeJson(d, s.c_str());
    }
    d["act"] = hooks.actuatorOn ? hooks.actuatorOn() : false;
    sendJson(d);
}

void hActuator() {
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    bool on = d["on"].as<int>() == 1;
    touch();
    DBGF("[Portal] Actuator command from portal: %s\n", on ? "ON" : "OFF");
    if (hooks.actuatorCmd) hooks.actuatorCmd(on ? "1" : "0");
    JsonDocument r;
    r["act"] = hooks.actuatorOn ? hooks.actuatorOn() : on;
    sendJson(r);
}

// ---- Exit from AP mode (both portals) ----
void hExit() {
    DBGLN("[Portal] 'Exit from AP mode' pressed.");
    exitRequested = true;            // acted on in loop(), after this reply is sent
    sendOk(200, "{\"ok\":1}");
}

// ============================================================
//  Part E — System Admin API (needs DRD unlock + login)
// ============================================================
void hLogin() {
    if (!adminUnlocked) { sendErr(403, "locked"); return; }
    if (loginFails >= ADMIN_MAX_LOGIN_FAILS) {
        DBGLN("[Portal] Admin login blocked — too many failures (double-reset to retry).");
        sendErr(429, "too many attempts");
        return;
    }
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    const char *u = d["user"] | "";
    const char *p = d["pass"] | "";
    if (strcmp(u, ADMIN_USER) != 0 || strcmp(p, ADMIN_PASS) != 0) {
        loginFails++;
        DBGF("[Portal] Admin login FAILED (%u/%u).\n", (unsigned)loginFails, (unsigned)ADMIN_MAX_LOGIN_FAILS);
        sendErr(401, "wrong user name or password");
        return;
    }
    loginFails = 0;
    snprintf(adminToken, sizeof(adminToken), "%08x%08x", (unsigned)esp_random(), (unsigned)esp_random());
    adminLoggedIn = true;
    touch();
    DBGLN("[Portal] Admin logged in.");
    JsonDocument r;
    r["token"] = adminToken;
    sendJson(r);
}

void sendMqtt() {
    const Storage::MqttCfg &m = Storage::mqtt();
    JsonDocument d;
    d["defHost"] = MQTT_BROKER_HOST;
    d["defPort"] = MQTT_BROKER_PORT;
    d["host"]    = m.host;
    d["port"]    = m.port;
    d["custom"]  = m.custom;
    sendJson(d);
}

void hMqttGet() { if (needAdmin()) sendMqtt(); }

void hMqttPost() {
    if (!needAdmin()) return;
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    const char *host = d["host"] | "";
    int port = d["port"] | 0;
    if (host[0] != '\0') {                                   // empty host = back to defaults
        if (!validHost(host))             { sendErr(400, "Invalid base URL"); return; }
        if (port < 1 || port > 65535)     { sendErr(400, "Port must be 1-65535"); return; }
    }
    if (!Storage::saveMqtt(host, (uint16_t)port)) { sendErr(500, "could not save"); return; }
    DBGF("[Portal] MQTT settings saved: %s:%u (%s)\n", Storage::mqtt().host,
         (unsigned)Storage::mqtt().port, Storage::mqtt().custom ? "custom" : "default");
    if (hooks.onMqttCfgChanged) hooks.onMqttCfgChanged();
    sendMqtt();
}

void sendSensorCfg() {
    JsonDocument d;
    d["interval"] = Storage::sensor().intervalSec;
    d["min"] = SENSOR_INTERVAL_MIN_SEC;
    d["max"] = SENSOR_INTERVAL_MAX_SEC;
    sendJson(d);
}

void hSensorCfgGet() { if (needAdmin()) sendSensorCfg(); }

void hSensorCfgPost() {
    if (!needAdmin()) return;
    JsonDocument d;
    if (!readBody(d)) { sendErr(400, "bad body"); return; }
    int s = d["interval"] | 0;
    if (s < SENSOR_INTERVAL_MIN_SEC || s > SENSOR_INTERVAL_MAX_SEC) { sendErr(400, "Interval must be 1-3600 seconds"); return; }
    if (!Storage::saveSensor((uint16_t)s)) { sendErr(500, "could not save"); return; }
    DBGF("[Portal] Sensor interval saved: %d s\n", s);
    if (hooks.onSensorCfgChanged) hooks.onSensorCfgChanged();
    sendSensorCfg();
}

void hReset() {
    if (!needAdmin()) return;
    DBGLN("[Portal] 'Reset all' pressed — factory reset queued.");
    resetRequested = true;
    sendOk(200, "{\"ok\":1}");
}

void hFwGet() {
    if (!needAdmin()) return;
    JsonDocument d;
    d["ver"] = Fota::getCurrentVersion();
    d["configured"] = Fota::isBackendConfigured();
    sendJson(d);
}

void hFwCheck() {
    if (!needAdmin()) return;
    if (!Fota::isBackendConfigured()) {
        DBGLN("[Portal] Firmware check rejected — configure FOTA_BASE_URL in config.h.");
        sendErr(503, "FOTA backend URL is not configured in config.h");
        return;
    }
    Fota::requestUpdateCheck();
    sendOk(202, "{\"started\":1}");
}

bool fwUploadAuthorized() {
    return adminUnlocked && adminLoggedIn && srv().hasHeader("X-Token") &&
           strcmp(srv().header("X-Token").c_str(), adminToken) == 0;
}

bool validFirmwareVersion(const String &version) {
    if (version.length() == 0 || version.length() > 15) return false;
    for (size_t i = 0; i < version.length(); i++) {
        char c = version[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

void hFwUploadData() {
    HTTPUpload &upload = srv().upload();
    if (upload.status == UPLOAD_FILE_START) {
        String filename(upload.filename);
        filename.toLowerCase();
        fwUploadVersion = srv().arg("v");
        fwUploadError = "";
        fwUploadStarted = false;
        fwUploadComplete = false;

        if (!fwUploadAuthorized()) {
            fwUploadError = "login required";
        } else if (!validFirmwareVersion(fwUploadVersion)) {
            fwUploadError = "invalid version";
        } else if (!filename.endsWith(".bin")) {
            fwUploadError = "file must be a .bin";
        } else if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
            fwUploadError = "flash initialization failed";
            DBGF("[Portal] Firmware upload begin failed: %s\n", Update.errorString());
        } else {
            fwUploadStarted = true;
            touch();
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (fwUploadStarted && fwUploadError.length() == 0 &&
            Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            fwUploadError = "flash write failed";
            DBGF("[Portal] Firmware upload write failed: %s\n", Update.errorString());
            Update.abort();
            fwUploadStarted = false;
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if (fwUploadStarted && fwUploadError.length() == 0) {
            if (Update.end(true) && Update.isFinished()) {
                fwUploadComplete = true;
                DBGF("[Portal] Firmware image received: %u bytes\n", (unsigned)upload.totalSize);
            } else {
                fwUploadError = "flash finalization failed";
                DBGF("[Portal] Firmware upload finalize failed: %s\n", Update.errorString());
                Update.abort();
            }
            fwUploadStarted = false;
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (fwUploadStarted) Update.abort();
        fwUploadStarted = false;
        fwUploadComplete = false;
        fwUploadError = "upload aborted";
    }
}

void hFwUpload() {
    if (!needAdmin()) return;
    if (fwUploadError.length() != 0) {
        sendErr(400, fwUploadError.c_str());
        return;
    }
    if (!fwUploadComplete) {
        sendErr(400, "incomplete firmware upload");
        return;
    }

    Fota::setCurrentVersionManually(fwUploadVersion);
    fwUploadComplete = false;
    fwRestartRequested = true;
    fwRestartAt = millis() + 500;
    DBGF("[Portal] Firmware v%s installed; restarting.\n", fwUploadVersion.c_str());
    sendOk(200, "{\"ok\":1}");
}

// ============================================================
//  Part F — routes. WiFiManager calls this when it builds its web
//  server, BEFORE adding its own routes, so ours win.
// ============================================================
void registerRoutes() {
    static const char *hdrs[] = {"X-Token"};
    srv().collectHeaders(hdrs, 1);

    srv().on("/",             HTTP_GET,  hRoot);
    srv().on("/admin",        HTTP_GET,  hAdminPage);
    srv().on("/style.css",    HTTP_GET,  hCss);
    srv().on("/app.js",       HTTP_GET,  hAppJs);
    srv().on("/admin.js",     HTTP_GET,  hAdminJs);

    srv().on("/api/info",     HTTP_GET,  hInfo);
    srv().on("/api/wifi",     HTTP_GET,  hWifiGet);
    srv().on("/api/wifi",     HTTP_POST, hWifiPost);
    srv().on("/api/networks", HTTP_GET,  hNetworks);
    srv().on("/api/user",     HTTP_GET,  hUserGet);
    srv().on("/api/user",     HTTP_POST, hUserPost);
    srv().on("/api/sensors",  HTTP_GET,  hSensors);
    srv().on("/api/actuator", HTTP_POST, hActuator);
    srv().on("/api/exit",     HTTP_POST, hExit);

    srv().on("/api/admin/login",  HTTP_POST, hLogin);
    srv().on("/api/admin/mqtt",   HTTP_GET,  hMqttGet);
    srv().on("/api/admin/mqtt",   HTTP_POST, hMqttPost);
    srv().on("/api/admin/sensor", HTTP_GET,  hSensorCfgGet);
    srv().on("/api/admin/sensor", HTTP_POST, hSensorCfgPost);
    srv().on("/api/admin/fw",     HTTP_GET,  hFwGet);
    srv().on("/api/admin/fw/check", HTTP_POST, hFwCheck);
    srv().on("/api/admin/fw/upload", HTTP_POST, hFwUpload, hFwUploadData);
    srv().on("/api/admin/reset",  HTTP_POST, hReset);

    for (const char *u : PROBE_ROUTES) srv().on(u, hProbe);
    for (const char *u : WM_ROUTES)    srv().on(u, hBlocked);
}

// ============================================================
//  Part G — lifecycle
// ============================================================
void startRuntime() {            // the AP is up: reset per-session state, tell main.cpp
    active = true;
    IPAddress ip = WiFi.softAPIP();
    snprintf(apUrl, sizeof(apUrl), "http://%u.%u.%u.%u/", ip[0], ip[1], ip[2], ip[3]);
    adminLoggedIn = false;
    scanning = false;
    scanFinished = false;
    scanFailed = false;
    netCount = 0;
    touch();
    DBGF("[Portal] AP up: ssid=\"%s\" ip=%s  System Admin=%s\n", AP_SSID,
         WiFi.softAPIP().toString().c_str(), adminUnlocked ? "UNLOCKED" : "locked");
    if (hooks.onOpen) hooks.onOpen();
}

// Connects to the requested network (blocks up to WIFI_CONNECT_TIMEOUT_S while the AP keeps
// running). If it fails, the previous network is restored so a typo cannot strand the device.
void runWifiConnect() {
    wifiPending = false;
    char prevSsid[SSID_MAX_LEN + 1];
    char prevPass[PASS_MAX_LEN + 1];
    strlcpy(prevSsid, wm.getWiFiSSID(true).c_str(), sizeof(prevSsid));
    strlcpy(prevPass, wm.getWiFiPass(true).c_str(), sizeof(prevPass));

    DBGF("[Portal] Connecting to \"%s\"...\n", pendSsid);
    wm.setCleanConnect(true);
    uint8_t res = wm.connectWifi(pendSsid, pendPass, true);

    if (res == WL_CONNECTED) {
        wifiState = WS_OK;
        staWasUp = true;
        staUpAt = millis();
        WiFi.setSleep(false);
        DBGF("[Portal] WiFi connected: \"%s\"  RSSI %d dBm  IP %s\n", WiFi.SSID().c_str(), WiFi.RSSI(),
             WiFi.localIP().toString().c_str());
        touch();
    } else {
        wifiState = WS_FAIL;
        DBGF("[Portal] WiFi connect FAILED (status %u).\n", (unsigned)res);
        if (prevSsid[0] != '\0' && strcmp(prevSsid, pendSsid) != 0) {
            DBGF("[Portal] Restoring previous network \"%s\".\n", prevSsid);
            wm.connectWifi(prevSsid, prevPass, true);
        }
    }
    memset(pendPass, 0, sizeof(pendPass));
    memset(prevPass, 0, sizeof(prevPass));
    if (hooks.onWifiResult) hooks.onWifiResult(res == WL_CONNECTED);
}

}  // namespace

// ============================================================
//  Public API
// ============================================================
void setHooks(const Hooks &h) { hooks = h; }

bool isActive()        { return active; }
bool isAdminUnlocked() { return adminUnlocked; }

void submitWifi(const char *ssid, const char *pass) {
    strlcpy(pendSsid, ssid, sizeof(pendSsid));
    strlcpy(pendPass, pass, sizeof(pendPass));
    wifiPending = true;
    wifiState = WS_CONNECTING;
    touch();
}

bool openAp() {
    if (active) { touch(); return true; }
    DBGLN("[Portal] Opening AP...");
    wm.startConfigPortal(AP_SSID, AP_PASSWORD);   // non-blocking: keeps running, returns false
    if (!wm.getConfigPortalActive()) {
        DBGLN("[Portal] ERROR: AP failed to start (check AP_PASSWORD is 8-63 chars).");
        return false;
    }
    startRuntime();
    return true;
}

void closeAp(const char *reason) {
    if (!active) return;
    DBGF("[Portal] Closing AP (%s).\n", reason);
    wm.stopConfigPortal();                        // frees server + DNS, AP off, STA kept
    resumeStaReconnectAfterScan();
    WiFi.scanDelete();                            // free any scan result still held
    netCount = 0;
    active = false;
    adminUnlocked = false;                        // System Admin needs another double reset
    adminLoggedIn = false;
    memset(adminToken, 0, sizeof(adminToken));
    if (hooks.onClose) hooks.onClose();
}

void begin(bool unlockAdmin) {
    adminUnlocked = unlockAdmin;

    strlcpy(devMac, AccountPairing::getMac().c_str(), sizeof(devMac));
    if (strlen(devMac) >= 17) {                   // "EC:94:CB:50:8D:28" -> "SD-8D28"
        snprintf(devName, sizeof(devName), "SD-%c%c%c%c", devMac[12], devMac[13], devMac[15], devMac[16]);
    } else {
        strlcpy(devName, "SD-DEVICE", sizeof(devName));
    }

    wm.setDebugOutput(false);
    wm.setConfigPortalBlocking(false);            // we call wm.process() from loop()
    wm.setConfigPortalTimeout(0);                 // our own 15-minute timer is used instead
    wm.setConnectTimeout(WIFI_CONNECT_TIMEOUT_S);
    wm.setSaveConnectTimeout(WIFI_CONNECT_TIMEOUT_S);
    wm.setConnectRetries(1);
    wm.setCaptivePortalEnable(true);
    wm.setWebServerCallback(registerRoutes);

    DBGLN("[Portal] Trying saved WiFi (the AP opens by itself if there is none / it fails)...");
    bool connected = wm.autoConnect(AP_SSID, AP_PASSWORD);
    if (connected) {
        staWasUp = true;
        staUpAt = millis();
        WiFi.setSleep(false);
        DBGF("[Portal] WiFi connected: \"%s\"  RSSI %d dBm  IP %s\n", WiFi.SSID().c_str(), WiFi.RSSI(),
             WiFi.localIP().toString().c_str());
    }

    if (wm.getConfigPortalActive()) {
        startRuntime();                           // autoConnect opened the AP itself
    } else if (adminUnlocked) {
        DBGLN("[Portal] Double reset detected — opening the AP with System Admin unlocked.");
        openAp();
    } else {
        DBGLN("[Portal] AP is off. Short-press the button to open it.");
    }
}

void loop() {
    bool up = WiFi.status() == WL_CONNECTED;
    if (up && !staWasUp) staUpAt = millis();      // reconnected on its own (router reboot, etc.)
    staWasUp = up;

    if (!active) return;

    wm.process();                                  // DNS + HTTP for the portal

    if (wifiPending) runWifiConnect();

    if (resetRequested) {
        resetRequested = false;
        if (hooks.onResetAll) hooks.onResetAll();  // reboots
    }
    if (fwRestartRequested && (int32_t)(millis() - fwRestartAt) >= 0) {
        fwRestartRequested = false;
        ESP.restart();
    }
    if (exitRequested) {
        exitRequested = false;
        closeAp("Exit from AP mode button");
        return;
    }
    if (millis() - lastActionAt >= PORTAL_TIMEOUT_MS) {
        closeAp("15-minute timeout");
    }
}

}  // namespace Portal