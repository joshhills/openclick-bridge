/*
 * Milestone 2 / 2.5: 02_ble_click_handshake
 * Target: Waveshare ESP32-S3-Zero (ESP32-S3, 4MB Flash, 2MB QSPI PSRAM, WS2812 on GPIO21 RGB)
 * Purpose:
 *   - Connect without bonding to Zwift Click v2 (Milestone 2.5 defaults to RIGHT 0x0A; switchable via 'l'/'r').
 *   - Read Device Info (0x180A) & Battery (0x180F), perform RideOn (+ optional 02 03) + ff 04 00 handshake.
 *   - Decode LEB128 active-low button bitmasks (23 08 ...), log ff 03 D-Lock challenge length & head,
 *     track exact dt_conn / dt_btn timestamps for ~50s idle ff 05 00 ea/fa 05 window probing,
 *     and support runtime keep-alive experiments (k/f/b/1/2/l/r/d/s) without reflashing.
 */

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string>

static constexpr uint8_t  LED_PIN             = 21;
static constexpr uint16_t ZWIFT_MFR_ID        = 0x094A;
static constexpr uint8_t  TYPE_CLICK_V2_RIGHT = 0x0A;
static constexpr uint8_t  TYPE_CLICK_V2_LEFT  = 0x0B;

static const NimBLEUUID SVC_DEVICE_INFO((uint16_t)0x180A);
static const NimBLEUUID CHR_MANUFACTURER((uint16_t)0x2A29);
static const NimBLEUUID CHR_SERIAL((uint16_t)0x2A25);
static const NimBLEUUID CHR_HW_REV((uint16_t)0x2A27);
static const NimBLEUUID CHR_FW_REV((uint16_t)0x2A26);

static const NimBLEUUID SVC_BATTERY((uint16_t)0x180F);
static const NimBLEUUID CHR_BATTERY_LVL((uint16_t)0x2A19);

