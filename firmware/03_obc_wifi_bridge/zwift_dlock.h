#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <time.h>

#include "protocol_helpers.h"

// Amazon Root CA 1 (valid May 2015 - Jan 2038), root of *.zwift.com & secure.zwift.com
static const char AMAZON_ROOT_CA_1_PEM[] PROGMEM = R"PEM(
-----BEGIN CERTIFICATE-----
MIIDQTCCAimgAwIBAgITBmyfz5m/jAo54vB4ikPmljZbyjANBgkqhkiG9w0BAQsF
ADA5MQswCQYDVQQGEwJVUzEPMA0GA1UEChMGQW1hem9uMRkwFwYDVQQDExBBbWF6
b24gUm9vdCBDQSAxMB4XDTE1MDUyNjAwMDAwMFoXDTM4MDExNzAwMDAwMFowOTEL
MAkGA1UEBhMCVVMxDzANBgNVBAoTBkFtYXpvbjEZMBcGA1UEAxMQQW1hem9uIFJv
b3QgQ0EgMTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALJ4gHHKeNXj
ca9HgFB0fW7Y14h29Jlo91ghYPl0hAEvrAIthtOgQ3pOsqTQNroBvo3bSMgHFzZM
9O6II8c+6zf1tRn4SWiw3te5djgdYZ6k/oI2peVKVuRF4fn9tBb6dNqcmzU5L/qw
IFAGbHrQgLKm+a/sRxmPUDgH3KKHOVj4utWp+UhnMJbulHheb4mjUcAwhmahRWa6
VOujw5H5SNz/0egwLX0tdHA114gk957EWW67c4cX8jJGKLhD+rcdqsq08p8kDi1L
93FcXmn/6pUCyziKrlA4b9v7LWIbxcceVOF34GfID5yHI9Y/QCB/IIDEgEw+OyQm
jgSubJrIqg0CAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMC
AYYwHQYDVR0OBBYEFIQYzIU07LwMlJQuCFmcx7IQTgoIMA0GCSqGSIb3DQEBCwUA
A4IBAQCY8jdaQZChGsV2USggNiMOruYou6r4lK5IpDB/G/wkjUu0yKGX9rbxenDI
U5PMCCjjmCXPI6T53iHTfIUJrU6adTrCC2qJeHZERxhlbI1Bjjt/msv0tadQ1wUs
N+gDS63pYaACbvXy8MWy7Vu33PqUXHeeE6V/Uq2V8viTO96LXFvKWlJbYK8U90vv
o/ufQJVtMVT8QtPHRh8jrdkPSHCa2XV4cdFyQzR1bldZwgJcJmApzyMZFo6IQ6XU
5MsI+yMRQ+hDKXJioaldXgjUkK642M4UwtBV8ob2xJNDd2ZhwLnoQdeXeGADbkpy
rqXRfboQnoZsG4q5WTP468SQvvG5
-----END CERTIFICATE-----
)PEM";

static constexpr const char* ZWIFT_TOKEN_URL       = "https://secure.zwift.com/auth/realms/zwift/protocol/openid-connect/token";
static constexpr const char* ZWIFT_DLOCK_URL       = "https://us-or-rly101.zwift.com/api/d-lock-service/device/authenticate";
static constexpr const char* ZWIFT_CLIENT_ID       = "Zwift Game Client";
static constexpr uint32_t    ZWIFT_REFRESH_LEEWAY  = 60000UL;
static constexpr uint16_t    ZWIFT_HTTP_TIMEOUT_MS = 10000;
static constexpr size_t      ZWIFT_MAX_REPLY_BODY  = 64;
static constexpr size_t      ZWIFT_MAX_CHAL_BODY   = 160;

struct ZwiftStatusSnapshot {
    bool     signedIn;
    bool     authDead;
    bool     solving;
    bool     ntpSynced;
    uint32_t solvesOk;
    uint32_t solvesFail;
    int      lastHttp;
    size_t   lastReplyLen;
    uint32_t lastSolveMs;
    char     lastError[64];
};

