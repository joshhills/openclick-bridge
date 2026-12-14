/*
 * Track 1 Probe: 04_ble_dlock_probe
 * Target: Waveshare ESP32-S3-Zero (ESP32-S3, 4MB Flash, 2MB QSPI PSRAM, WS2812 on GPIO21 RGB)
 * Purpose:
 *   - Systematic local BLE reverse-engineering probe for Zwift Click v2 Left puck (0x0B).
 *   - Enumerates ALL GATT services/characteristics and subscribes to every Notify/Indicate char.
 *   - Captures 0x2A frames with byte-level live diffing to check whether button state leaks while muted.
 *   - Supports configurable handshake modes (1..6), plain fast reconnect (d), 0x18 reset (r),
 *     0100..0102 probing (p), zwiftboard trio (t), ff 04 00 (f), 10s periodic probes (k), and GATT read/dump (g).
 */

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string>
#include <vector>

static constexpr uint8_t  LED_PIN             = 21;
static constexpr uint16_t ZWIFT_MFR_ID        = 0x094A;
static constexpr uint8_t  TYPE_CLICK_V2_RIGHT = 0x0A;
static constexpr uint8_t  TYPE_CLICK_V2_LEFT  = 0x0B;

static const NimBLEUUID SVC_BATTERY((uint16_t)0x180F);
static const NimBLEUUID CHR_BATTERY_LVL((uint16_t)0x2A19);

