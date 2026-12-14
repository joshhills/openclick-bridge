/*
 * Milestone 1: 01_ble_sniffer
 * Target: Waveshare ESP32-S3-Zero (ESP32-S3, 4MB Flash, 2MB QSPI PSRAM, WS2812 on GPIO21)
 * Purpose: Continuously scan BLE advertisements for Zwift Click v2 pucks
 *          (Manufacturer ID 0x094A / Service 0xFC82 / Name containing "Zwift")
 *          and print raw MAC, address type, RSSI, name, service UUIDs, and
 *          manufacturer payload bytes for hardware-in-the-loop verification.
 */

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_mac.h>
#include <string>

static constexpr uint8_t  LED_PIN              = 21;
static constexpr uint16_t ZWIFT_MFR_ID         = 0x094A;
static constexpr uint8_t  TYPE_CLICK_V1        = 0x09;
static constexpr uint8_t  TYPE_CLICK_V2_RIGHT  = 0x0A;
static constexpr uint8_t  TYPE_CLICK_V2_LEFT   = 0x0B;

static const NimBLEUUID ZWIFT_SVC_FC82((uint16_t)0xFC82);

// LED pulse tracking
static volatile uint32_t g_ledPulseUntilMs = 0;
static volatile uint32_t g_totalAdvCount   = 0;
static volatile uint32_t g_zwiftAdvCount   = 0;
static bool              g_logAllDevices   = false;

// Simple dedupe cache so we print immediately on first sight or payload change,
// and at most once per 1000 ms for identical repeat advertisements from the same MAC.
struct SeenEntry {
    char     addr[18];
    uint8_t  lastMfr[32];
    uint8_t  lastMfrLen;
    uint32_t lastPrintMs;
    bool     used;
};

static constexpr size_t MAX_SEEN = 16;
static SeenEntry g_seen[MAX_SEEN] = {};

static void setLed(uint8_t r, uint8_t g, uint8_t b) {
    // Note: Blue (0,0,B) is identical in both RGB and GRB WS2812 color orders.
    rgbLedWrite(LED_PIN, r, g, b);
}

static const char* addrTypeStr(uint8_t type) {
    switch (type) {
        case BLE_ADDR_PUBLIC:    return "PUBLIC";
        case BLE_ADDR_RANDOM:    return "RANDOM";
        case BLE_ADDR_PUBLIC_ID: return "PUBLIC_ID";
        case BLE_ADDR_RANDOM_ID: return "RANDOM_ID";
        default:                 return "OTHER";
    }
}

static const char* zwiftTypeStr(uint8_t t) {
    switch (t) {
        case TYPE_CLICK_V1:       return "CLICK_V1(0x09)";
        case TYPE_CLICK_V2_RIGHT: return "CLICK_V2_RIGHT(0x0A)";
        case TYPE_CLICK_V2_LEFT:  return "CLICK_V2_LEFT(0x0B)";
        default:                  return "UNKNOWN";
    }
}

static void printHex(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) Serial.print(' ');
        if (data[i] < 0x10) Serial.print('0');
        Serial.print(data[i], HEX);
    }
}

static bool shouldPrint(const char* addrStr, const uint8_t* mfr, size_t mfrLen, uint32_t nowMs) {
    size_t clampLen = mfrLen < sizeof(g_seen[0].lastMfr) ? mfrLen : sizeof(g_seen[0].lastMfr);
    int freeIdx = -1;
    int oldestIdx = 0;
    uint32_t oldestMs = UINT32_MAX;

    for (size_t i = 0; i < MAX_SEEN; ++i) {
        if (g_seen[i].used) {
            if (strncmp(g_seen[i].addr, addrStr, sizeof(g_seen[i].addr)) == 0) {
                bool payloadChanged = (g_seen[i].lastMfrLen != clampLen) ||
                                      (clampLen > 0 && memcmp(g_seen[i].lastMfr, mfr, clampLen) != 0);
                if (payloadChanged || (nowMs - g_seen[i].lastPrintMs >= 1000)) {
                    g_seen[i].lastMfrLen = clampLen;
                    if (clampLen > 0) memcpy(g_seen[i].lastMfr, mfr, clampLen);
                    g_seen[i].lastPrintMs = nowMs;
                    return true;
                }
                return false;
            }
            if (g_seen[i].lastPrintMs < oldestMs) {
                oldestMs = g_seen[i].lastPrintMs;
                oldestIdx = (int)i;
            }
        } else if (freeIdx < 0) {
            freeIdx = (int)i;
        }
    }

    int slot = (freeIdx >= 0) ? freeIdx : oldestIdx;
    g_seen[slot].used = true;
    strncpy(g_seen[slot].addr, addrStr, sizeof(g_seen[slot].addr) - 1);
    g_seen[slot].addr[sizeof(g_seen[slot].addr) - 1] = '\0';
    g_seen[slot].lastMfrLen = clampLen;
    if (clampLen > 0) memcpy(g_seen[slot].lastMfr, mfr, clampLen);
    g_seen[slot].lastPrintMs = nowMs;
    return true;
}