static SemaphoreHandle_t s_zwiftMux          = nullptr;
static SemaphoreHandle_t s_zwiftLoginDoneSem = nullptr;
static TaskHandle_t      s_zwiftTask         = nullptr;

static String   s_refreshToken;
static String   s_accessToken;
static uint32_t s_accessExpiresAtMs = 0;

static bool     s_authDead      = false;
static bool     s_solving       = false;
static uint32_t s_solvesOk      = 0;
static uint32_t s_solvesFail    = 0;
static int      s_lastHttp      = 0;
static size_t   s_lastReplyLen  = 0;
static uint32_t s_lastSolveMs   = 0;
static char     s_lastError[64] = "";

// Pending login request (protected by s_zwiftMux)
static bool     s_hasPendingLogin   = false;
static bool     s_loginBusy         = false;
static String   s_loginEmail;
static String   s_loginPassword;
static bool     s_loginResultOk     = false;
static char     s_loginResultErr[64]= "";

// Latest-wins challenge queue (protected by s_zwiftMux)
static bool     s_hasPendingChal    = false;
static uint8_t  s_pendingChal[ZWIFT_MAX_CHAL_BODY];
static size_t   s_pendingChalLen    = 0;

// Completed reply waiting for loop() to write to 0003 (protected by s_zwiftMux)
static bool     s_hasPendingReply   = false;
static uint8_t  s_pendingReply[3 + ZWIFT_MAX_REPLY_BODY];
static size_t   s_pendingReplyLen   = 0;

static String zwiftUrlEncode(const String& in) {
    std::string enc = ocbUrlEncode(std::string(in.c_str(), in.length()));
    return String(enc.c_str());
}

static String zwiftJsonExtractString(const String& json, const char* key) {
    std::string val = ocbJsonExtractString(std::string(json.c_str(), json.length()), key);
    return String(val.c_str());
}

static int64_t zwiftJsonExtractInt64(const String& json, const char* key) {
    return ocbJsonExtractInt64(std::string(json.c_str(), json.length()), key);
}

static bool zwiftIsAuthRejectionCode(const String& code) {
    return ocbIsAuthRejectionCode(std::string(code.c_str(), code.length()));
}

static void zwiftSetLastErrorLocked(const char* msg) {
    strncpy(s_lastError, msg ? msg : "", sizeof(s_lastError) - 1);
    s_lastError[sizeof(s_lastError) - 1] = '\0';
}

static void zwiftWipeString(String& s) {
    for (size_t i = 0; i < s.length(); ++i) {
        s[i] = '\0';
    }
    s = "";
}

static bool zwiftPersistRefreshTokenNvs(const String& rt) {
    Preferences prefs;
    if (!prefs.begin("clickbridge", false)) return false;
    size_t written = prefs.putString("zwift_rt", rt);
    prefs.end();
    return written > 0;
}

static void zwiftRemoveRefreshTokenNvs() {
    Preferences prefs;
    if (!prefs.begin("clickbridge", false)) return;
    prefs.remove("zwift_rt");
    prefs.end();
}