static const NimBLEUUID SVC_ZWIFT_CTRL((uint16_t)0xFC82);
static const NimBLEUUID CHR_ASYNC("00000002-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_SYNC_RX("00000003-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_SYNC_TX("00000004-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_100("00000100-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_101("00000101-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_102("00000102-19ca-4651-86e5-fa29dcdd09d1");

static const uint8_t RIDE_ON_BYTES[6]        = {'R', 'i', 'd', 'e', 'O', 'n'};
static const uint8_t RIDE_ON_0203_BYTES[8]   = {'R', 'i', 'd', 'e', 'O', 'n', 0x02, 0x03};
static const uint8_t POST_HANDSHAKE_BYTES[3] = {0xFF, 0x04, 0x00};
static const uint8_t POD_RESET_BYTES[1]      = {0x18};
static const uint8_t CMD_0203[2]             = {0x02, 0x03};
static const uint8_t CMD_000800[3]           = {0x00, 0x08, 0x00};
static const uint8_t CMD_000810[3]           = {0x00, 0x08, 0x10};
static const uint8_t CMD_0202[2]             = {0x02, 0x02};
static const uint8_t CMD_000900[3]           = {0x00, 0x09, 0x00};

static constexpr uint32_t HANDSHAKE_TIMEOUT_MS   = 5000;
static constexpr uint32_t RECONNECT_DELAY_MS     = 1500;
static constexpr uint32_t FAST_RECONNECT_MS      = 400;
static constexpr uint32_t KEEPALIVE_INTERVAL_MS  = 10000;
static constexpr size_t   MAX_SUBS               = 16;

enum class BridgeState {
    SCANNING,
    CONNECTING,
    CONNECTED,
    RECONNECT_WAIT
};

enum class HandshakeMode : uint8_t {
    STD          = 1,
    RIDEON_ONLY  = 2,
    RIDEON_0203  = 3,
    PASSIVE      = 4,
    PRE_0202     = 5,
    PRE_000900   = 6
};

enum class KeepAliveMode : uint8_t {
    OFF         = 0,
    RIDEON      = 1,
    FF0400      = 2,
    TRIO_000800 = 3,
    P0100_0202  = 4,
    BAT_READ    = 5,
    COUNT       = 6
};

struct SubChar {
    char                      tag[16];
    uint16_t                  handle;
    NimBLERemoteCharacteristic* chr;
};

struct RxFrame {
    uint32_t tsMs;
    uint8_t  charIdx;
    uint16_t len;
    uint8_t  data[160];
};

static QueueHandle_t g_rxQueue = nullptr;
static portMUX_TYPE  g_mux     = portMUX_INITIALIZER_UNLOCKED;

static BridgeState   g_state           = BridgeState::SCANNING;
static uint8_t       g_targetType      = TYPE_CLICK_V2_LEFT;
static HandshakeMode g_hsMode          = HandshakeMode::STD;
static KeepAliveMode g_kaMode          = KeepAliveMode::OFF;

static volatile bool g_foundTarget     = false;
static NimBLEAddress g_targetAddr;
static uint8_t       g_targetPuckId[2] = {0, 0};
static int8_t        g_targetRssi      = 0;

static volatile bool g_rideOnAck        = false;
static volatile bool g_disconnected     = false;
static volatile int  g_disconnectReason = 0;

static NimBLEScan*                 g_pScan      = nullptr;
static NimBLEClient*               g_pClient    = nullptr;
static NimBLERemoteCharacteristic* g_pChrAsync  = nullptr;
static NimBLERemoteCharacteristic* g_pChrSyncRx = nullptr;
static NimBLERemoteCharacteristic* g_pChrSyncTx = nullptr;
static NimBLERemoteCharacteristic* g_pChr100    = nullptr;
static NimBLERemoteCharacteristic* g_pChr101    = nullptr;
static NimBLERemoteCharacteristic* g_pChr102    = nullptr;
static NimBLERemoteCharacteristic* g_pChrBat    = nullptr;

static SubChar g_subs[MAX_SUBS];
static size_t  g_subCount = 0;

static uint16_t g_prevMask        = 0xFFFF;
static bool     g_hasPrevMask     = false;
static int16_t  g_lastBattery     = -1;
static uint32_t g_lastBatLogMs    = 0;
static uint32_t g_connectedAtMs   = 0;
static uint32_t g_lastBtnAtMs     = 0;
static uint32_t g_lastKeepAliveMs = 0;
static uint32_t g_btnFramesTotal  = 0;
static uint32_t g_btnDupIgnored   = 0;
static uint32_t g_challengesSeen  = 0;
static uint32_t g_stoppedSeen     = 0;
static uint32_t g_ledPulseUntilMs = 0;
static uint32_t g_reconnectAtMs   = 0;
static uint32_t g_pendingReconnMs = RECONNECT_DELAY_MS;
static uint32_t g_lastHeartbeatMs = 0;

static uint8_t  g_last2a[64];
static size_t   g_last2aLen   = 0;
static uint32_t g_2aCount     = 0;
static uint32_t g_2aDiffCount = 0;
static bool     g_verbose2a   = false;

static const char* buttonName(uint8_t bit) {
    switch (bit) {
        case 0:  return "LEFT";
        case 1:  return "UP";
        case 2:  return "RIGHT";
        case 3:  return "DOWN";
        case 4:  return "A";
        case 5:  return "B";
        case 6:  return "Y";
        case 7:  return "Z";
        case 8:  return "SHIFT_L(-)";
        case 9:  return "SHIFT_DN_L";
        case 10: return "POWERUP_L";
        case 11: return "ONOFF_L";
        case 12: return "SHIFT_R(+)";
        case 13: return "SHIFT_DN_R";
        case 14: return "POWERUP_R";
        case 15: return "ONOFF_R";
        default: return "UNKNOWN";
    }
}

static const char* hsModeName(HandshakeMode m) {
    switch (m) {
        case HandshakeMode::STD:         return "1:STD";
        case HandshakeMode::RIDEON_ONLY: return "2:RIDEON_ONLY";
        case HandshakeMode::RIDEON_0203: return "3:RIDEON_0203";
        case HandshakeMode::PASSIVE:     return "4:PASSIVE";
        case HandshakeMode::PRE_0202:    return "5:PRE_0202";
        case HandshakeMode::PRE_000900:  return "6:PRE_000900";
        default:                         return "UNKNOWN";
    }
}

static const char* kaModeName(KeepAliveMode m) {
    switch (m) {
        case KeepAliveMode::OFF:         return "OFF";
        case KeepAliveMode::RIDEON:      return "RIDEON";
        case KeepAliveMode::FF0400:      return "FF0400";
        case KeepAliveMode::TRIO_000800: return "TRIO_000800";
        case KeepAliveMode::P0100_0202:  return "0100_0202";
        case KeepAliveMode::BAT_READ:    return "BAT_READ";
        default:                         return "OFF";
    }
}

static float dtConnSec(uint32_t nowMs) {
    if (g_connectedAtMs == 0) return 0.0f;
    return (nowMs - g_connectedAtMs) / 1000.0f;
}

static float dtBtnSec(uint32_t nowMs) {
    if (g_lastBtnAtMs == 0) return -1.0f;
    return (nowMs - g_lastBtnAtMs) / 1000.0f;
}

static void setLed(uint8_t r, uint8_t g, uint8_t b) {
    rgbLedWriteOrdered(LED_PIN, LED_COLOR_ORDER_RGB, r, g, b);
}

static void updateLed(uint32_t nowMs) {
    if (nowMs < g_ledPulseUntilMs) {
        setLed(0, 48, 0);
        return;
    }
    switch (g_state) {
        case BridgeState::SCANNING:
        case BridgeState::RECONNECT_WAIT:
            setLed(0, 0, 24);
            break;
        case BridgeState::CONNECTING:
            setLed(24, 0, 24);
            break;
        case BridgeState::CONNECTED:
            setLed(36, 18, 0);
            break;
    }
}

static void printHex(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) Serial.print(' ');
        if (data[i] < 0x10) Serial.print('0');
        Serial.print(data[i], HEX);
    }
}

static void printAscii(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        char c = (char)data[i];
        Serial.print((c >= 0x20 && c <= 0x7E) ? c : '.');
    }
}

static void shortUuidStr(const NimBLEUUID& u, char* out, size_t outLen) {
    std::string s = u.toString();
    if (s.rfind("0000", 0) == 0 && s.length() >= 8) {
        snprintf(out, outLen, "%s", s.substr(4, 4).c_str());
    } else if (s.rfind("0x", 0) == 0 && s.length() >= 6) {
        snprintf(out, outLen, "%s", s.substr(2, 4).c_str());
    } else if (s.length() > 8) {
        snprintf(out, outLen, "%s", s.substr(0, 8).c_str());
    } else {
        snprintf(out, outLen, "%s", s.c_str());
    }
}

static bool decodeVarint(const uint8_t* buf, size_t len, size_t offset, uint64_t* outVal, size_t* nextOffset = nullptr) {
    uint64_t val = 0;
    uint8_t shift = 0;
    for (size_t i = offset; i < len; ++i) {
        uint8_t b = buf[i];
        val |= (uint64_t)(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            *outVal = val;
            if (nextOffset) *nextOffset = i + 1;
            return true;
        }
        shift += 7;
        if (shift > 63) {
            return false;
        }
    }
    return false;
}

