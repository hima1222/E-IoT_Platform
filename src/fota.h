#pragma once
 
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <mbedtls/sha256.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
 
#include "config.h"
#include "account_pairing.h"
 
namespace Fota {
 
// ---------------------- Public API ----------------------
 
// Call once from setup() — logs boot/partition info, handles double-reset
// rollback, and creates the FOTA task. The task runs image verification
// after the application has had time to connect WiFi.
inline void begin();
 
inline String getCurrentVersion();
inline bool isBackendConfigured();
inline void requestUpdateCheck();
inline String getBackendDeviceId();
inline const char *getBackendDeviceToken();

// FreeRTOS task handle for the FOTA task, exposed so Section
// health-check monitoring can read its stack high-water mark.
// Returns nullptr before begin() has run.
inline TaskHandle_t getTaskHandle();

// Records the version string for a firmware image installed via the
// admin dashboard's direct upload (bypasses the pull-based
// check/download flow above entirely). Needed so getCurrentVersion()
// and the pending-verify self-test on next boot both see accurate
// bookkeeping regardless of how the new image arrived — the
// underlying esp_ota_* rollback safety applies either way.
inline void setCurrentVersionManually(const String &v);
 
// ---------------------- Internal ----------------------
 
namespace detail {
 
inline TaskHandle_t taskHandle = nullptr;
inline volatile bool updatePending = false;
inline bool firstSync = true;
// ---- version storage (NVS) ----
// Reads the stored firmware version from NVS, seeding "0.0.0" on first boot.
inline String getCurrentVersionImpl() {
    Preferences prefs;
    prefs.begin("fota", false);
    String v;
    if (prefs.isKey("fw_ver")) {
        v = prefs.getString("fw_ver", "0.0.0");
    } else {
        v = "0.0.0";
        prefs.putString("fw_ver", v);  // seed so future reads never miss
    }
    prefs.end();
    return v;
}
 
// Persists the version string after a successful update.
inline void setCurrentVersion(const String &v) {
    Preferences prefs;
    prefs.begin("fota", false);
    prefs.putString("fw_ver", v);
    prefs.end();
}
 
// Formats a raw SHA-256 digest as lowercase hex for comparison against metadata.
inline String sha256ToHex(const uint8_t hash[32]) {
    static const char *hex = "0123456789abcdef";
    String out; out.reserve(64);
    for (int i = 0; i < 32; i++) { out += hex[(hash[i] >> 4) & 0xF]; out += hex[hash[i] & 0xF]; }
    return out;
}
 
inline String exchangeUrl() {
    String base(FOTA_BASE_URL);
    while (base.endsWith("/")) base.remove(base.length() - 1);
    return base + "/api/v1/fota/control/" + getBackendDeviceId() + "/exchange";
}

inline String newRequestId() {
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 0x0F) | 0x40;
    bytes[8] = (bytes[8] & 0x3F) | 0x80;
    char id[37];
    snprintf(id, sizeof(id),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
        bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return String(id);
}

inline int postExchange(JsonDocument &request, JsonDocument &response) {
    WiFiClient plainClient;
    WiFiClientSecure secureClient;
    secureClient.setInsecure();  // TODO: pin the real CA before using HTTPS in production.

    HTTPClient http;
    String url = exchangeUrl();
    bool begun = url.startsWith("https://") ? http.begin(secureClient, url) : http.begin(plainClient, url);
    if (!begun) { DBGLN("[FOTA] exchange http.begin() failed"); return -1; }
    http.setTimeout(FOTA_HTTP_TIMEOUT_MS);

    http.addHeader("Content-Type", "application/json");
    String payload;
    serializeJson(request, payload);
    int code = http.POST(payload);
    String body = http.getString();
    http.end();

    if (code != HTTP_CODE_OK) {
        DBGF("[FOTA] exchange HTTP %d: %s\n", code, body.substring(0, 160).c_str());
        return code;
    }
    DeserializationError err = deserializeJson(response, body);
    if (err) {
        DBGF("[FOTA] exchange JSON parse failed: %s\n", err.c_str());
        return -2;
    }
    return code;
}

inline bool reportStatus(const String &deploymentId, const char *status, int progress,
                         const String &error = "", bool bootConfirmed = false) {
    JsonDocument request, response;
    request["request_id"] = newRequestId();
    request["access_token"] = getBackendDeviceToken();
    request["operation"] = "report";
    request["current_version"] = getCurrentVersionImpl();
    request["deployment_id"] = deploymentId;
    request["status"] = status;
    request["progress"] = progress;
    request["boot_confirmed"] = bootConfirmed;
    if (error.length() > 0) request["error"] = error.substring(0, 400);
    int code = postExchange(request, response);
    DBGF("[FOTA] report %s -> HTTP %d\n", status, code);
    return code == HTTP_CODE_OK;
}

inline void failUpdate(const String &deploymentId, int progress, const String &reason) {
    DBGF("[FOTA] deployment failed: %s\n", reason.c_str());
    reportStatus(deploymentId, "FAILED", progress, reason);
}

inline String absoluteFirmwareUrl(String url) {
    url.trim();
    if (url.startsWith("http://") || url.startsWith("https://")) return url;
    String base(FOTA_BASE_URL);
    while (base.endsWith("/")) base.remove(base.length() - 1);
    return base + (url.startsWith("/") ? url : "/" + url);
}

// Streams the binary into the inactive OTA partition while hashing it,
// then refuses to boot it if the hash doesn't match.
inline bool downloadAndInstall(const String &deploymentId, const String &version,
                               const String &url, const String &expectedSha256) {
    if (!reportStatus(deploymentId, "ACKNOWLEDGED", 0) ||
        !reportStatus(deploymentId, "DOWNLOADING", 0)) {
        DBGLN("[FOTA] deployment start report failed; leaving firmware unchanged");
        return false;
    }

    WiFiClient plainClient;
    WiFiClientSecure secureClient;
    secureClient.setInsecure();

    HTTPClient http;
    String fullUrl = absoluteFirmwareUrl(url);
    bool begun = fullUrl.startsWith("https://")
        ? http.begin(secureClient, fullUrl)
        : http.begin(plainClient, fullUrl);
    if (!begun) {
        failUpdate(deploymentId, 0, "firmware http.begin failed");
        return false;
    }
    http.setTimeout(FOTA_HTTP_TIMEOUT_MS);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.useHTTP10(true);
    http.addHeader("X-Device-Token", getBackendDeviceToken());

    int code = http.GET();
    if (code != HTTP_CODE_OK) {
        String body = http.getString();
        http.end();
        failUpdate(deploymentId, 0, "download HTTP " + String(code) + " " + body.substring(0, 160));
        return false;
    }

    int contentLength = http.getSize();
    if (contentLength <= 0) {
        http.end();
        failUpdate(deploymentId, 0, "invalid firmware content length");
        return false;
    }

    if (!Update.begin(contentLength, U_FLASH)) {  // always targets the INACTIVE OTA partition
        DBGF("[FOTA] Update.begin failed: %s\n", Update.errorString());
        http.end();
        failUpdate(deploymentId, 0, String("Update.begin failed: ") + Update.errorString());
        return false;
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);

    WiFiClient *stream = http.getStreamPtr();
    uint8_t buf[1024];
    size_t written = 0;
    int lastReported = 0;
    uint32_t lastData = millis();

    while (http.connected() && written < (size_t)contentLength) {
        size_t avail = stream->available();
        if (avail == 0) {
            if (millis() - lastData > FOTA_HTTP_TIMEOUT_MS) {
                Update.abort();
                mbedtls_sha256_free(&sha);
                http.end();
                failUpdate(deploymentId, lastReported, "firmware download stalled");
                return false;
            }
            delay(5);
            continue;
        }
        int n = stream->readBytes(buf, min(avail, sizeof(buf)));
        if (n <= 0) continue;
        lastData = millis();
        mbedtls_sha256_update(&sha, buf, n);
        if (Update.write(buf, n) != (size_t)n) {
            String error = String("flash write failed: ") + Update.errorString();
            Update.abort();
            mbedtls_sha256_free(&sha);
            http.end();
            failUpdate(deploymentId, lastReported, error);
            return false;
        }
        written += n;

        int progress = (written * 100) / (size_t)contentLength;
        if (progress >= lastReported + 25 && progress < 100) {
            lastReported = progress;
            reportStatus(deploymentId, "DOWNLOADING", progress);
        }
    }
    http.end();

    if (written != (size_t)contentLength) {
        Update.abort();
        mbedtls_sha256_free(&sha);
        failUpdate(deploymentId, lastReported, "firmware download size mismatch");
        return false;
    }

    uint8_t hash[32];
    mbedtls_sha256_finish(&sha, hash);
    mbedtls_sha256_free(&sha);
    String computed = sha256ToHex(hash);
    if (expectedSha256.length() != 64 || !computed.equalsIgnoreCase(expectedSha256)) {
        Update.abort();
        failUpdate(deploymentId, 100, "SHA-256 mismatch or missing hash");
        return false;
    }

    if (!reportStatus(deploymentId, "DOWNLOADED", 100) ||
        !reportStatus(deploymentId, "VERIFIED", 100) ||
        !reportStatus(deploymentId, "UPDATING", 100)) {
        Update.abort();
        DBGLN("[FOTA] deployment verification report failed; refusing to reboot");
        return false;
    }

    Preferences prefs;
    if (!prefs.begin("fota", false) ||
        prefs.putString("pend_id", deploymentId) == 0 ||
        prefs.putString("pend_ver", version) == 0) {
        prefs.end();
        Update.abort();
        failUpdate(deploymentId, 100, "could not save pending deployment");
        return false;
    }
    prefs.end();

    if (!Update.end(true)) {
        DBGF("[FOTA] Update.end failed: %s\n", Update.errorString());
        prefs.begin("fota", false);
        prefs.remove("pend_id");
        prefs.remove("pend_ver");
        prefs.end();
        failUpdate(deploymentId, 100, String("Update.end failed: ") + Update.errorString());
        return false;
    }

    DBGLN("[FOTA] verified + flashed successfully");
    delay(1500);
    esp_restart();
    return true;
}

inline bool confirmPendingUpdate() {
    Preferences prefs;
    if (!prefs.begin("fota", false)) {
        DBGLN("[FOTA] unable to open preferences to confirm pending deployment");
        return false;
    }
    String deploymentId = prefs.getString("pend_id", "");
    String version = prefs.getString("pend_ver", "");
    prefs.end();
    if (deploymentId.length() == 0) return true;

    setCurrentVersion(version);
    if (!reportStatus(deploymentId, "UPDATED", 100, "", true)) {
        DBGLN("[FOTA] update confirmation failed; will retry");
        return false;
    }
    prefs.begin("fota", false);
    prefs.remove("pend_id");
    prefs.remove("pend_ver");
    prefs.end();
    DBGF("[FOTA] deployment %s confirmed as v%s\n", deploymentId.c_str(), version.c_str());
    return true;
}

inline void syncWithServer() {
    JsonDocument request, response;
    request["request_id"] = newRequestId();
    request["access_token"] = getBackendDeviceToken();
    request["operation"] = "sync";
    request["reason"] = firstSync ? "boot" : "poll";
    request["current_version"] = getCurrentVersionImpl();
    firstSync = false;

    DBGLN("[FOTA] checking backend for deployment");
    if (postExchange(request, response) != HTTP_CODE_OK) return;
    if (!response["command"].is<JsonObject>()) {
        DBGLN("[FOTA] no pending deployment");
        return;
    }

    JsonObject command = response["command"];
    String deploymentId = command["deployment_id"] | "";
    String version = command["version"] | "";
    String sha256 = command["sha256"] | "";
    String url = command["url"] | "";
    if (deploymentId.length() == 0 || version.length() == 0 || url.length() == 0 ||
        sha256.length() != 64) {
        DBGLN("[FOTA] backend returned an incomplete deployment command");
        return;
    }

    DBGF("[FOTA] deployment %s: v%s\n", deploymentId.c_str(), version.c_str());
    downloadAndInstall(deploymentId, version, url, sha256);
}

// Polls the backend's controlled-deployment exchange endpoint.
inline void checkAndUpdate() {
    if (!isBackendConfigured()) {
        DBGLN("[FOTA] backend URL is not configured; set FOTA_BASE_URL in config.h");
        return;
    }
    if (WiFi.status() != WL_CONNECTED) { DBGLN("[FOTA] no WiFi, skipping check"); return; }
 
    syncWithServer();
}
 
// ---- rollback safety: pending-verify self-test/confirm ----
// Runs once per boot on a pending-verify image: confirm valid or roll back.
inline void runSelfTestAndConfirm() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) != ESP_OK) return;
    if (state != ESP_OTA_IMG_PENDING_VERIFY) return;  // already confirmed, or first-ever flash
 
    DBGLN("[FOTA] new image pending verification — running self-test...");
 
    // Self-test heuristic: does WiFi come up within a bounded window?
    // This module never calls WiFi.begin() itself (that's Section
    // 1/3's job) — it just observes whatever those modules are doing
    // concurrently on boot. If WiFi never comes up, treat the new
    // image as broken and roll back.
    const uint32_t SELF_TEST_TIMEOUT_MS = 20000;
    uint32_t start = millis();
    bool selfTestPassed = false;
    while (millis() - start < SELF_TEST_TIMEOUT_MS) {
        if (WiFi.status() == WL_CONNECTED) { selfTestPassed = true; break; }
        delay(200);
    }
 
    if (selfTestPassed) {
        esp_ota_mark_app_valid_cancel_rollback();
        DBGLN("[FOTA] self-test passed, image confirmed valid");
    } else {
        DBGLN("[FOTA] self-test FAILED (no WiFi) — rolling back");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}
 