static bool zwiftEnsureNtpSynced(uint32_t maxWaitMs) {
    if (time(nullptr) >= 1700000000L) return true;
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com", "time.google.com");
    uint32_t start = millis();
    while (millis() - start < maxWaitMs) {
        if (time(nullptr) >= 1700000000L) return true;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return time(nullptr) >= 1700000000L;
}

static bool zwiftAccessTokenValidLocked(uint32_t nowMs) {
    if (s_accessToken.length() == 0) return false;
    return (int32_t)(s_accessExpiresAtMs - (nowMs + ZWIFT_REFRESH_LEEWAY)) > 0;
}

static bool zwiftPerformTokenGrant(const String& formBody, const String& keepRt,
                                   String& outAccess, String& outRefresh, uint32_t& outExpiresAtMs,
                                   int& outHttp, bool& outAuthRejected, char* errBuf, size_t errBufSize) {
    outHttp = 0;
    outAuthRejected = false;
    if (!zwiftEnsureNtpSynced(3500)) {
        snprintf(errBuf, errBufSize, "NTP clock not synced yet");
        return false;
    }

    WiFiClientSecure client;
    client.setCACert(AMAZON_ROOT_CA_1_PEM);
    client.setTimeout(ZWIFT_HTTP_TIMEOUT_MS / 1000);

    HTTPClient http;
    http.setTimeout(ZWIFT_HTTP_TIMEOUT_MS);
    if (!http.begin(client, ZWIFT_TOKEN_URL)) {
        snprintf(errBuf, errBufSize, "TLS init failed (token)");
        return false;
    }
    http.addHeader("Content-Type", "application/x-www-form-urlencoded");

    uint32_t t0 = millis();
    int code = http.POST(formBody);
    outHttp = code;

    if (code <= 0) {
        String errStr = http.errorToString(code);
        http.end();
        client.stop();
        snprintf(errBuf, errBufSize, "token net err (%d): %s", code, errStr.c_str());
        return false;
    }

    String respBody = http.getString();
    http.end();
    client.stop();

    Serial.printf("[%8lu ms] [ZWIFT] Token POST HTTP %d (%lu ms)\n",
                  (unsigned long)millis(), code, (unsigned long)(millis() - t0));

    if (code != 200) {
        String errCode = zwiftJsonExtractString(respBody, "error");
        if (zwiftIsAuthRejectionCode(errCode)) {
            outAuthRejected = true;
            snprintf(errBuf, errBufSize, "Zwift rejected credentials (%s)", errCode.c_str());
        } else if (errCode.length() > 0) {
            snprintf(errBuf, errBufSize, "token HTTP %d (%s)", code, errCode.c_str());
        } else {
            snprintf(errBuf, errBufSize, "token HTTP %d", code);
        }
        return false;
    }

    outAccess = zwiftJsonExtractString(respBody, "access_token");
    String rt = zwiftJsonExtractString(respBody, "refresh_token");
    if (rt.length() == 0) rt = keepRt;
    int64_t expSec = zwiftJsonExtractInt64(respBody, "expires_in");
    if (expSec <= 60) expSec = 3600;
    if (expSec > 86400) expSec = 86400;
    if (outAccess.length() == 0 || rt.length() == 0) {
        snprintf(errBuf, errBufSize, "token reply missing fields");
        return false;
    }

    outRefresh     = rt;
    outExpiresAtMs = millis() + (uint32_t)expSec * 1000UL;
    return true;
}

static bool zwiftRefreshAccessTokenLockedCopy(char* errBuf, size_t errBufSize) {
    String rtCopy;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    rtCopy = s_refreshToken;
    xSemaphoreGive(s_zwiftMux);

    if (rtCopy.length() == 0) {
        snprintf(errBuf, errBufSize, "no Zwift refresh token");
        return false;
    }

    String form = String("grant_type=refresh_token&client_id=") + zwiftUrlEncode(ZWIFT_CLIENT_ID) +
                  "&refresh_token=" + zwiftUrlEncode(rtCopy);

    String newAt, newRt;
    uint32_t newExp = 0;
    int httpCode = 0;
    bool authRejected = false;
    bool ok = zwiftPerformTokenGrant(form, rtCopy, newAt, newRt, newExp, httpCode, authRejected, errBuf, errBufSize);
    zwiftWipeString(form);
    zwiftWipeString(rtCopy);

    if (!ok) {
        xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
        s_lastHttp = httpCode;
        if (authRejected) {
            s_authDead = true;
            zwiftWipeString(s_accessToken);
            zwiftWipeString(s_refreshToken);
            zwiftRemoveRefreshTokenNvs();
        }
        zwiftSetLastErrorLocked(errBuf);
        xSemaphoreGive(s_zwiftMux);
        return false;
    }

    bool rotated = false;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    rotated = (newRt != s_refreshToken);
    s_accessToken       = newAt;
    s_accessExpiresAtMs = newExp;
    s_refreshToken      = newRt;
    s_authDead          = false;
    xSemaphoreGive(s_zwiftMux);

    if (rotated) {
        if (!zwiftPersistRefreshTokenNvs(newRt)) {
            Serial.println("[ZWIFT] WARNING: failed to persist rotated refresh_token to NVS");
        }
    }
    zwiftWipeString(newAt);
    zwiftWipeString(newRt);
    return true;
}

static bool zwiftPostDLockChallenge(const String& accessToken, const uint8_t* chal, size_t chalLen,
                                    uint8_t* outBody, size_t maxOut, size_t* outBodyLen,
                                    int* outHttp, char* errBuf, size_t errBufSize) {
    *outBodyLen = 0;
    *outHttp    = 0;

    if (!zwiftEnsureNtpSynced(3500)) {
        snprintf(errBuf, errBufSize, "NTP clock not synced");
        return false;
    }

    WiFiClientSecure client;
    client.setCACert(AMAZON_ROOT_CA_1_PEM);
    client.setTimeout(ZWIFT_HTTP_TIMEOUT_MS / 1000);

    HTTPClient http;
    http.setTimeout(ZWIFT_HTTP_TIMEOUT_MS);
    if (!http.begin(client, ZWIFT_DLOCK_URL)) {
        snprintf(errBuf, errBufSize, "TLS init failed (d-lock)");
        return false;
    }
    http.addHeader("Authorization", String("Bearer ") + accessToken);
    http.addHeader("Content-Type", "application/x-protobuf-lite");
    http.addHeader("Accept", "application/x-protobuf-lite");

    uint32_t t0 = millis();
    int code = http.POST(const_cast<uint8_t*>(chal), chalLen);
    *outHttp = code;

    if (code <= 0) {
        String errStr = http.errorToString(code);
        http.end();
        client.stop();
        snprintf(errBuf, errBufSize, "d-lock net err (%d): %s", code, errStr.c_str());
        return false;
    }

    if (code != 200) {
        http.end();
        client.stop();
        if (code == 204) {
            snprintf(errBuf, errBufSize, "d-lock HTTP 204 (challenge rejected)");
        } else {
            snprintf(errBuf, errBufSize, "d-lock HTTP %d", code);
        }
        return false;
    }

    int contentLen = http.getSize();
    WiFiClient* stream = http.getStreamPtr();
    size_t got = 0;
    if (stream) {
        uint32_t deadline = millis() + 1000;
        while (got < maxOut && millis() < deadline) {
            if (contentLen >= 0 && got >= (size_t)contentLen) break;
            int avail = stream->available();
            if (avail > 0) {
                size_t want = (size_t)avail;
                if (want > maxOut - got) want = maxOut - got;
                size_t n = stream->readBytes(outBody + got, want);
                got += n;
            } else if (!stream->connected()) {
                break;
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
    }

    http.end();
    client.stop();

    Serial.printf("[%8lu ms] [ZWIFT] D-Lock HTTP %d (%lu ms, chal=%u B -> reply=%u B)\n",
                  (unsigned long)millis(), code, (unsigned long)(millis() - t0),
                  (unsigned)chalLen, (unsigned)got);

    if (got == 0 || got > maxOut) {
        snprintf(errBuf, errBufSize, "d-lock empty/oversize body (%u B)", (unsigned)got);
        return false;
    }

    *outBodyLen = got;
    return true;
}

static void zwiftHandleLoginWork() {
    String email, pass;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    email = s_loginEmail;
    pass  = s_loginPassword;
    zwiftWipeString(s_loginEmail);
    zwiftWipeString(s_loginPassword);
    s_hasPendingLogin = false;
    xSemaphoreGive(s_zwiftMux);

    String form = String("grant_type=password&client_id=") + zwiftUrlEncode(ZWIFT_CLIENT_ID) +
                  "&username=" + zwiftUrlEncode(email) +
                  "&password=" + zwiftUrlEncode(pass);
    zwiftWipeString(email);
    zwiftWipeString(pass);

    String newAt, newRt;
    uint32_t newExp = 0;
    int httpCode = 0;
    bool authRejected = false;
    char errBuf[64] = "";

    bool ok = zwiftPerformTokenGrant(form, "", newAt, newRt, newExp, httpCode, authRejected, errBuf, sizeof(errBuf));
    zwiftWipeString(form);

    if (ok) {
        if (!zwiftPersistRefreshTokenNvs(newRt)) {
            ok = false;
            snprintf(errBuf, sizeof(errBuf), "failed to save token to NVS");
        }
    }

    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    s_lastHttp = httpCode;
    if (ok) {
        s_accessToken       = newAt;
        s_accessExpiresAtMs = newExp;
        s_refreshToken      = newRt;
        s_authDead          = false;
        s_solvesFail        = 0;
        zwiftSetLastErrorLocked("");
        s_loginResultOk     = true;
        s_loginResultErr[0] = '\0';
        Serial.printf("[%8lu ms] [ZWIFT] Sign-in OK (refresh_token len=%u saved in NVS)\n",
                      (unsigned long)millis(), (unsigned)newRt.length());
    } else {
        zwiftSetLastErrorLocked(errBuf);
        s_loginResultOk = false;
        strncpy(s_loginResultErr, errBuf, sizeof(s_loginResultErr) - 1);
        s_loginResultErr[sizeof(s_loginResultErr) - 1] = '\0';
        Serial.printf("[%8lu ms] [ZWIFT] Sign-in failed: %s\n", (unsigned long)millis(), errBuf);
    }
    xSemaphoreGive(s_zwiftMux);

    zwiftWipeString(newAt);
    zwiftWipeString(newRt);
    xSemaphoreGive(s_zwiftLoginDoneSem);
}

static void zwiftHandleChallengeWork() {
    uint8_t chal[ZWIFT_MAX_CHAL_BODY];
    size_t chalLen = 0;
    String accessCopy;
    bool needRefresh = false;

    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    if (!s_hasPendingChal || s_pendingChalLen == 0) {
        xSemaphoreGive(s_zwiftMux);
        return;
    }
    chalLen = s_pendingChalLen;
    memcpy(chal, s_pendingChal, chalLen);
    s_hasPendingChal = false;

    if (s_refreshToken.length() == 0 || s_authDead) {
        xSemaphoreGive(s_zwiftMux);
        return;
    }
    s_solving = true;
    needRefresh = !zwiftAccessTokenValidLocked(millis());
    if (!needRefresh) {
        accessCopy = s_accessToken;
    }
    xSemaphoreGive(s_zwiftMux);

    char errBuf[64] = "";
    bool haveAccess = !needRefresh;
    if (needRefresh) {
        haveAccess = zwiftRefreshAccessTokenLockedCopy(errBuf, sizeof(errBuf));
        if (haveAccess) {
            xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
            accessCopy = s_accessToken;
            xSemaphoreGive(s_zwiftMux);
        }
    }

    uint8_t replyBody[ZWIFT_MAX_REPLY_BODY];
    size_t  replyBodyLen = 0;
    int     httpCode = 0;
    bool    ok = false;

    if (haveAccess && WiFi.status() == WL_CONNECTED) {
        ok = zwiftPostDLockChallenge(accessCopy, chal, chalLen, replyBody, sizeof(replyBody),
                                     &replyBodyLen, &httpCode, errBuf, sizeof(errBuf));
        if (!ok && httpCode == 401) {
            if (zwiftRefreshAccessTokenLockedCopy(errBuf, sizeof(errBuf))) {
                xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
                accessCopy = s_accessToken;
                xSemaphoreGive(s_zwiftMux);
                ok = zwiftPostDLockChallenge(accessCopy, chal, chalLen, replyBody, sizeof(replyBody),
                                             &replyBodyLen, &httpCode, errBuf, sizeof(errBuf));
            }
        }
    } else if (!haveAccess && errBuf[0] == '\0') {
        snprintf(errBuf, sizeof(errBuf), "access token refresh failed");
    } else if (WiFi.status() != WL_CONNECTED) {
        snprintf(errBuf, sizeof(errBuf), "Wi-Fi offline");
    }
    zwiftWipeString(accessCopy);

    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    s_solving  = false;
    s_lastHttp = httpCode;
    s_pendingReply[0] = 0xFF;
    s_pendingReply[1] = 0x04;
    s_pendingReply[2] = 0x00;
    if (ok && replyBodyLen > 0) {
        memcpy(s_pendingReply + 3, replyBody, replyBodyLen);
        s_pendingReplyLen = 3 + replyBodyLen;
        s_solvesOk++;
        s_lastReplyLen = replyBodyLen;
        s_lastSolveMs  = millis();
        zwiftSetLastErrorLocked("");
    } else {
        s_pendingReplyLen = 3;  // Fallback plain ff 04 00 ack on error
        s_solvesFail++;
        if (errBuf[0] != '\0') {
            zwiftSetLastErrorLocked(errBuf);
        }
        Serial.printf("[%8lu ms] [ZWIFT] Solve failed (%s) -> queueing empty ff 04 00 fallback\n",
                      (unsigned long)millis(), errBuf[0] ? errBuf : "unknown");
    }
    s_hasPendingReply = true;
    xSemaphoreGive(s_zwiftMux);
}

static void zwiftTlsTaskFn(void* /*arg*/) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        bool doLogin = false;
        bool doChal  = false;

        xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
        doLogin = s_hasPendingLogin;
        doChal  = s_hasPendingChal;
        xSemaphoreGive(s_zwiftMux);

        if (doLogin) {
            zwiftHandleLoginWork();
        }
        if (doChal) {
            zwiftHandleChallengeWork();
        }
    }
}

static void zwiftInit() {
    if (s_zwiftMux) return;
    s_zwiftMux          = xSemaphoreCreateMutex();
    s_zwiftLoginDoneSem = xSemaphoreCreateBinary();

    Preferences prefs;
    if (prefs.begin("clickbridge", true)) {
        s_refreshToken = prefs.getString("zwift_rt", "");
        prefs.end();
    }
    if (s_refreshToken.length() > 0) {
        Serial.printf("[ZWIFT] Loaded saved Zwift refresh_token from NVS (len=%u)\n",
                      (unsigned)s_refreshToken.length());
    } else {
        Serial.println("[ZWIFT] Not signed in (optional D-Lock auto-unlock idle)");
    }

    // Dedicated 12 KB stack on Core 0 so WiFiClientSecure/mbedTLS never overflows 8 KB loopTask
    xTaskCreatePinnedToCore(zwiftTlsTaskFn, "zwiftTls", 12288, nullptr, 1, &s_zwiftTask, 0);
}

static bool zwiftReady() {
    if (!s_zwiftMux) return false;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    bool r = (s_refreshToken.length() > 0 && !s_authDead);
    xSemaphoreGive(s_zwiftMux);
    return r;
}

static ZwiftStatusSnapshot zwiftGetStatus() {
    ZwiftStatusSnapshot snap{};
    snap.ntpSynced = (time(nullptr) >= 1700000000L);
    if (!s_zwiftMux) return snap;

    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    snap.signedIn     = (s_refreshToken.length() > 0);
    snap.authDead     = s_authDead;
    snap.solving      = s_solving;
    snap.solvesOk     = s_solvesOk;
    snap.solvesFail   = s_solvesFail;
    snap.lastHttp     = s_lastHttp;
    snap.lastReplyLen = s_lastReplyLen;
    snap.lastSolveMs  = s_lastSolveMs;
    strncpy(snap.lastError, s_lastError, sizeof(snap.lastError) - 1);
    snap.lastError[sizeof(snap.lastError) - 1] = '\0';
    xSemaphoreGive(s_zwiftMux);
    return snap;
}

static void zwiftQueueChallenge(const uint8_t* payload, size_t len) {
    if (!s_zwiftMux || !s_zwiftTask || !payload || len == 0 || len > ZWIFT_MAX_CHAL_BODY) return;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    memcpy(s_pendingChal, payload, len);
    s_pendingChalLen = len;
    s_hasPendingChal = true;
    xSemaphoreGive(s_zwiftMux);
    xTaskNotifyGive(s_zwiftTask);
}

static bool zwiftTakePendingReply(uint8_t* outBuf, size_t maxLen, size_t* outLen) {
    if (!s_zwiftMux || !outBuf || !outLen) return false;
    *outLen = 0;
    if (xSemaphoreTake(s_zwiftMux, 0) != pdTRUE) return false;
    bool got = false;
    if (s_hasPendingReply && s_pendingReplyLen > 0 && s_pendingReplyLen <= maxLen) {
        memcpy(outBuf, s_pendingReply, s_pendingReplyLen);
        *outLen = s_pendingReplyLen;
        s_hasPendingReply = false;
        s_pendingReplyLen = 0;
        got = true;
    }
    xSemaphoreGive(s_zwiftMux);
    return got;
}

static bool zwiftLoginSync(const String& email, const String& password, char* errOut, size_t errOutSize) {
    if (!s_zwiftMux || !s_zwiftTask || !s_zwiftLoginDoneSem) {
        snprintf(errOut, errOutSize, "Zwift auth disabled in Setup AP mode");
        return false;
    }
    if (WiFi.status() != WL_CONNECTED) {
        snprintf(errOut, errOutSize, "Wi-Fi must be connected to sign in");
        return false;
    }

    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    if (s_loginBusy) {
        xSemaphoreGive(s_zwiftMux);
        snprintf(errOut, errOutSize, "Sign-in already in progress");
        return false;
    }
    s_loginBusy       = true;
    s_loginEmail      = email;
    s_loginPassword   = password;
    s_hasPendingLogin = true;
    xSemaphoreGive(s_zwiftMux);

    // Drain any stale completion token before waking worker
    xSemaphoreTake(s_zwiftLoginDoneSem, 0);
    xTaskNotifyGive(s_zwiftTask);

    bool signaled = false;
    for (int waitMs = 0; waitMs < 15000 && !signaled; waitMs += 50) {
        signaled = (xSemaphoreTake(s_zwiftLoginDoneSem, pdMS_TO_TICKS(50)) == pdTRUE);
        yield();
    }

    bool ok = false;
    xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
    s_loginBusy = false;
    if (signaled) {
        ok = s_loginResultOk;
        strncpy(errOut, s_loginResultErr, errOutSize - 1);
        errOut[errOutSize - 1] = '\0';
    } else {
        zwiftWipeString(s_loginEmail);
        zwiftWipeString(s_loginPassword);
        s_hasPendingLogin = false;
        snprintf(errOut, errOutSize, "Zwift sign-in timed out");
    }
    xSemaphoreGive(s_zwiftMux);
    return ok;
}

static void zwiftClearSession() {
    if (s_zwiftMux) {
        xSemaphoreTake(s_zwiftMux, portMAX_DELAY);
        zwiftWipeString(s_accessToken);
        zwiftWipeString(s_refreshToken);
        s_accessExpiresAtMs = 0;
        s_authDead          = false;
        s_hasPendingChal    = false;
        s_pendingChalLen    = 0;
        s_hasPendingReply   = false;
        s_pendingReplyLen   = 0;
        s_solvesOk          = 0;
        s_solvesFail        = 0;
        s_lastHttp          = 0;
        s_lastReplyLen      = 0;
        s_lastSolveMs       = 0;
        zwiftSetLastErrorLocked("");
        xSemaphoreGive(s_zwiftMux);
    }
    zwiftRemoveRefreshTokenNvs();
    Serial.println("[ZWIFT] Cleared Zwift session from NVS");
}