static int extractChallengeF3Len(const uint8_t* d, size_t len) {
    if (len < 6 || d[0] != 0xFF || d[1] != 0x03) return -1;
    size_t pos = 3;
    while (pos < len) {
        uint64_t tag = 0;
        if (!decodeVarint(d, len, pos, &tag, &pos)) return -1;
        uint32_t fieldNum = (uint32_t)(tag >> 3);
        uint32_t wireType = (uint32_t)(tag & 0x07);
        if (wireType == 0) {
            uint64_t v = 0;
            if (!decodeVarint(d, len, pos, &v, &pos)) return -1;
        } else if (wireType == 2) {
            uint64_t flen = 0;
            if (!decodeVarint(d, len, pos, &flen, &pos)) return -1;
            if (fieldNum == 3) {
                return (int)flen;
            }
            if (pos + flen > len) return -1;
            pos += (size_t)flen;
        } else {
            return -1;
        }
    }
    return -1;
}

class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        if (g_foundTarget) return;

        uint8_t mfrCount = dev->getManufacturerDataCount();
        for (uint8_t i = 0; i < mfrCount; ++i) {
            std::string m = dev->getManufacturerData(i);
            if (m.size() >= 5) {
                uint16_t companyId = (uint8_t)m[0] | ((uint16_t)(uint8_t)m[1] << 8);
                uint8_t  puckType  = (uint8_t)m[2];
                if (companyId == ZWIFT_MFR_ID && puckType == g_targetType) {
                    portENTER_CRITICAL(&g_mux);
                    if (!g_foundTarget) {
                        g_targetAddr      = dev->getAddress();
                        g_targetPuckId[0] = (uint8_t)m[3];
                        g_targetPuckId[1] = (uint8_t)m[4];
                        g_targetRssi      = dev->getRSSI();
                        g_foundTarget     = true;
                    }
                    portEXIT_CRITICAL(&g_mux);
                    NimBLEDevice::getScan()->stop();
                    return;
                }
            }
        }
    }
};

class ClientCallbacks : public NimBLEClientCallbacks {
    void onDisconnect(NimBLEClient* /*pClient*/, int reason) override {
        g_disconnectReason = reason;
        g_disconnected     = true;
    }
};

static ScanCallbacks   g_scanCallbacks;
static ClientCallbacks g_clientCallbacks;

static void onAnyNotify(NimBLERemoteCharacteristic* chr, uint8_t* pData, size_t length, bool /*isNotify*/) {
    if (length >= 6 && memcmp(pData, RIDE_ON_BYTES, 6) == 0) {
        g_rideOnAck = true;
    }
    if (!g_rxQueue) return;

    uint8_t foundIdx = 0xFF;
    uint16_t h = chr->getHandle();
    for (size_t i = 0; i < g_subCount; ++i) {
        if (g_subs[i].handle == h) {
            foundIdx = (uint8_t)i;
            break;
        }
    }

    RxFrame frame;
    frame.tsMs    = millis();
    frame.charIdx = foundIdx;
    frame.len     = (uint16_t)(length < sizeof(frame.data) ? length : sizeof(frame.data));
    if (frame.len > 0) {
        memcpy(frame.data, pData, frame.len);
    }
    xQueueSend(g_rxQueue, &frame, 0);
}

static const char* charTagForIdx(uint8_t idx) {
    if (idx < g_subCount) return g_subs[idx].tag;
    return "????";
}