static bool nameContainsZwift(const std::string& name) {
    if (name.empty()) return false;
    std::string lower = name;
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return lower.find("zwift") != std::string::npos;
}

class SnifferCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        g_totalAdvCount++;
        uint32_t nowMs = millis();

        bool hasZwiftMfr = false;
        std::string zwiftMfrRaw;
        uint8_t mfrCount = dev->getManufacturerDataCount();
        for (uint8_t i = 0; i < mfrCount; ++i) {
            std::string m = dev->getManufacturerData(i);
            if (m.size() >= 2) {
                uint16_t companyId = (uint8_t)m[0] | ((uint16_t)(uint8_t)m[1] << 8);
                if (companyId == ZWIFT_MFR_ID) {
                    hasZwiftMfr = true;
                    zwiftMfrRaw = m;
                    break;
                }
            }
        }

        std::string name = dev->haveName() ? dev->getName() : "";
        bool hasFc82     = dev->isAdvertisingService(ZWIFT_SVC_FC82);
        bool hasZwiftStr = nameContainsZwift(name);
        bool isZwift     = hasZwiftMfr || hasFc82 || hasZwiftStr;

        if (!isZwift && !g_logAllDevices) {
            return;
        }

        std::string addr = dev->getAddress().toString();
        const uint8_t* mfrPtr = reinterpret_cast<const uint8_t*>(zwiftMfrRaw.data());
        size_t mfrLen = zwiftMfrRaw.size();

        if (!shouldPrint(addr.c_str(), mfrPtr, mfrLen, nowMs)) {
            return;
        }

        if (isZwift) {
            g_zwiftAdvCount++;
            g_ledPulseUntilMs = nowMs + 150;
            Serial.printf("[%8lu ms] [ZWIFT] mac=%s (%s) rssi=%d conn=%d",
                          (unsigned long)nowMs,
                          addr.c_str(),
                          addrTypeStr(dev->getAddressType()),
                          dev->getRSSI(),
                          dev->isConnectable() ? 1 : 0);
        } else {
            Serial.printf("[%8lu ms] [OTHER] mac=%s (%s) rssi=%d conn=%d",
                          (unsigned long)nowMs,
                          addr.c_str(),
                          addrTypeStr(dev->getAddressType()),
                          dev->getRSSI(),
                          dev->isConnectable() ? 1 : 0);
        }

        if (!name.empty()) {
            Serial.printf(" name=\"%s\"", name.c_str());
        } else {
            Serial.print(" name=<none>");
        }

        uint8_t svcCount = dev->getServiceUUIDCount();
        if (svcCount > 0) {
            Serial.print(" svcs=[");
            for (uint8_t i = 0; i < svcCount; ++i) {
                if (i > 0) Serial.print(',');
                Serial.print(dev->getServiceUUID(i).toString().c_str());
            }
            Serial.print(']');
        }

        if (hasZwiftMfr) {
            Serial.print(" mfr_raw=[");
            printHex(mfrPtr, mfrLen);
            Serial.print(']');

            if (mfrLen >= 3) {
                const uint8_t* payload = mfrPtr + 2;
                size_t payloadLen = mfrLen - 2;
                Serial.printf(" type=%s", zwiftTypeStr(payload[0]));
                if (payloadLen >= 3) {
                    Serial.printf(" puck_id=%02X%02X", payload[1], payload[2]);
                }
                Serial.print(" payload=[");
                printHex(payload, payloadLen);
                Serial.print(']');
            }
        } else if (mfrCount > 0) {
            std::string m0 = dev->getManufacturerData(0);
            Serial.print(" mfr0=[");
            printHex(reinterpret_cast<const uint8_t*>(m0.data()), m0.size());
            Serial.print(']');
        }

        Serial.println();
    }

    void onScanEnd(const NimBLEScanResults& /*results*/, int reason) override {
        Serial.printf("[%8lu ms] [SCAN] ended (reason=%d), restarting...\n",
                      (unsigned long)millis(), reason);
    }
};