static const NimBLEUUID SVC_ZWIFT_CTRL((uint16_t)0xFC82);
static const NimBLEUUID CHR_ASYNC("00000002-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_SYNC_RX("00000003-19ca-4651-86e5-fa29dcdd09d1");
static const NimBLEUUID CHR_SYNC_TX("00000004-19ca-4651-86e5-fa29dcdd09d1");

static const uint8_t RIDE_ON_BYTES[6]        = {'R', 'i', 'd', 'e', 'O', 'n'};
static const uint8_t RIDE_ON_0203_BYTES[8]   = {'R', 'i', 'd', 'e', 'O', 'n', 0x02, 0x03};
static const uint8_t POST_HANDSHAKE_BYTES[3] = {0xFF, 0x04, 0x00};

static constexpr uint32_t HANDSHAKE_TIMEOUT_MS   = 5000;
static constexpr uint32_t RECONNECT_DELAY_MS     = 1500;
static constexpr uint32_t KEEPALIVE_INTERVAL_MS  = 25000;

enum class BridgeState {
    SCANNING,
    CONNECTING,
    CONNECTED,
    RECONNECT_WAIT
};

enum class HandshakeMode {
    RIDEON_STD = 1,
    RIDEON_0203 = 2
};

enum class KeepAliveMode {
    OFF = 0,
    FF0400 = 1,
    RIDEON = 2,
    BATREAD = 3
};

struct RxFrame {
    uint32_t tsMs;
    uint8_t  charTag;  // 2 = ASYNC (0002), 4 = SYNC_TX (0004)
    uint16_t len;
    uint8_t  data[128];
};

static QueueHandle_t g_rxQueue = nullptr;
static portMUX_TYPE  g_mux     = portMUX_INITIALIZER_UNLOCKED;

static BridgeState   g_state           = BridgeState::SCANNING;
static uint8_t       g_targetType      = TYPE_CLICK_V2_RIGHT;  // Milestone 2.5 default: Right puck (0x0A)
static HandshakeMode g_hsMode          = HandshakeMode::RIDEON_STD;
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
static NimBLERemoteCharacteristic* g_pChrSyncRx = nullptr;
static NimBLERemoteCharacteristic* g_pChrBat    = nullptr;

static uint16_t      g_prevMask        = 0xFFFF;
static bool          g_hasPrevMask     = false;
static int16_t       g_lastBattery     = -1;
static uint32_t      g_lastBatLogMs    = 0;
static uint32_t      g_connectedAtMs   = 0;
static uint32_t      g_lastBtnAtMs     = 0;
static uint32_t      g_lastKeepAliveMs = 0;
static uint32_t      g_btnFramesTotal  = 0;
static uint32_t      g_btnDupIgnored   = 0;
static uint32_t      g_challengesSeen  = 0;
static uint32_t      g_stoppedSeen     = 0;
static uint32_t      g_logFramesSeen   = 0;
static uint32_t      g_ledPulseUntilMs = 0;
static uint32_t      g_reconnectAtMs   = 0;
static uint32_t      g_lastHeartbeatMs = 0;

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

static const char* targetName(uint8_t t) {
    return (t == TYPE_CLICK_V2_LEFT) ? "LEFT(0x0B)" : "RIGHT(0x0A)";
}

static const char* hsModeName(HandshakeMode m) {
    return (m == HandshakeMode::RIDEON_STD) ? "RIDEON_STD" : "RIDEON_0203";
}

static const char* kaModeName(KeepAliveMode m) {
    switch (m) {
        case KeepAliveMode::OFF:     return "OFF";
        case KeepAliveMode::FF0400:  return "FF0400";
        case KeepAliveMode::RIDEON:  return "RIDEON";
        case KeepAliveMode::BATREAD: return "BATREAD";
        default:                     return "OFF";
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
    // Verified on Waveshare ESP32-S3-Zero GPIO21 in Milestone 2: WS2812 expects RGB order.
    rgbLedWriteOrdered(LED_PIN, LED_COLOR_ORDER_RGB, r, g, b);
}

static void updateLed(uint32_t nowMs) {
    if (nowMs < g_ledPulseUntilMs) {
        setLed(0, 48, 0);  // Green flash on button press
        return;
    }
    switch (g_state) {
        case BridgeState::SCANNING:
        case BridgeState::RECONNECT_WAIT:
            setLed(0, 0, 24);    // Dim blue: scanning
            break;
        case BridgeState::CONNECTING:
            setLed(24, 0, 24);   // Purple: connecting / handshaking
            break;
        case BridgeState::CONNECTED:
            setLed(36, 18, 0);   // Amber: Click connected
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

static bool decodeVarint(const uint8_t* buf, size_t len, size_t offset, uint64_t* outVal) {
    uint64_t val = 0;
    uint8_t shift = 0;
    for (size_t i = offset; i < len; ++i) {
        uint8_t b = buf[i];
        val |= (uint64_t)(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            *outVal = val;
            return true;
        }
        shift += 7;
        if (shift > 63) {
            return false;
        }
    }
    return false;
}

class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        if (g_foundTarget) return;

        uint8_t wantedType = g_targetType;
        uint8_t mfrCount = dev->getManufacturerDataCount();
        for (uint8_t i = 0; i < mfrCount; ++i) {
            std::string m = dev->getManufacturerData(i);
            if (m.size() >= 5) {
                uint16_t companyId = (uint8_t)m[0] | ((uint16_t)(uint8_t)m[1] << 8);
                uint8_t  puckType  = (uint8_t)m[2];
                if (companyId == ZWIFT_MFR_ID && puckType == wantedType) {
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
        g_disconnected = true;
    }
};

static ScanCallbacks   g_scanCallbacks;
static ClientCallbacks g_clientCallbacks;

static void enqueueNotify(uint8_t charTag, const uint8_t* pData, size_t length) {
    if (length >= 6 && memcmp(pData, RIDE_ON_BYTES, 6) == 0) {
        g_rideOnAck = true;
    }
    if (!g_rxQueue) return;

    RxFrame frame;
    frame.tsMs    = millis();
    frame.charTag = charTag;
    frame.len     = (uint16_t)(length < sizeof(frame.data) ? length : sizeof(frame.data));
    if (frame.len > 0) {
        memcpy(frame.data, pData, frame.len);
    }
    xQueueSend(g_rxQueue, &frame, 0);
}

static void onNotifyAsync(NimBLERemoteCharacteristic* /*chr*/, uint8_t* pData, size_t length, bool /*isNotify*/) {
    enqueueNotify(2, pData, length);
}

static void onNotifySyncTx(NimBLERemoteCharacteristic* /*chr*/, uint8_t* pData, size_t length, bool /*isNotify*/) {
    enqueueNotify(4, pData, length);
}

static void handleFrame(const RxFrame& f) {
    const uint8_t* d = f.data;
    size_t len = f.len;
    if (len == 0) return;

    // RideOn echo
    if (len >= 6 && memcmp(d, RIDE_ON_BYTES, 6) == 0) {
        Serial.printf("[%8lu ms] [RIDEON] ch=%04u len=%u dt_conn=%.1fs hex=[",
                      (unsigned long)f.tsMs, f.charTag, (unsigned)len, dtConnSec(f.tsMs));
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
            g_prevMask = 0xFFFF;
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
        g_lastBtnAtMs = f.tsMs;
        uint16_t changed = mask ^ g_prevMask;
        for (uint8_t bit = 0; bit < 16; ++bit) {
            if (changed & (1U << bit)) {
                bool pressed = ((mask >> bit) & 1U) == 0;  // Active-low: 0 = pressed
                if (pressed) {
                    g_ledPulseUntilMs = millis() + 120;
                }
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

    // 19 10 <varint>: Battery percentage
    if (len >= 3 && d[0] == 0x19 && d[1] == 0x10) {
        uint64_t val = 0;
        if (decodeVarint(d, len, 2, &val)) {
            int16_t pct = (int16_t)val;
            uint32_t now = millis();
            if (pct != g_lastBattery || (now - g_lastBatLogMs >= 30000)) {
                g_lastBattery = pct;
                g_lastBatLogMs = now;
                Serial.printf("[%8lu ms] [BATTERY] %d%% dt_conn=%.1fs\n",
                              (unsigned long)f.tsMs, (int)pct, dtConnSec(f.tsMs));
            }
            return;
        }
    }

    // ff ...: Vendor / D-Lock challenge / Stopped window
    if (d[0] == 0xFF && len >= 2) {
        if (d[1] == 0x03) {
            g_challengesSeen++;
            size_t preview = len < 24 ? len : 24;
            Serial.printf("[%8lu ms] [CHALLENGE] full_len=%u (ignored) dt_conn=%.1fs dt_btn=%.1fs head=[",
                          (unsigned long)f.tsMs, (unsigned)len, dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
            printHex(d, preview);
            Serial.println(" ...]");
            return;
        }
        if (len >= 5 && d[1] == 0x05 && d[2] == 0x00 && (d[3] == 0xEA || d[3] == 0xFA) && d[4] == 0x05) {
            g_stoppedSeen++;
            Serial.printf("[%8lu ms] [STOPPED] idle window closed (no 0x18 reset) dt_conn=%.1fs dt_btn=%.1fs hex=[",
                          (unsigned long)f.tsMs, dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
            printHex(d, len);
            Serial.println("]");
            return;
        }
        Serial.printf("[%8lu ms] [VENDOR] ch=%04u len=%u dt_conn=%.1fs dt_btn=%.1fs hex=[",
                      (unsigned long)f.tsMs, f.charTag, (unsigned)len, dtConnSec(f.tsMs), dtBtnSec(f.tsMs));
        printHex(d, len);
        Serial.println("]");
        return;
    }

    // 2a ...: Log record (quiet counter so idle 60-90s windows stay readable)
    if (d[0] == 0x2A) {
        g_logFramesSeen++;
        return;
    }

    Serial.printf("[%8lu ms] [UNKNOWN] ch=%04u len=%u dt_conn=%.1fs hex=[",
                  (unsigned long)f.tsMs, f.charTag, (unsigned)len, dtConnSec(f.tsMs));
    printHex(d, len);
    Serial.println("]");
}

static void drainQueue() {
    RxFrame f;
    while (g_rxQueue && xQueueReceive(g_rxQueue, &f, 0) == pdTRUE) {
        handleFrame(f);
    }
}

static void readAndPrintStringChar(NimBLERemoteService* svc, const NimBLEUUID& uuid, const char* label) {
    NimBLERemoteCharacteristic* chr = svc->getCharacteristic(uuid);
    if (!chr || !chr->canRead()) return;
    NimBLEAttValue val = chr->readValue();
    if (val.size() > 0) {
        std::string s(reinterpret_cast<const char*>(val.data()), val.size());
        Serial.printf("  %-14s: %s\n", label, s.c_str());
    }
}

static void startScanning() {
    g_foundTarget = false;
    g_state = BridgeState::SCANNING;
    updateLed(millis());
    if (g_pScan) {
        bool ok = g_pScan->start(0, false);
        Serial.printf("[%8lu ms] [SCAN] Waiting for Zwift Click %s (start=%s, LED=BLUE)\n",
                      (unsigned long)millis(), targetName(g_targetType), ok ? "OK" : "FAIL");
    }
}

static void cleanupAndScheduleReconnect(const char* reasonMsg) {
    uint32_t now = millis();
    // Clear remote characteristic pointers BEFORE disconnecting so no stale pointers remain
    g_pChrSyncRx = nullptr;
    g_pChrBat    = nullptr;

    if (g_pClient && g_pClient->isConnected()) {
        g_pClient->disconnect();
    }
    drainQueue();
    Serial.printf("[%8lu ms] [LINK] %s (dt_conn=%.1fs dt_btn=%.1fs); rescanning in %lu ms\n",
                  (unsigned long)now, reasonMsg, dtConnSec(now), dtBtnSec(now),
                  (unsigned long)RECONNECT_DELAY_MS);
    g_disconnected  = false;
    g_rideOnAck     = false;
    g_hasPrevMask   = false;
    g_prevMask      = 0xFFFF;
    g_connectedAtMs = 0;
    g_lastBtnAtMs   = 0;
    g_state         = BridgeState::RECONNECT_WAIT;
    g_reconnectAtMs = now + RECONNECT_DELAY_MS;
}

static void runKeepAliveAction(KeepAliveMode action, const char* tag) {
    uint32_t now = millis();
    if (g_state != BridgeState::CONNECTED || !g_pClient || !g_pClient->isConnected()) {
        Serial.printf("[%8lu ms] [%s] skipped (not connected)\n", (unsigned long)now, tag);
        return;
    }

    if (action == KeepAliveMode::FF0400) {
        bool ok = g_pChrSyncRx && g_pChrSyncRx->writeValue(POST_HANDSHAKE_BYTES, sizeof(POST_HANDSHAKE_BYTES), false);
        Serial.printf("[%8lu ms] [%s] write ff 04 00 -> 0003 ok=%d dt_conn=%.1fs dt_btn=%.1fs\n",
                      (unsigned long)now, tag, ok ? 1 : 0, dtConnSec(now), dtBtnSec(now));
    } else if (action == KeepAliveMode::RIDEON) {
        bool ok = g_pChrSyncRx && g_pChrSyncRx->writeValue(RIDE_ON_BYTES, sizeof(RIDE_ON_BYTES), false);
        Serial.printf("[%8lu ms] [%s] write RideOn -> 0003 ok=%d dt_conn=%.1fs dt_btn=%.1fs\n",
                      (unsigned long)now, tag, ok ? 1 : 0, dtConnSec(now), dtBtnSec(now));
    } else if (action == KeepAliveMode::BATREAD) {
        int val = -1;
        if (g_pChrBat && g_pChrBat->canRead()) {
            NimBLEAttValue v = g_pChrBat->readValue();
            if (v.size() >= 1) val = (int)v.data()[0];
        }
        Serial.printf("[%8lu ms] [%s] read 2A19 -> %d%% dt_conn=%.1fs dt_btn=%.1fs\n",
                      (unsigned long)now, tag, val, dtConnSec(now), dtBtnSec(now));
    }
}

static bool connectAndHandshake(const NimBLEAddress& addr, const uint8_t puckId[2], int8_t rssi) {
    g_state = BridgeState::CONNECTING;
    updateLed(millis());

    Serial.printf("[%8lu ms] [CONN] Target found: %s puck_id=%02X%02X mac=%s rssi=%d\n",
                  (unsigned long)millis(),
                  targetName(g_targetType),
                  puckId[0], puckId[1],
                  addr.toString().c_str(),
                  rssi);

    if (!g_pClient) {
        g_pClient = NimBLEDevice::createClient();
        g_pClient->setClientCallbacks(&g_clientCallbacks, false);
        g_pClient->setConnectTimeout(5000);
    }

    g_pChrSyncRx   = nullptr;
    g_pChrBat      = nullptr;
    g_disconnected = false;
    g_rideOnAck    = false;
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

    // Best-effort Device Information (0x180A)
    NimBLERemoteService* devInfoSvc = g_pClient->getService(SVC_DEVICE_INFO);
    if (devInfoSvc) {
        Serial.println("[DEVINFO 0x180A]");
        readAndPrintStringChar(devInfoSvc, CHR_MANUFACTURER, "Manufacturer");
        readAndPrintStringChar(devInfoSvc, CHR_SERIAL,       "Serial");
        readAndPrintStringChar(devInfoSvc, CHR_HW_REV,       "HW Rev");
        readAndPrintStringChar(devInfoSvc, CHR_FW_REV,       "FW Rev");
    }

    // Best-effort initial Battery (0x180F)
    NimBLERemoteService* batSvc = g_pClient->getService(SVC_BATTERY);
    if (batSvc) {
        g_pChrBat = batSvc->getCharacteristic(CHR_BATTERY_LVL);
        if (g_pChrBat && g_pChrBat->canRead()) {
            NimBLEAttValue v = g_pChrBat->readValue();
            if (v.size() >= 1) {
                g_lastBattery = (int16_t)v.data()[0];
                g_lastBatLogMs = millis();
                Serial.printf("[%8lu ms] [BATTERY] initial=%d%%\n",
                              (unsigned long)millis(), (int)g_lastBattery);
            }
        }
    }

    // Zwift Controller Service (0xFC82)
    NimBLERemoteService* zwiftSvc = g_pClient->getService(SVC_ZWIFT_CTRL);
    if (!zwiftSvc) {
        Serial.printf("[%8lu ms] [ERR] Service 0xFC82 not found!\n", (unsigned long)millis());
        return false;
    }

    NimBLERemoteCharacteristic* chrAsync  = zwiftSvc->getCharacteristic(CHR_ASYNC);
    NimBLERemoteCharacteristic* chrSyncRx = zwiftSvc->getCharacteristic(CHR_SYNC_RX);
    NimBLERemoteCharacteristic* chrSyncTx = zwiftSvc->getCharacteristic(CHR_SYNC_TX);

    if (!chrAsync || !chrSyncRx || !chrSyncTx) {
        Serial.printf("[%8lu ms] [ERR] Missing FC82 characteristics (async=%p rx=%p tx=%p)\n",
                      (unsigned long)millis(), chrAsync, chrSyncRx, chrSyncTx);
        return false;
    }
    g_pChrSyncRx = chrSyncRx;

    // Subscribe: 0002 notifications=true, 0004 indications=false
    if (!chrAsync->subscribe(true, onNotifyAsync, true)) {
        Serial.printf("[%8lu ms] [ERR] Failed to subscribe ASYNC (0002)\n", (unsigned long)millis());
        return false;
    }
    if (!chrSyncTx->subscribe(false, onNotifySyncTx, true)) {
        Serial.printf("[%8lu ms] [ERR] Failed to subscribe SYNC_TX (0004) indications\n", (unsigned long)millis());
        return false;
    }

    // Write RideOn (or RideOn + 02 03) without response
    const uint8_t* hsBytes = (g_hsMode == HandshakeMode::RIDEON_0203) ? RIDE_ON_0203_BYTES : RIDE_ON_BYTES;
    size_t hsLen           = (g_hsMode == HandshakeMode::RIDEON_0203) ? sizeof(RIDE_ON_0203_BYTES) : sizeof(RIDE_ON_BYTES);

    if (!chrSyncRx->writeValue(hsBytes, hsLen, false)) {
        Serial.printf("[%8lu ms] [ERR] Failed to write %s to SYNC_RX (0003)\n",
                      (unsigned long)millis(), hsModeName(g_hsMode));
        return false;
    }
    Serial.printf("[%8lu ms] [TX] Wrote %s (%u B) to 0003 (write-no-rsp)\n",
                  (unsigned long)millis(), hsModeName(g_hsMode), (unsigned)hsLen);

    uint32_t waitStart = millis();
    while (!g_rideOnAck && !g_disconnected && (millis() - waitStart < HANDSHAKE_TIMEOUT_MS)) {
        drainQueue();
        delay(10);
    }
    drainQueue();

    if (g_disconnected) {
        Serial.printf("[%8lu ms] [ERR] Disconnected during RideOn wait (reason=%d)\n",
                      (unsigned long)millis(), g_disconnectReason);
        return false;
    }
    if (!g_rideOnAck) {
        Serial.printf("[%8lu ms] [ERR] RideOn ack timeout (%lu ms)\n",
                      (unsigned long)millis(), (unsigned long)HANDSHAKE_TIMEOUT_MS);
        return false;
    }

    // Write POST_HANDSHAKE (ff 04 00) without response
    if (!chrSyncRx->writeValue(POST_HANDSHAKE_BYTES, sizeof(POST_HANDSHAKE_BYTES), false)) {
        Serial.printf("[%8lu ms] [ERR] Failed to write ff 04 00 to SYNC_RX (0003)\n", (unsigned long)millis());
        return false;
    }
    Serial.printf("[%8lu ms] [TX] Wrote ff 04 00 to 0003\n", (unsigned long)millis());

    g_hasPrevMask     = false;
    g_prevMask        = 0xFFFF;
    g_btnFramesTotal  = 0;
    g_btnDupIgnored   = 0;
    g_challengesSeen  = 0;
    g_stoppedSeen     = 0;
    g_logFramesSeen   = 0;
    g_lastKeepAliveMs = millis();
    g_state           = BridgeState::CONNECTED;
    updateLed(millis());

    Serial.printf("[%8lu ms] [READY] Handshake complete! (hs=%s ka=%s) LED=AMBER\n",
                  (unsigned long)millis(), hsModeName(g_hsMode), kaModeName(g_kaMode));
    return true;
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
    Serial.printf("[%8lu ms] [STATUS] state=%s target=%s mac=%s hs=%s ka=%s bat=%d%% mask=0x%04X dt_conn=%.1fs dt_btn=%.1fs btn=%lu dup=%lu chal=%lu stop=%lu logs=%lu\n",
                  (unsigned long)now,
                  stStr,
                  targetName(g_targetType),
                  (g_state == BridgeState::CONNECTED) ? g_targetAddr.toString().c_str() : "-",
                  hsModeName(g_hsMode),
                  kaModeName(g_kaMode),
                  (int)g_lastBattery,
                  g_prevMask,
                  dtConnSec(now),
                  dtBtnSec(now),
                  (unsigned long)g_btnFramesTotal,
                  (unsigned long)g_btnDupIgnored,
                  (unsigned long)g_challengesSeen,
                  (unsigned long)g_stoppedSeen,
                  (unsigned long)g_logFramesSeen);
}

void setup() {
    setLed(0, 0, 24);  // Dim blue: booting

    Serial.begin(115200);
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0 < 2500)) {
        delay(10);
    }
    delay(200);

    uint8_t baseMac[6] = {};
    esp_efuse_mac_get_default(baseMac);

    Serial.println();
    Serial.println("============================================================");
    Serial.println("  Milestone 2.5: 02_ble_click_handshake (Empirical Probing)");
    Serial.println("============================================================");
    Serial.printf("Chip: %s rev %d | CPU: %u MHz | Flash: %u MB | PSRAM: %u KB\n",
                  ESP.getChipModel(),
                  ESP.getChipRevision(),
                  ESP.getCpuFreqMHz(),
                  ESP.getFlashChipSize() / (1024 * 1024),
                  ESP.getPsramSize() / 1024);
    Serial.printf("Base MAC: %02x:%02x:%02x:%02x:%02x:%02x | LED: GPIO21 RGB\n",
                  baseMac[0], baseMac[1], baseMac[2], baseMac[3], baseMac[4], baseMac[5]);
    Serial.println("Cmds: l=Left(0B) r=Right(0A) 1=RideOn 2=RideOn+0203 k=cycle_KA(25s) f=ff0400 b=bat d=disc s=status");
    Serial.println("------------------------------------------------------------");

    g_rxQueue = xQueueCreate(32, sizeof(RxFrame));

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

    // Handle serial commands
    while (Serial.available() > 0) {
        int c = Serial.read();
        if (c == 'l' || c == 'L') {
            g_targetType = TYPE_CLICK_V2_LEFT;
            Serial.printf("[%8lu ms] [CMD] Target set to LEFT(0x0B)\n", (unsigned long)nowMs);
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            if (g_pClient && g_pClient->isConnected()) {
                cleanupAndScheduleReconnect("switched target to LEFT");
            } else {
                startScanning();
            }
        } else if (c == 'r' || c == 'R') {
            g_targetType = TYPE_CLICK_V2_RIGHT;
            Serial.printf("[%8lu ms] [CMD] Target set to RIGHT(0x0A)\n", (unsigned long)nowMs);
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            if (g_pClient && g_pClient->isConnected()) {
                cleanupAndScheduleReconnect("switched target to RIGHT");
            } else {
                startScanning();
            }
        } else if (c == '1') {
            g_hsMode = HandshakeMode::RIDEON_STD;
            Serial.printf("[%8lu ms] [CMD] Handshake mode = RIDEON_STD\n", (unsigned long)nowMs);
        } else if (c == '2') {
            g_hsMode = HandshakeMode::RIDEON_0203;
            Serial.printf("[%8lu ms] [CMD] Handshake mode = RIDEON_0203\n", (unsigned long)nowMs);
        } else if (c == 'k' || c == 'K') {
            uint8_t next = ((uint8_t)g_kaMode + 1) % 4;
            g_kaMode = (KeepAliveMode)next;
            g_lastKeepAliveMs = nowMs;
            Serial.printf("[%8lu ms] [CMD] Periodic KeepAlive (25s) = %s\n",
                          (unsigned long)nowMs, kaModeName(g_kaMode));
        } else if (c == 'f' || c == 'F') {
            runKeepAliveAction(KeepAliveMode::FF0400, "ONESHOT");
        } else if (c == 'b' || c == 'B') {
            runKeepAliveAction(KeepAliveMode::BATREAD, "ONESHOT");
        } else if (c == 'd' || c == 'D') {
            Serial.printf("[%8lu ms] [CMD] Force disconnect & rescan\n", (unsigned long)nowMs);
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            cleanupAndScheduleReconnect("user requested disconnect");
        } else if (c == 's' || c == 'S') {
            printStatusSummary();
        }
    }

    // Drain any queued BLE notifications
    drainQueue();

    // Handle state transitions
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
                cleanupAndScheduleReconnect("connect/handshake failed");
            }
        } else if (g_pScan && !g_pScan->isScanning()) {
            g_pScan->start(0, false);
        }
    } else if (g_state == BridgeState::CONNECTED) {
        if (g_disconnected || (g_pClient && !g_pClient->isConnected())) {
            char msg[64];
            snprintf(msg, sizeof(msg), "BLE disconnected (reason=%d)", g_disconnectReason);
            cleanupAndScheduleReconnect(msg);
        } else if (g_kaMode != KeepAliveMode::OFF && (nowMs - g_lastKeepAliveMs >= KEEPALIVE_INTERVAL_MS)) {
            g_lastKeepAliveMs = nowMs;
            runKeepAliveAction(g_kaMode, "KEEPALIVE");
        }
    } else if (g_state == BridgeState::RECONNECT_WAIT) {
        if ((int32_t)(nowMs - g_reconnectAtMs) >= 0) {
            startScanning();
        }
    }

    // Periodic heartbeat every 10s
    if (nowMs - g_lastHeartbeatMs >= 10000) {
        g_lastHeartbeatMs = nowMs;
        printStatusSummary();
    }

    delay(10);
}