static void handle2aFrame(const RxFrame& f) {
    g_2aCount++;
    size_t copyLen = f.len < sizeof(g_last2a) ? f.len : sizeof(g_last2a);
    if (g_2aCount == 1) {
        memcpy(g_last2a, f.data, copyLen);
        g_last2aLen = copyLen;
        Serial.printf("[%8lu ms] [0x2A #1] len=%u dt_conn=%.1fs hex=[",
                      (unsigned long)f.tsMs, (unsigned)f.len, dtConnSec(f.tsMs));
        printHex(f.data, f.len);
        Serial.println("]");
        return;
    }

    bool changed = (copyLen != g_last2aLen) || (memcmp(f.data, g_last2a, copyLen) != 0);
    if (changed) {
        g_2aDiffCount++;
        Serial.printf("[%8lu ms] [DIFF 0x2A #%lu] len=%u->%u dt_conn=%.1fs dt_btn=%.1fs changes=[",
                      (unsigned long)f.tsMs, (unsigned long)g_2aDiffCount,
                      (unsigned)g_last2aLen, (unsigned)copyLen,
                      dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
        size_t maxCmp = (copyLen > g_last2aLen) ? copyLen : g_last2aLen;
        bool firstDiff = true;
        for (size_t i = 0; i < maxCmp; ++i) {
            int prevB = (i < g_last2aLen) ? g_last2a[i] : -1;
            int curB  = (i < copyLen) ? f.data[i] : -1;
            if (prevB != curB) {
                if (!firstDiff) Serial.print(' ');
                firstDiff = false;
                Serial.printf("%u:%02X->%02X", (unsigned)i, prevB < 0 ? 0 : prevB, curB < 0 ? 0 : curB);
            }
        }
        Serial.print("] hex=[");
        printHex(f.data, f.len);
        Serial.println("]");
        memcpy(g_last2a, f.data, copyLen);
        g_last2aLen = copyLen;
    } else if (g_verbose2a || (g_2aCount % 10 == 0)) {
        Serial.printf("[%8lu ms] [0x2A #%lu] (unchanged, diffs=%lu, dt_conn=%.1fs)",
                      (unsigned long)f.tsMs, (unsigned long)g_2aCount, (unsigned long)g_2aDiffCount,
                      dtConnSec(f.tsMs));
        if (g_verbose2a) {
            Serial.print(" hex=[");
            printHex(f.data, f.len);
            Serial.print("]");
        }
        Serial.println();
    }
}

static void handleFrame(const RxFrame& f) {
    const uint8_t* d = f.data;
    size_t len = f.len;
    if (len == 0) return;

    const char* ctag = charTagForIdx(f.charIdx);
    bool isAsyncChar = (strcmp(ctag, "0002") == 0);

    // Log ALL non-0002 frames unconditionally in full hex
    if (!isAsyncChar) {
        Serial.printf("[%8lu ms] [CHAR %s] len=%u dt_conn=%.1fs hex=[",
                      (unsigned long)f.tsMs, ctag, (unsigned)len, dtConnSec(f.tsMs));
        printHex(d, len);
        Serial.println("]");
        return;
    }

    // 23 08 <varint>: Active-low button bitmask
    if (len >= 3 && d[0] == 0x23 && d[1] == 0x08) {
        g_btnFramesTotal++;
        uint64_t val = 0;
        if (!decodeVarint(d, len, 2, &val)) {
            Serial.printf("[%8lu ms] [BTN] malformed varint len=%u\n",
                          (unsigned long)f.tsMs, (unsigned)len);
            return;
        }
        uint16_t mask = (uint16_t)(val & 0xFFFF);

        if (!g_hasPrevMask) {
            g_hasPrevMask = true;
            g_prevMask    = 0xFFFF;
            if (mask == 0xFFFF) {
                g_prevMask = mask;
                Serial.printf("[%8lu ms] [BTN] initial mask=0x%04X (all released) dt_conn=%.1fs\n",
                              (unsigned long)f.tsMs, mask, dtConnSec(f.tsMs));
                return;
            }
        }

        if (mask == g_prevMask) {
            g_btnDupIgnored++;
            return;
        }

        float prevBtnDt = dtBtnSec(f.tsMs);
        g_lastBtnAtMs   = f.tsMs;
        uint16_t changed = mask ^ g_prevMask;
        for (uint8_t bit = 0; bit < 16; ++bit) {
            if (changed & (1U << bit)) {
                bool pressed = ((mask >> bit) & 1U) == 0;
                if (pressed) g_ledPulseUntilMs = millis() + 120;
                Serial.printf("[%8lu ms] [BTN] %-7s %-10s (bit %2u) mask=0x%04X dt_conn=%.1fs dt_btn=%.1fs\n",
                              (unsigned long)f.tsMs,
                              pressed ? "PRESS" : "RELEASE",
                              buttonName(bit),
                              (unsigned)bit,
                              mask,
                              dtConnSec(f.tsMs),
                              prevBtnDt);
            }
        }
        g_prevMask = mask;
        return;
    }

    // 19 10 <varint>: Battery
    if (len >= 3 && d[0] == 0x19 && d[1] == 0x10) {
        uint64_t val = 0;
        if (decodeVarint(d, len, 2, &val)) {
            int16_t pct = (int16_t)val;
            uint32_t now = millis();
            if (pct != g_lastBattery || (now - g_lastBatLogMs >= 30000)) {
                g_lastBattery  = pct;
                g_lastBatLogMs = now;
                Serial.printf("[%8lu ms] [BATTERY] %d%% dt_conn=%.1fs\n",
                              (unsigned long)f.tsMs, (int)pct, dtConnSec(f.tsMs));
            }
            return;
        }
    }

    // ff ...: Challenge / Vendor / Stopped
    if (d[0] == 0xFF && len >= 2) {
        if (d[1] == 0x03) {
            g_challengesSeen++;
            int f3len = extractChallengeF3Len(d, len);
            size_t preview = len < 40 ? len : 40;
            Serial.printf("[%8lu ms] [CHALLENGE] len=%u f3_len=%d dt_conn=%.1fs dt_btn=%.1fs head=[",
                          (unsigned long)f.tsMs, (unsigned)len, f3len,
                          dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
            printHex(d, preview);
            Serial.println(" ...]");
            return;
        }
        if (len == 5 && d[1] == 0x05 && d[2] == 0x00 && (d[3] == 0xEA || d[3] == 0xFA) && d[4] == 0x05) {
            g_stoppedSeen++;
            Serial.printf("[%8lu ms] [STOPPED] exact 5B idle close dt_conn=%.1fs dt_btn=%.1fs hex=[",
                          (unsigned long)f.tsMs, dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
            printHex(d, len);
            Serial.println("]");
            return;
        }
        Serial.printf("[%8lu ms] [CHAR %s] [VENDOR] len=%u dt_conn=%.1fs dt_btn=%.1fs hex=[",
                      (unsigned long)f.tsMs, ctag, (unsigned)len, dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
        printHex(d, len);
        Serial.println("]");
        return;
    }

    // 2a ...: Diffed heartbeat
    if (d[0] == 0x2A) {
        handle2aFrame(f);
        return;
    }

    Serial.printf("[%8lu ms] [CHAR %s] len=%u dt_conn=%.1fs hex=[",
                  (unsigned long)f.tsMs, ctag, (unsigned)len, dtConnSec(f.tsMs));
    printHex(d, len);
    Serial.println("]");
}

static void drainQueue() {
    RxFrame f;
    while (g_rxQueue && xQueueReceive(g_rxQueue, &f, 0) == pdTRUE) {
        handleFrame(f);
    }
}

static void dumpGattAndReadAll(bool doReads) {
    if (!g_pClient || !g_pClient->isConnected()) {
        Serial.println("[GATT] Not connected.");
        return;
    }
    Serial.println("---------------- GATT ENUMERATION ----------------");
    const std::vector<NimBLERemoteService*>& svcs = g_pClient->getServices(true);
    for (NimBLERemoteService* svc : svcs) {
        Serial.printf("SVC %s\n", svc->getUUID().toString().c_str());
        const std::vector<NimBLERemoteCharacteristic*>& chrs = svc->getCharacteristics(true);
        for (NimBLERemoteCharacteristic* chr : chrs) {
            char props[24];
            snprintf(props, sizeof(props), "%s%s%s%s%s",
                     chr->canRead() ? "R " : "",
                     chr->canWrite() ? "W " : "",
                     chr->canWriteNoResponse() ? "WNR " : "",
                     chr->canNotify() ? "N " : "",
                     chr->canIndicate() ? "I " : "");
            Serial.printf("  CHR h=0x%04X uuid=%s props=[%s]",
                          chr->getHandle(), chr->getUUID().toString().c_str(), props);
            if (doReads && chr->canRead()) {
                NimBLEAttValue v = chr->readValue();
                Serial.printf(" val(%u)=[", (unsigned)v.size());
                printHex(v.data(), v.size());
                Serial.print("] \"");
                printAscii(v.data(), v.size());
                Serial.print("\"");
            }
            Serial.println();
        }
    }
    Serial.println("--------------------------------------------------");
}

static void startScanning() {
    g_foundTarget = false;
    g_state       = BridgeState::SCANNING;
    updateLed(millis());
    if (g_pScan) {
        bool ok = g_pScan->start(0, false);
        Serial.printf("[%8lu ms] [SCAN] Waiting for LEFT(0x0B) (start=%s)\n",
                      (unsigned long)millis(), ok ? "OK" : "FAIL");
    }
}

static void cleanupAndScheduleReconnect(const char* reasonMsg, uint32_t delayMs) {
    uint32_t now = millis();
    g_pChrAsync  = nullptr;
    g_pChrSyncRx = nullptr;
    g_pChrSyncTx = nullptr;
    g_pChr100    = nullptr;
    g_pChr101    = nullptr;
    g_pChr102    = nullptr;
    g_pChrBat    = nullptr;
    g_subCount   = 0;

    if (g_pClient && g_pClient->isConnected()) {
        g_pClient->disconnect();
    }
    drainQueue();
    Serial.printf("[%8lu ms] [LINK] %s (dt_conn=%.1fs dt_btn=%.1fs); rescan in %lu ms\n",
                  (unsigned long)now, reasonMsg, dtConnSec(now), dtBtnSec(now), (unsigned long)delayMs);
    g_disconnected    = false;
    g_rideOnAck       = false;
    g_hasPrevMask     = false;
    g_prevMask        = 0xFFFF;
    g_connectedAtMs   = 0;
    g_lastBtnAtMs     = 0;
    g_state           = BridgeState::RECONNECT_WAIT;
    g_pendingReconnMs = delayMs;
    g_reconnectAtMs   = now + delayMs;
}

static bool writeProbeCmd(NimBLERemoteCharacteristic* chr, const char* label, const uint8_t* data, size_t len, bool withRsp) {
    if (!chr) {
        Serial.printf("[PROBE] %s skipped (char missing)\n", label);
        return false;
    }
    bool ok = chr->writeValue(data, len, withRsp);
    Serial.printf("[%8lu ms] [PROBE] TX %s (%s) bytes=[", (unsigned long)millis(), label, withRsp ? "WR" : "WNR");
    printHex(data, len);
    Serial.printf("] -> ok=%d\n", ok ? 1 : 0);
    return ok;
}

static void probeChars100to102() {
    if (g_state != BridgeState::CONNECTED || !g_pClient || !g_pClient->isConnected()) {
        Serial.println("[PROBE] Not connected.");
        return;
    }
    NimBLERemoteCharacteristic* list[3] = {g_pChr100, g_pChr101, g_pChr102};
    const char* names[3] = {"0100", "0101", "0102"};
    for (int i = 0; i < 3; ++i) {
        NimBLERemoteCharacteristic* c = list[i];
        if (!c) {
            Serial.printf("[PROBE] %s not present\n", names[i]);
            continue;
        }
        if (c->canRead()) {
            NimBLEAttValue v = c->readValue();
            Serial.printf("[PROBE] READ %s len=%u hex=[", names[i], (unsigned)v.size());
            printHex(v.data(), v.size());
            Serial.println("]");
        }
        if (c->canWriteNoResponse()) {
            writeProbeCmd(c, names[i], CMD_0202, sizeof(CMD_0202), false);
            delay(40);
            drainQueue();
            writeProbeCmd(c, names[i], CMD_000900, sizeof(CMD_000900), false);
            delay(40);
            drainQueue();
        }
        if (c->canWrite()) {
            writeProbeCmd(c, names[i], CMD_0202, sizeof(CMD_0202), true);
            delay(40);
            drainQueue();
            writeProbeCmd(c, names[i], CMD_000900, sizeof(CMD_000900), true);
            delay(40);
            drainQueue();
        }
    }
}

static void runKeepAliveAction(KeepAliveMode action, const char* tag) {
    uint32_t now = millis();
    if (g_state != BridgeState::CONNECTED || !g_pClient || !g_pClient->isConnected()) {
        Serial.printf("[%8lu ms] [%s] skipped (not connected)\n", (unsigned long)now, tag);
        return;
    }
    switch (action) {
        case KeepAliveMode::RIDEON:
            writeProbeCmd(g_pChrSyncRx, "0003(RideOn)", RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), false);
            break;
        case KeepAliveMode::FF0400:
            writeProbeCmd(g_pChrSyncRx, "0003(ff0400)", POST_HANDSHAKE_BYTES, sizeof(POST_HANDSHAKE_BYTES), false);
            break;
        case KeepAliveMode::TRIO_000800:
            writeProbeCmd(g_pChrSyncRx, "0003(0203)", CMD_0203, sizeof(CMD_0203), false);
            delay(20);
            writeProbeCmd(g_pChrSyncRx, "0003(000800)", CMD_000800, sizeof(CMD_000800), false);
            delay(20);
            writeProbeCmd(g_pChrSyncRx, "0003(000810)", CMD_000810, sizeof(CMD_000810), false);
            break;
        case KeepAliveMode::P0100_0202:
            if (g_pChr100) {
                bool wr = !g_pChr100->canWriteNoResponse() && g_pChr100->canWrite();
                writeProbeCmd(g_pChr100, "0100(0202)", CMD_0202, sizeof(CMD_0202), wr);
            }
            break;
        case KeepAliveMode::BAT_READ:
            if (g_pChrBat && g_pChrBat->canRead()) {
                NimBLEAttValue v = g_pChrBat->readValue();
                int pct = v.size() >= 1 ? (int)v.data()[0] : -1;
                Serial.printf("[%8lu ms] [%s] read 2A19 -> %d%% dt_conn=%.1fs\n",
                              (unsigned long)now, tag, pct, dtConnSec(now));
            }
            break;
        default:
            break;
    }
}

static bool writeSyncRxAndWaitAck(const uint8_t* bytes, size_t len, const char* label) {
    if (!g_pChrSyncRx) return false;
    if (!g_pChrSyncRx->writeValue(bytes, len, false)) {
        Serial.printf("[%8lu ms] [ERR] TX %s -> 0003 failed\n", (unsigned long)millis(), label);
        return false;
    }
    Serial.printf("[%8lu ms] [TX] %s (%u B) -> 0003\n", (unsigned long)millis(), label, (unsigned)len);
    uint32_t waitStart = millis();
    while (!g_rideOnAck && !g_disconnected && (millis() - waitStart < HANDSHAKE_TIMEOUT_MS)) {
        drainQueue();
        delay(10);
    }
    drainQueue();
    if (g_disconnected || !g_rideOnAck) {
        Serial.printf("[%8lu ms] [ERR] RideOn ack failed (disc=%d reason=%d)\n",
                      (unsigned long)millis(), g_disconnected ? 1 : 0, g_disconnectReason);
        return false;
    }
    return true;
}

static bool connectAndHandshake(const NimBLEAddress& addr, const uint8_t puckId[2], int8_t rssi) {
    g_state = BridgeState::CONNECTING;
    updateLed(millis());

    Serial.printf("[%8lu ms] [CONN] Found LEFT(0x0B) id=%02X%02X mac=%s rssi=%d hs=%s\n",
                  (unsigned long)millis(), puckId[0], puckId[1],
                  addr.toString().c_str(), rssi, hsModeName(g_hsMode));

    if (!g_pClient) {
        g_pClient = NimBLEDevice::createClient();
        g_pClient->setClientCallbacks(&g_clientCallbacks, false);
        g_pClient->setConnectTimeout(5000);
    }

    g_pChrAsync    = nullptr;
    g_pChrSyncRx   = nullptr;
    g_pChrSyncTx   = nullptr;
    g_pChr100      = nullptr;
    g_pChr101      = nullptr;
    g_pChr102      = nullptr;
    g_pChrBat      = nullptr;
    g_subCount     = 0;
    g_disconnected = false;
    g_rideOnAck    = false;
    g_last2aLen    = 0;
    g_2aCount      = 0;
    g_2aDiffCount  = 0;
    if (g_rxQueue) xQueueReset(g_rxQueue);

    if (!g_pClient->connect(addr, true, false, true)) {
        Serial.printf("[%8lu ms] [CONN] BLE connect() failed\n", (unsigned long)millis());
        return false;
    }
    uint32_t connMs = millis();
    g_connectedAtMs = connMs;
    g_lastBtnAtMs   = 0;
    Serial.printf("[%8lu ms] [CONN] Connected (MTU=%u, no bonding)\n",
                  (unsigned long)connMs, g_pClient->getMTU());

    // Enumerate EVERY service & characteristic, read info, and subscribe to ALL N/I chars
    dumpGattAndReadAll(true);

    const std::vector<NimBLERemoteService*>& svcs = g_pClient->getServices(false);
    for (NimBLERemoteService* svc : svcs) {
        const std::vector<NimBLERemoteCharacteristic*>& chrs = svc->getCharacteristics(false);
        for (NimBLERemoteCharacteristic* chr : chrs) {
            if (svc->getUUID() == SVC_ZWIFT_CTRL) {
                if (chr->getUUID() == CHR_ASYNC)   g_pChrAsync  = chr;
                if (chr->getUUID() == CHR_SYNC_RX) g_pChrSyncRx = chr;
                if (chr->getUUID() == CHR_SYNC_TX) g_pChrSyncTx = chr;
                if (chr->getUUID() == CHR_100)     g_pChr100    = chr;
                if (chr->getUUID() == CHR_101)     g_pChr101    = chr;
                if (chr->getUUID() == CHR_102)     g_pChr102    = chr;
            } else if (svc->getUUID() == SVC_BATTERY && chr->getUUID() == CHR_BATTERY_LVL) {
                g_pChrBat = chr;
                if (chr->canRead()) {
                    NimBLEAttValue v = chr->readValue();
                    if (v.size() >= 1) {
                        g_lastBattery  = (int16_t)v.data()[0];
                        g_lastBatLogMs = millis();
                    }
                }
            }

            if ((chr->canNotify() || chr->canIndicate()) && g_subCount < MAX_SUBS) {
                SubChar& sc = g_subs[g_subCount];
                shortUuidStr(chr->getUUID(), sc.tag, sizeof(sc.tag));
                sc.handle = chr->getHandle();
                sc.chr    = chr;
                bool useNotify = chr->canNotify();
                size_t idx = g_subCount++;
                bool subOk = chr->subscribe(useNotify, onAnyNotify, true);
                Serial.printf("[SUB] #%u uuid=%s (%s) h=0x%04X -> %s\n",
                              (unsigned)idx, sc.tag, useNotify ? "NOTIFY" : "INDICATE",
                              sc.handle, subOk ? "OK" : "FAIL");
            }
        }
    }

    if (!g_pChrAsync || !g_pChrSyncRx || !g_pChrSyncTx) {
        Serial.println("[ERR] Missing core FC82 chars (0002/0003/0004)");
        return false;
    }

    // Run selected handshake mode
    switch (g_hsMode) {
        case HandshakeMode::STD:
            if (!writeSyncRxAndWaitAck(RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), "RideOn")) return false;
            writeProbeCmd(g_pChrSyncRx, "0003(ff0400)", POST_HANDSHAKE_BYTES, sizeof(POST_HANDSHAKE_BYTES), false);
            break;
        case HandshakeMode::RIDEON_ONLY:
            if (!writeSyncRxAndWaitAck(RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), "RideOn")) return false;
            break;
        case HandshakeMode::RIDEON_0203:
            if (!writeSyncRxAndWaitAck(RIDE_ON_0203_BYTES, sizeof(RIDE_ON_0203_BYTES), "RideOn+0203")) return false;
            break;
        case HandshakeMode::PASSIVE:
            Serial.printf("[%8lu ms] [TX] PASSIVE mode — zero writes sent\n", (unsigned long)millis());
            break;
        case HandshakeMode::PRE_0202:
            if (!writeSyncRxAndWaitAck(RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), "RideOn")) return false;
            if (g_pChr100) {
                bool ok = g_pChr100->canWriteNoResponse()
                              ? writeProbeCmd(g_pChr100, "0100(0202)", CMD_0202, sizeof(CMD_0202), false)
                              : false;
                if (!ok && g_pChr100->canWrite()) {
                    writeProbeCmd(g_pChr100, "0100(0202)", CMD_0202, sizeof(CMD_0202), true);
                }
            }
            break;
        case HandshakeMode::PRE_000900:
            if (!writeSyncRxAndWaitAck(RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), "RideOn")) return false;
            if (g_pChr100) {
                bool ok = g_pChr100->canWriteNoResponse()
                              ? writeProbeCmd(g_pChr100, "0100(000900)", CMD_000900, sizeof(CMD_000900), false)
                              : false;
                if (!ok && g_pChr100->canWrite()) {
                    writeProbeCmd(g_pChr100, "0100(000900)", CMD_000900, sizeof(CMD_000900), true);
                }
            }
            break;
    }

    g_hasPrevMask     = false;
    g_prevMask        = 0xFFFF;
    g_btnFramesTotal  = 0;
    g_btnDupIgnored   = 0;
    g_challengesSeen  = 0;
    g_stoppedSeen     = 0;
    g_lastKeepAliveMs = millis();
    g_state           = BridgeState::CONNECTED;
    updateLed(millis());

    Serial.printf("[%8lu ms] [READY] Handshake complete (%s, ka=%s). Watching all chars & 0x2A diffs...\n",
                  (unsigned long)millis(), hsModeName(g_hsMode), kaModeName(g_kaMode));
    return true;
}