static SnifferCallbacks g_scanCallbacks;
static NimBLEScan*      g_pScan = nullptr;
static uint32_t         g_lastHeartbeatMs = 0;

void setup() {
    setLed(0, 0, 24);  // Dim blue: booting / BLE scanning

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
    Serial.println("  Milestone 1: 01_ble_sniffer (Zwift Click v2 Discovery)");
    Serial.println("============================================================");
    Serial.printf("Chip: %s rev %d | CPU: %u MHz | Flash: %u MB | PSRAM: %u KB\n",
                  ESP.getChipModel(),
                  ESP.getChipRevision(),
                  ESP.getCpuFreqMHz(),
                  ESP.getFlashChipSize() / (1024 * 1024),
                  ESP.getPsramSize() / 1024);
    Serial.printf("Base MAC: %02x:%02x:%02x:%02x:%02x:%02x\n",
                  baseMac[0], baseMac[1], baseMac[2], baseMac[3], baseMac[4], baseMac[5]);
    Serial.println("Filter: Manufacturer ID 0x094A (4A 09) OR Service 0xFC82 OR Name~'Zwift'");
    Serial.println("Commands over serial: 'a' = log ALL BLE devices, 'z' = Zwift-only");
    Serial.println("------------------------------------------------------------");

    NimBLEDevice::init("");
    NimBLEDevice::setPower(9);  // +9 dBm max TX power (NimBLE 2.x uses dBm)

    g_pScan = NimBLEDevice::getScan();
    g_pScan->setScanCallbacks(&g_scanCallbacks, true);  // wantDuplicates = true
    g_pScan->setActiveScan(true);                       // Request scan responses (names/UUIDs)
    g_pScan->setInterval(45);                           // ms
    g_pScan->setWindow(30);                             // ms
    g_pScan->setMaxResults(0);                          // Stream via callbacks, don't fill RAM

    bool started = g_pScan->start(0, false);            // 0 = scan indefinitely
    Serial.printf("[%8lu ms] [SCAN] NimBLE scan start=%s (LED=BLUE)\n",
                  (unsigned long)millis(), started ? "OK" : "FAILED");
}

void loop() {
    uint32_t nowMs = millis();

    // Keep LED pulsing cyan briefly on Zwift hit, otherwise steady dim blue
    if (nowMs < g_ledPulseUntilMs) {
        setLed(0, 48, 48);
    } else {
        setLed(0, 0, 24);
    }

    // Handle optional serial toggle commands
    while (Serial.available() > 0) {
        int c = Serial.read();
        if (c == 'a' || c == 'A') {
            g_logAllDevices = true;
            Serial.printf("[%8lu ms] [CMD] Mode = ALL BLE devices\n", (unsigned long)nowMs);
        } else if (c == 'z' || c == 'Z') {
            g_logAllDevices = false;
            Serial.printf("[%8lu ms] [CMD] Mode = ZWIFT ONLY\n", (unsigned long)nowMs);
        }
    }

    // Safety restart if scan ever stopped
    if (g_pScan && !g_pScan->isScanning()) {
        Serial.printf("[%8lu ms] [SCAN] Restarting scan...\n", (unsigned long)nowMs);
        g_pScan->start(0, false);
    }

    // Periodic heartbeat so we always know serial + BLE radio are alive
    if (nowMs - g_lastHeartbeatMs >= 5000) {
        g_lastHeartbeatMs = nowMs;
        Serial.printf("[%8lu ms] [HEARTBEAT] scanning=%d total_ble_adv=%lu zwift_hits=%lu\n",
                      (unsigned long)nowMs,
                      (g_pScan && g_pScan->isScanning()) ? 1 : 0,
                      (unsigned long)g_totalAdvCount,
                      (unsigned long)g_zwiftAdvCount);
    }

    delay(20);
}