// ---- double-reset detection (DRD): press the physical reset button twice
// within DRD_WINDOW_MS. Opens the System Admin portal (main.cpp reads
// Fota::drdTriggered()). The old manual rollback only runs if FOTA_DRD_ROLLBACK is 1. ----
constexpr uint32_t DRD_MAGIC = 0xD12DE5E7;
constexpr uint32_t DRD_WINDOW_MS = 10000;
 
}  // namespace detail
}  // namespace Fota
 
namespace Fota {
namespace detail {
 
inline esp_timer_handle_t drdDisarmTimer = nullptr;
inline bool drdHit = false;   // true for this whole boot if a double reset was detected
 
inline void drdDisarmCallback(void *) {
    Preferences prefs;
    prefs.begin("drd", false);
    prefs.putUChar("armed", 0);
    prefs.end();
}
 
// Detects a double physical reset within the DRD window; arms the flag otherwise.
inline bool drdCheckAndArm() {
    Preferences prefs;
    prefs.begin("drd", false);
    uint8_t armed = prefs.getUChar("armed", 0);
    prefs.end();

    DBGF("[FOTA][DRD] reset_reason=%d armed=%u window=%lu ms\n",
         (int)esp_reset_reason(), (unsigned)armed, (unsigned long)DRD_WINDOW_MS);

    bool doubleReset = (armed == 1);
    if (doubleReset) {
        DBGLN("[FOTA][DRD] Double reset detected -> manual recovery mode");
        prefs.begin("drd", false);
        prefs.putUChar("armed", 0);
        prefs.end();
        return true;
    }
    prefs.begin("drd", false);
    prefs.putUChar("armed", 1);
    prefs.end();

    esp_timer_create_args_t args = {};
    args.callback = &drdDisarmCallback;
    args.name = "fota_drd_disarm";
    if (esp_timer_create(&args, &drdDisarmTimer) == ESP_OK) {
        esp_timer_start_once(drdDisarmTimer, (uint64_t)DRD_WINDOW_MS * 1000ULL);
    }
    return false;
}
 
// Forces boot into the other OTA partition, regardless of its verify state.
inline void manualRollback() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    if (!target || target == running) { DBGLN("[FOTA] no alternate partition to roll back to"); return; }
    DBGF("[FOTA] DRD manual rollback -> %s\n", target->label);
    if (esp_ota_set_boot_partition(target) == ESP_OK) { delay(200); esp_restart(); }
}
 
// One-line partition/version summary, printed at every boot.
inline void logBootInfo() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &state);
    const char *s = (state == ESP_OTA_IMG_VALID) ? "valid" :
                     (state == ESP_OTA_IMG_PENDING_VERIFY) ? "pending-verify" :
                     (state == ESP_OTA_IMG_INVALID) ? "invalid" : "unknown";
    DBGF("[FOTA][BOOT] partition: %s @ 0x%06x, state: %s, stored version: %s\n",
                  running->label, (unsigned)running->address, s, getCurrentVersionImpl().c_str());
}
 