static void printHelp() {
    Serial.println("Commands:");
    Serial.println("  h : help                       s : status summary");
    Serial.println("  g : dump GATT & read all       d : plain BLE disconnect + fast reconnect (400ms)");
    Serial.println("  r : write 0x18 reboot to 0003  p : probe 0100/0101/0102 (read + 0202/000900)");
    Serial.println("  t : write zwiftboard trio      f : write ff 04 00 to 0003");
    Serial.println("  k : cycle 10s keep-alive       a : toggle verbose 0x2A hex");
    Serial.println("  1..6 : set HS mode + plain reconnect (1=STD 2=RideOn 3=+0203 4=Passive 5=0100:0202 6=0100:000900)");
}

static void printStatusSummary() {
    uint32_t now = millis();
    const char* stStr = "UNKNOWN";
    switch (g_state) {
        case BridgeState::SCANNING:       stStr = "SCANNING"; break;
        case BridgeState::CONNECTING:     stStr = "CONNECTING"; break;
        case BridgeState::CONNECTED:      stStr = "CONNECTED"; break;
        case BridgeState::RECONNECT_WAIT: stStr = "RECONNECT_WAIT"; break;
    }
    Serial.printf("[%8lu ms] [STATUS] state=%s hs=%s ka=%s bat=%d%% dt_conn=%.1fs dt_btn=%.1fs btn=%lu chal=%lu stop=%lu 2a=%lu(diffs=%lu)\n",
                  (unsigned long)now, stStr, hsModeName(g_hsMode), kaModeName(g_kaMode),
                  (int)g_lastBattery, dtConnSec(now), dtBtnSec(now),
                  (unsigned long)g_btnFramesTotal, (unsigned long)g_challengesSeen,
                  (unsigned long)g_stoppedSeen, (unsigned long)g_2aCount, (unsigned long)g_2aDiffCount);
}