// ---- the dedicated task (checklist: "run in separate task/thread") ----
// The dedicated FOTA task: periodic check + processes any pending trigger.
inline void taskFn(void *) {
    DBGF("[FOTA][Core %d] task started\n", xPortGetCoreID());

    uint32_t lastIntervalCheck = 0;
    uint32_t lastConfirmationCheck = 0;
    uint32_t bootStarted = millis();
    bool bootVerificationHandled = false;
    bool pendingUpdateConfirmed = false;
    bool wasConnected = false;

    for (;;) {
        bool connected = WiFi.status() == WL_CONNECTED;
        if (connected && !wasConnected) updatePending = true;
        wasConnected = connected;

        if (!bootVerificationHandled &&
            (connected || millis() - bootStarted >= 45000UL)) {
            runSelfTestAndConfirm();
            bootVerificationHandled = true;
        }

        if (bootVerificationHandled && connected && !pendingUpdateConfirmed &&
            (lastConfirmationCheck == 0 ||
             millis() - lastConfirmationCheck >= FOTA_CHECK_INTERVAL_MS)) {
            lastConfirmationCheck = millis();
            pendingUpdateConfirmed = confirmPendingUpdate();
        }

        if (millis() - lastIntervalCheck >= FOTA_CHECK_INTERVAL_MS) {
            lastIntervalCheck = millis();
            updatePending = true;
        }
        if (bootVerificationHandled && pendingUpdateConfirmed && updatePending) {
            updatePending = false;
            checkAndUpdate();
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
 
}  // namespace detail
 
inline String getCurrentVersion() {
    return detail::getCurrentVersionImpl();
}
 
inline String getBackendDeviceId() {
    String id(FOTA_DEVICE_ID);
    return id.length() > 0 ? id : AccountPairing::getUuid();
}

inline const char *getBackendDeviceToken() {
    return FOTA_DEVICE_TOKEN[0] != '\0' ? FOTA_DEVICE_TOKEN : DEVICE_TOKEN;
}

inline bool isBackendConfigured() {
    const String baseUrl(FOTA_BASE_URL);
    return (baseUrl.startsWith("http://") || baseUrl.startsWith("https://"))
        && baseUrl.indexOf("your-backend.example.com") < 0;
}

inline void requestUpdateCheck() {
    DBGLN("[FOTA] update check requested");
    detail::updatePending = true;
}

// True if this boot followed a double reset (opens the System Admin portal).
inline bool drdTriggered() {
    return detail::drdHit;
}

inline TaskHandle_t getTaskHandle() {
    return detail::taskHandle;
}

inline void setCurrentVersionManually(const String &v) {
    detail::setCurrentVersion(v);
}
 
inline void begin() {
    detail::logBootInfo();
 
    if (detail::drdCheckAndArm()) {
        detail::drdHit = true;      // main.cpp -> Portal::begin(true): System Admin unlocked
#if FOTA_DRD_ROLLBACK
        detail::manualRollback();   // restarts internally if a target partition exists; otherwise falls through
#endif
    }
    xTaskCreatePinnedToCore(
        detail::taskFn, "TaskFota", FOTA_TASK_STACK_WORDS, nullptr,
        FOTA_TASK_PRIORITY, &detail::taskHandle, FOTA_TASK_CORE);
}
 
}  // namespace Fota