void setup() {
    setLed(0, 0, 24);
    Serial.begin(115200);
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0 < 2500)) delay(10);
    delay(200);

    uint8_t baseMac[6] = {};
    esp_efuse_mac_get_default(baseMac);

    Serial.println();
    Serial.println("============================================================");
    Serial.println("  Track 1 Probe: 04_ble_dlock_probe (LEFT 0x0B Local BLE)");
    Serial.println("============================================================");
    Serial.printf("Chip: %s rev %d | Flash: %u MB | PSRAM: %u KB\n",
                  ESP.getChipModel(), ESP.getChipRevision(),
                  ESP.getFlashChipSize() / (1024 * 1024), ESP.getPsramSize() / 1024);
    printHelp();
    Serial.println("------------------------------------------------------------");

    g_rxQueue = xQueueCreate(64, sizeof(RxFrame));

    NimBLEDevice::init("");
    NimBLEDevice::setPower(9);

    g_pScan = NimBLEDevice::getScan();
    g_pScan->setScanCallbacks(&g_scanCallbacks, false);
    g_pScan->setActiveScan(true);
    g_pScan->setInterval(45);
    g_pScan->setWindow(30);
    g_pScan->setMaxResults(0);

    startScanning();
}

void loop() {
    uint32_t nowMs = millis();
    updateLed(nowMs);

    while (Serial.available() > 0) {
        int c = Serial.read();
        if (c == 'h' || c == 'H') {
            printHelp();
        } else if (c == 's' || c == 'S') {
            printStatusSummary();
        } else if (c == 'g' || c == 'G') {
            dumpGattAndReadAll(true);
        } else if (c == 'd' || c == 'D') {
            Serial.printf("[%8lu ms] [CMD] Plain disconnect & fast reconnect\n", (unsigned long)nowMs);
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            cleanupAndScheduleReconnect("plain user disconnect", FAST_RECONNECT_MS);
        } else if (c == 'r' || c == 'R') {
            writeProbeCmd(g_pChrSyncRx, "0003(RESET 0x18)", POD_RESET_BYTES, sizeof(POD_RESET_BYTES), false);
        } else if (c == 'p' || c == 'P') {
            probeChars100to102();
        } else if (c == 't' || c == 'T') {
            runKeepAliveAction(KeepAliveMode::TRIO_000800, "ONESHOT");
        } else if (c == 'f' || c == 'F') {
            runKeepAliveAction(KeepAliveMode::FF0400, "ONESHOT");
        } else if (c == 'k' || c == 'K') {
            uint8_t next = ((uint8_t)g_kaMode + 1) % (uint8_t)KeepAliveMode::COUNT;
            g_kaMode = (KeepAliveMode)next;
            g_lastKeepAliveMs = nowMs;
            Serial.printf("[%8lu ms] [CMD] 10s Periodic probe = %s\n", (unsigned long)nowMs, kaModeName(g_kaMode));
        } else if (c == 'a' || c == 'A') {
            g_verbose2a = !g_verbose2a;
            Serial.printf("[%8lu ms] [CMD] verbose 0x2A = %s\n", (unsigned long)nowMs, g_verbose2a ? "ON" : "OFF");
        } else if (c >= '1' && c <= '6') {
            g_hsMode = (HandshakeMode)(c - '0');
            Serial.printf("[%8lu ms] [CMD] Set hs=%s -> plain fast reconnect\n",
                          (unsigned long)nowMs, hsModeName(g_hsMode));
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            if (g_state == BridgeState::CONNECTED || g_state == BridgeState::CONNECTING) {
                cleanupAndScheduleReconnect("hs mode switched", FAST_RECONNECT_MS);
            }
        }
    }

    drainQueue();

    if (g_state == BridgeState::SCANNING) {
        if (g_foundTarget) {
            NimBLEAddress addr;
            uint8_t puckId[2];
            int8_t rssi;
            portENTER_CRITICAL(&g_mux);
            addr      = g_targetAddr;
            puckId[0] = g_targetPuckId[0];
            puckId[1] = g_targetPuckId[1];
            rssi      = g_targetRssi;
            g_foundTarget = false;
            portEXIT_CRITICAL(&g_mux);

            if (!connectAndHandshake(addr, puckId, rssi)) {
                cleanupAndScheduleReconnect("connect/handshake failed", RECONNECT_DELAY_MS);
            }
        } else if (g_pScan && !g_pScan->isScanning()) {
            g_pScan->start(0, false);
        }
    } else if (g_state == BridgeState::CONNECTED) {
        if (g_disconnected || (g_pClient && !g_pClient->isConnected())) {
            char msg[64];
            snprintf(msg, sizeof(msg), "BLE disconnected (reason=%d)", g_disconnectReason);
            cleanupAndScheduleReconnect(msg, RECONNECT_DELAY_MS);
        } else if (g_kaMode != KeepAliveMode::OFF && (nowMs - g_lastKeepAliveMs >= KEEPALIVE_INTERVAL_MS)) {
            g_lastKeepAliveMs = nowMs;
            runKeepAliveAction(g_kaMode, "KEEPALIVE10S");
        }
    } else if (g_state == BridgeState::RECONNECT_WAIT) {
        if ((int32_t)(nowMs - g_reconnectAtMs) >= 0) {
            startScanning();
        }
    }

    if (nowMs - g_lastHeartbeatMs >= 10000) {
        g_lastHeartbeatMs = nowMs;
        printStatusSummary();
    }

    delay(10);
}
