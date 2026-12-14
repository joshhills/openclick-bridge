/*
 * Milestone 6 (v1.2.0): OpenClick Bridge (Universal Dual-BLE + Zwift D-Lock + OBC + HID + OTA)
 * Target: Any ESP32-S3 board (>=4MB Flash, e.g. Waveshare ESP32-S3-Zero, DevKitC, XIAO)
 * Partition Scheme: No FS 4MB (2MB APP x2: app0 / app1 OTA)
 *
 * Independent open-source Universal OpenBikeControl & BLE HID Keyboard Bridge:
 *   - Two independent NimBLE 2.6.0 client slots (Slot 0 = Left 0x0B, Slot 1 = Right 0x0A)
 *     with per-puck bitmask ownership (0x0F0F Left, 0xF0F0 Right) when both connected.
 *   - Optional on-device Zwift D-Lock auto-unlock (NVS refresh token + Amazon Root CA 1 TLS).
 *   - Duty-cycled background scan (2.0 s burst every 8.0 s) when 1 of 2 slots is empty.
 *   - Universal Output Modes (NVS-persisted): OpenBikeControl (Wi-Fi), Bluetooth Keyboard
 *     (BLE HID via NimBLEHIDDevice), or Both simultaneously.
 *   - Board-agnostic WS2812 RGB status LED GPIO pin (-1 = disabled, or 0..48) and color order.
 *   - Smart Battery Auto-Sleep & 3.5-min Scan Cooldown (210 s), Wi-Fi NVS + OpenClick-Setup SoftAP,
 *     and Browser Wi-Fi OTA (POST /update & /api/ota).
 */

#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#include <HIDTypes.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string>

#include "secrets.h"
#include "protocol_helpers.h"
#include "zwift_dlock.h"

static constexpr const char* FW_VERSION = "v1.2.0";

// ---------------- Hardware & Protocol Constants ----------------
static constexpr uint16_t ZWIFT_MFR_ID        = 0x094A;
static constexpr uint8_t  TYPE_CLICK_V2_RIGHT = 0x0A;
static constexpr uint8_t  TYPE_CLICK_V2_LEFT  = 0x0B;

static constexpr uint16_t OBC_TCP_PORT        = 36867;
static constexpr uint16_t HTTP_PORT           = 80;
static constexpr size_t   MAX_OBC_CLIENTS     = 4;
static constexpr size_t   MAX_EVENT_LOG       = 25;

static constexpr uint32_t HANDSHAKE_TIMEOUT_MS      = 5000;
static constexpr uint32_t RECONNECT_DELAY_MS        = 1500;
static constexpr uint32_t AUTO_RESET_RECONNECT_MS   = 400UL;
static constexpr uint32_t FAST_RECONNECT_TIMEOUT_MS = 12000UL;
static constexpr uint32_t KEEPALIVE_INTERVAL_MS     = 25000;
static constexpr uint32_t LEFT_PERIODIC_RESET_MS    = 28000UL;   // Opt-in periodic 0x18 reset before ~35s mute
static constexpr uint32_t AUTO_RESET_MAX_IDLE_MS    = 600000UL;  // Do not auto-reset >10m idle w/o client
static constexpr uint32_t BG_SCAN_PERIOD_MS       = 8000;
static constexpr uint32_t BG_SCAN_BURST_MS        = 2000;
static constexpr uint32_t DEDUPE_WINDOW_MS        = 25;
static constexpr uint32_t SLEEP_COOLDOWN_MS     = 210000UL;  // 3.5 min so pucks enter deep sleep
static constexpr uint32_t RIDE_END_GRACE_MS     = 60000UL;   // 60 s after MyWhoosh disconnects
static constexpr uint32_t WIFI_RETRY_MS         = 10000;
static constexpr uint32_t WIFI_BOOT_TIMEOUT_MS  = 20000UL;   // 20 s STA wait before SoftAP fallback
static constexpr uint32_t WIFI_HARD_RESET_MS    = 60000UL;   // 60 s offline -> disconnect(true) + reconnect
static constexpr uint32_t WIFI_REBOOT_OFFLINE_MS= 300000UL;  // 5 min offline -> clean reboot
static constexpr uint32_t AP_IDLE_RETRY_MS      = 300000UL;  // 5 min idle SoftAP -> retry saved STA creds
static constexpr const char* SETUP_AP_SSID      = "OpenClick-Setup";
static constexpr uint16_t LEFT_PUCK_BITS        = 0x0F0F;
static constexpr uint16_t RIGHT_PUCK_BITS       = 0xF0F0;

static const NimBLEUUID SVC_DEVICE_INFO((uint16_t)0x180A);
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
static const uint8_t CMD_000800[3]           = {0x00, 0x08, 0x00};
static const uint8_t CMD_000810[3]           = {0x00, 0x08, 0x10};
static const uint8_t POST_HANDSHAKE_BYTES[3] = {0xFF, 0x04, 0x00};
static const uint8_t POD_RESET_BYTE[1]       = {0x18};

// OpenBikeControl binary IDs (per whoosh-connect/obc.py)
static constexpr uint8_t OBC_MSG_PING     = 0x00;
static constexpr uint8_t OBC_MSG_BUTTONS  = 0x01;
static constexpr uint8_t OBC_MSG_STATUS   = 0x02;
static constexpr uint8_t OBC_MSG_HAPTIC   = 0x03;
static constexpr uint8_t OBC_MSG_APP_INFO = 0x04;

static constexpr uint8_t OBC_NONE        = 0x00;
static constexpr uint8_t OBC_SHIFT_UP    = 0x01;
static constexpr uint8_t OBC_SHIFT_DOWN  = 0x02;
static constexpr uint8_t OBC_GEAR_SET    = 0x03;
static constexpr uint8_t OBC_UP          = 0x10;
static constexpr uint8_t OBC_DOWN        = 0x11;
static constexpr uint8_t OBC_LEFT        = 0x12;
static constexpr uint8_t OBC_RIGHT       = 0x13;
static constexpr uint8_t OBC_SELECT      = 0x14;
static constexpr uint8_t OBC_BACK        = 0x15;
static constexpr uint8_t OBC_MENU        = 0x16;
static constexpr uint8_t OBC_HOME        = 0x17;
static constexpr uint8_t OBC_STEER_LEFT  = 0x18;
static constexpr uint8_t OBC_STEER_RIGHT = 0x19;
static constexpr uint8_t OBC_CAMERA      = 0x40;
static constexpr uint8_t OBC_HUD         = 0x44;

enum class OutputMode : uint8_t {
    OBC_ONLY = 0,
    HID_ONLY = 1,
    BOTH     = 2
};

enum class TargetMode : uint8_t {
    DUAL       = 0,
    LEFT_ONLY  = 1,
    RIGHT_ONLY = 2
};

// Compact 1-byte BLE HID Action IDs (stored per-button in NVS "hidmap")
static constexpr uint8_t HID_ACT_NONE       = 0;
static constexpr uint8_t HID_ACT_PLUS       = 1;   // Shift + '=' (+)
static constexpr uint8_t HID_ACT_EQUAL      = 2;   // '='
static constexpr uint8_t HID_ACT_MINUS      = 3;   // '-'
static constexpr uint8_t HID_ACT_PERIOD     = 4;   // '.' (Rouvy Shift Up)
static constexpr uint8_t HID_ACT_COMMA      = 5;   // ',' (Rouvy Shift Down)
static constexpr uint8_t HID_ACT_I          = 6;   // 'I' (Intensity +)
static constexpr uint8_t HID_ACT_K          = 7;   // 'K' (Intensity -)
static constexpr uint8_t HID_ACT_UP         = 8;
static constexpr uint8_t HID_ACT_DOWN       = 9;
static constexpr uint8_t HID_ACT_LEFT       = 10;
static constexpr uint8_t HID_ACT_RIGHT      = 11;
static constexpr uint8_t HID_ACT_SPACE      = 12;
static constexpr uint8_t HID_ACT_ENTER      = 13;
static constexpr uint8_t HID_ACT_ESC        = 14;
static constexpr uint8_t HID_ACT_TAB        = 15;
static constexpr uint8_t HID_ACT_C          = 16;  // 'C' (Camera / Chat)
static constexpr uint8_t HID_ACT_M          = 17;  // 'M' (Map / Menu)
static constexpr uint8_t HID_ACT_H          = 18;  // 'H' (HUD)
static constexpr uint8_t HID_ACT_1          = 19;  // '1' (Cam 1)
static constexpr uint8_t HID_ACT_3          = 20;  // '3' (Cam 3)
static constexpr uint8_t HID_ACT_G          = 21;  // 'G' (Graph)
static constexpr uint8_t HID_ACT_F10        = 22;  // F10 (Screenshot)
static constexpr uint8_t HID_ACT_KP_PLUS    = 23;  // Keypad +
static constexpr uint8_t HID_ACT_KP_MINUS   = 24;  // Keypad -
static constexpr uint8_t HID_ACT_VOL_UP     = 25;  // Consumer Volume Up
static constexpr uint8_t HID_ACT_VOL_DOWN   = 26;  // Consumer Volume Down
static constexpr uint8_t HID_ACT_MUTE       = 27;  // Consumer Mute
static constexpr uint8_t HID_ACT_PLAY_PAUSE = 28;  // Consumer Play/Pause
static constexpr uint8_t HID_ACT_NEXT_TRACK = 29;  // Consumer Next Track
static constexpr uint8_t HID_ACT_PREV_TRACK = 30;  // Consumer Prev Track
static constexpr uint8_t HID_ACT_TV_MENU    = 31;  // Consumer Menu (Apple TV / iPad)
static constexpr uint8_t HID_ACT_MAX        = 31;

struct HidKeySpec {
    uint8_t     kind;  // 0=NONE, 1=Keyboard HID usage, 2=Consumer Control bitmask
    uint8_t     mod;   // Modifier bitmask (0x02 = Left Shift)
    uint8_t     code;  // USB HID usage ID or Consumer bitmask
    const char* name;
};

static const HidKeySpec HID_SPECS[HID_ACT_MAX + 1] = {
    {0, 0x00, 0x00, "NONE"},
    {1, 0x02, 0x2E, "+"},
    {1, 0x00, 0x2E, "="},
    {1, 0x00, 0x2D, "-"},
    {1, 0x00, 0x37, "."},
    {1, 0x00, 0x36, ","},
    {1, 0x00, 0x0C, "I"},
    {1, 0x00, 0x0E, "K"},
    {1, 0x00, 0x52, "UP"},
    {1, 0x00, 0x51, "DOWN"},
    {1, 0x00, 0x50, "LEFT"},
    {1, 0x00, 0x4F, "RIGHT"},
    {1, 0x00, 0x2C, "SPACE"},
    {1, 0x00, 0x28, "ENTER"},
    {1, 0x00, 0x29, "ESC"},
    {1, 0x00, 0x2B, "TAB"},
    {1, 0x00, 0x06, "C"},
    {1, 0x00, 0x10, "M"},
    {1, 0x00, 0x0B, "H"},
    {1, 0x00, 0x1E, "1"},
    {1, 0x00, 0x20, "3"},
    {1, 0x00, 0x0A, "G"},
    {1, 0x00, 0x43, "F10"},
    {1, 0x00, 0x57, "KP_+"},
    {1, 0x00, 0x56, "KP_-"},
    {2, 0x00, 0x01, "VOL_UP"},
    {2, 0x00, 0x02, "VOL_DOWN"},
    {2, 0x00, 0x04, "MUTE"},
    {2, 0x00, 0x08, "PLAY_PAUSE"},
    {2, 0x00, 0x10, "NEXT_TRACK"},
    {2, 0x00, 0x20, "PREV_TRACK"},
    {2, 0x00, 0x40, "TV_MENU"},
};

enum class BleState : uint8_t {
    SLOT_OFF = 0,
    SCANNING,
    CONNECTING,
    CONNECTED,
    RECONNECT_WAIT
};

struct RxFrame {
    uint32_t tsMs;
    uint8_t  slotIdx;
    uint8_t  charTag;
    uint16_t len;
    uint8_t  data[128];
};

struct PuckSlot {
    uint8_t                     slotIdx;
    uint8_t                     expectedType;
    const char*                 sideName;
    BleState                    state;
    NimBLEClient*               client;
    NimBLERemoteCharacteristic* chrSyncRx;
    NimBLERemoteCharacteristic* chrBat;

    volatile bool found;
    NimBLEAddress foundAddr;
    uint8_t       foundPuckId[2];
    int8_t        foundRssi;

    volatile bool rideOnAck;
    volatile bool disconnected;
    volatile int  disconnectReason;

    char     mac[18];
    char     puckId[8];
    char     serial[24];
    char     hwRev[16];
    char     fwRev[16];
    int16_t  battery;
    uint16_t prevMask;
    bool     hasPrevMask;
    uint32_t connectedAtMs;
    uint32_t lastBtnAtMs;
    uint32_t lastKeepAliveMs;
    uint32_t reconnectAtMs;
    uint32_t slotResumeAtMs;
    uint32_t keepAlivesSent;
    uint32_t challengesSeen;
    uint32_t stoppedSeen;
    uint32_t autoResetsSent;
    uint32_t lastResetSentMs;
    uint32_t fastReconnectUntilMs;
    bool     pendingAutoResetReconnect;
    uint32_t rxFrames;
    uint32_t btnFrames;
};

struct ObcClientSlot {
    WiFiClient sock;
    bool       active;
    uint8_t    rxBuf[256];
    size_t     rxLen;
    uint8_t    protoVer;
    char       appId[32];
    char       appVer[24];
    uint8_t    supportedCount;
    uint8_t    supportedTotal;
    uint8_t    supportedBtns[64];
    bool       hasAppInfo;
    uint32_t   pingsAnswered;
    uint32_t   connectedAtMs;
};

struct EventLogEntry {
    uint32_t seq;
    uint32_t tsMs;
    char     source[8];     // "BLE-L", "BLE-R", "WEB"
    char     puckBtn[16];
    char     obcAction[16];
    bool     pressed;
    uint8_t  btnBit;        // 0..15 or 0xFF if unmapped virtual action
};

// ---------------- Globals ----------------
static Preferences   g_prefs;
static WiFiServer    g_obcServer(OBC_TCP_PORT);
static WebServer     g_httpServer(HTTP_PORT);
static QueueHandle_t g_rxQueue = nullptr;
static portMUX_TYPE  g_mux     = portMUX_INITIALIZER_UNLOCKED;

static char          g_deviceId[32]        = "openclick-bridge";
static char          g_wifiSsid[64]        = "";
static char          g_wifiPass[64]        = "";
static bool          g_apModeActive        = false;
static uint32_t      g_apIdleSinceMs       = 0;
static bool          g_httpStarted         = false;
static bool          g_netServicesReady    = false;
static uint32_t      g_lastWifiCheckMs     = 0;
static uint32_t      g_wifiDownSinceMs     = 0;
static uint32_t      g_lastWifiHardResetMs = 0;

static OutputMode    g_outputMode        = OutputMode::OBC_ONLY;
static TargetMode    g_targetMode        = TargetMode::DUAL;
static bool          g_kaEnabled         = true;
static bool          g_leftAutoReset     = false;
static bool          g_ledEnabled        = true;
static int8_t        g_ledPin            = 21;  // -1 = disabled, 0..48 = GPIO
static uint8_t       g_ledOrder          = 0;   // 0=RGB,1=GRB,2=BGR,3=BRG,4=RBG,5=GBR
static uint8_t       g_idleSleepMin      = 10;
static bool          g_rideLinkedSleep   = true;
static char          g_ghRepo[64]        = "joshhills/openclick-bridge";
static uint8_t       g_btnMap[16]        = {};
static uint8_t       g_hidMap[16]        = {};

// BLE HID Peripheral state
static NimBLEServer*         g_hidServer     = nullptr;
static NimBLEHIDDevice*      g_hid           = nullptr;
static NimBLECharacteristic* g_hidInputKb    = nullptr;
static NimBLECharacteristic* g_hidInputMedia = nullptr;
static NimBLEAdvertising*    g_hidAdv        = nullptr;
static volatile uint8_t      g_hidConnCount  = 0;
static char                  g_hidPeerMac[18]= "-";
static uint32_t              g_hidPacketsSent= 0;
static uint8_t               g_lastKbReport[8] = {};
static uint8_t               g_lastMediaMask = 0;
static volatile uint32_t     g_hidPairPauseUntilMs = 0;
static volatile bool         g_hidStopScanReq      = false;
static volatile bool         g_hidLogConnect       = false;
static volatile bool         g_hidLogDisconnect    = false;
static volatile bool         g_hidLogAuth          = false;
static volatile int          g_hidLastDiscReason   = 0;
static volatile bool         g_hidAuthEncrypted    = false;

static PuckSlot      g_pucks[2]          = {};
static NimBLEScan*   g_pScan             = nullptr;
static bool          g_scanIsContinuous  = false;
static uint32_t      g_lastBgScanMs      = 0;
static const char*   g_scanModeLabel     = "OFF";

// Smart Sleep / Pause / Activity tracking
static bool          g_blePaused           = false;
static uint32_t      g_bleResumeAtMs       = 0;   // 0 = indefinite manual pause
static char          g_blePauseReason[48]  = "";
static uint32_t      g_lastActivityMs      = 0;
static uint32_t      g_lastAppDisconnectMs = 0;
static size_t        g_prevObcClientCount  = 0;

// OTA state
static volatile bool     g_otaInProgress       = false;
static bool              g_otaOk               = false;
static char              g_otaError[96]        = "";

// Per-button deduplication across both BLE slots
static bool          g_emittedPressed[16]  = {};
static uint32_t      g_lastEmitPressMs[16] = {};
static uint32_t      g_lastEmitRelMs[16]   = {};
static uint32_t      g_dedupedCount        = 0;

static uint32_t      g_ledPulseUntilMs   = 0;
static uint32_t      g_lastStatusLogMs   = 0;
static uint32_t      g_obcPacketsSent    = 0;

static ObcClientSlot g_obcClients[MAX_OBC_CLIENTS] = {};
static EventLogEntry g_events[MAX_EVENT_LOG]       = {};
static size_t        g_eventHead                   = 0;
static size_t        g_eventCount                  = 0;
static uint32_t      g_eventSeq                    = 0;

// ---------------- Lookup Tables & Helpers ----------------
static const uint8_t DEFAULT_BTN_MAP[16] = {
    OBC_STEER_LEFT,  // 0: LEFT
    OBC_UP,          // 1: UP
    OBC_STEER_RIGHT, // 2: RIGHT
    OBC_DOWN,        // 3: DOWN
    OBC_SELECT,      // 4: A
    OBC_BACK,        // 5: B
    OBC_CAMERA,      // 6: Y
    OBC_MENU,        // 7: Z
    OBC_SHIFT_DOWN,  // 8: SHIFT_L (-)
    OBC_NONE,        // 9: SHIFT_DN_L
    OBC_NONE,        // 10: POWERUP_L
    OBC_NONE,        // 11: ONOFF_L
    OBC_SHIFT_UP,    // 12: SHIFT_R (+)
    OBC_NONE,        // 13: SHIFT_DN_R
    OBC_NONE,        // 14: POWERUP_R
    OBC_NONE         // 15: ONOFF_R
};

static const uint8_t DEFAULT_HID_MAP[16] = {
    HID_ACT_LEFT,    // 0: LEFT
    HID_ACT_UP,      // 1: UP
    HID_ACT_RIGHT,   // 2: RIGHT
    HID_ACT_DOWN,    // 3: DOWN
    HID_ACT_ENTER,   // 4: A
    HID_ACT_ESC,     // 5: B
    HID_ACT_C,       // 6: Y
    HID_ACT_M,       // 7: Z
    HID_ACT_MINUS,   // 8: SHIFT_L (-)
    HID_ACT_NONE,    // 9: SHIFT_DN_L
    HID_ACT_NONE,    // 10: POWERUP_L
    HID_ACT_NONE,    // 11: ONOFF_L
    HID_ACT_PLUS,    // 12: SHIFT_R (+)
    HID_ACT_NONE,    // 13: SHIFT_DN_R
    HID_ACT_NONE,    // 14: POWERUP_R
    HID_ACT_NONE     // 15: ONOFF_R
};

static bool obcEnabled() { return g_outputMode == OutputMode::OBC_ONLY || g_outputMode == OutputMode::BOTH; }
static bool hidEnabled() { return g_outputMode == OutputMode::HID_ONLY || g_outputMode == OutputMode::BOTH; }

static const char* outputModeStr(OutputMode m) {
    switch (m) {
        case OutputMode::OBC_ONLY: return "OBC_ONLY";
        case OutputMode::HID_ONLY: return "HID_ONLY";
        case OutputMode::BOTH:     return "BOTH";
        default:                   return "OBC_ONLY";
    }
}

static bool isValidHidAction(uint8_t id) {
    return id <= HID_ACT_MAX;
}

static const char* hidActionName(uint8_t id) {
    return (id <= HID_ACT_MAX) ? HID_SPECS[id].name : "NONE";
}

static rgb_led_color_order_t ledColorOrderEnum(uint8_t idx) {
    switch (idx) {
        case 0:  return LED_COLOR_ORDER_RGB;
        case 1:  return LED_COLOR_ORDER_GRB;
        case 2:  return LED_COLOR_ORDER_BGR;
        case 3:  return LED_COLOR_ORDER_BRG;
        case 4:  return LED_COLOR_ORDER_RBG;
        case 5:  return LED_COLOR_ORDER_GBR;
        default: return LED_COLOR_ORDER_RGB;
    }
}

static const char* ledOrderName(uint8_t idx) {
    switch (idx) {
        case 0:  return "RGB";
        case 1:  return "GRB";
        case 2:  return "BGR";
        case 3:  return "BRG";
        case 4:  return "RBG";
        case 5:  return "GBR";
        default: return "RGB";
    }
}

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

static const char* obcActionName(uint8_t id) {
    switch (id) {
        case OBC_NONE:        return "NONE";
        case OBC_SHIFT_UP:    return "SHIFT_UP";
        case OBC_SHIFT_DOWN:  return "SHIFT_DOWN";
        case OBC_GEAR_SET:    return "GEAR_SET";
        case OBC_UP:          return "UP";
        case OBC_DOWN:        return "DOWN";
        case OBC_LEFT:        return "LEFT";
        case OBC_RIGHT:       return "RIGHT";
        case OBC_SELECT:      return "SELECT";
        case OBC_BACK:        return "BACK";
        case OBC_MENU:        return "MENU";
        case OBC_HOME:        return "HOME";
        case OBC_STEER_LEFT:  return "STEER_LEFT";
        case OBC_STEER_RIGHT: return "STEER_RIGHT";
        case OBC_CAMERA:      return "CAMERA";
        case OBC_HUD:         return "HUD";
        default:              return "UNKNOWN";
    }
}

static bool isValidObcAction(uint8_t id) {
    switch (id) {
        case OBC_NONE:
        case OBC_SHIFT_UP:
        case OBC_SHIFT_DOWN:
        case OBC_UP:
        case OBC_DOWN:
        case OBC_LEFT:
        case OBC_RIGHT:
        case OBC_SELECT:
        case OBC_BACK:
        case OBC_MENU:
        case OBC_HOME:
        case OBC_STEER_LEFT:
        case OBC_STEER_RIGHT:
        case OBC_CAMERA:
        case OBC_HUD:
            return true;
        default:
            return false;
    }
}

static const char* targetModeStr(TargetMode m) {
    switch (m) {
        case TargetMode::DUAL:       return "DUAL";
        case TargetMode::LEFT_ONLY:  return "LEFT_ONLY";
        case TargetMode::RIGHT_ONLY: return "RIGHT_ONLY";
        default:                     return "DUAL";
    }
}

static const char* bleStateStr(BleState s) {
    switch (s) {
        case BleState::SLOT_OFF:       return "DISABLED";
        case BleState::SCANNING:       return "SCANNING";
        case BleState::CONNECTING:     return "CONNECTING";
        case BleState::CONNECTED:      return "CONNECTED";
        case BleState::RECONNECT_WAIT: return "RECONNECT_WAIT";
        default:                       return "UNKNOWN";
    }
}

static bool slotEnabled(size_t idx) {
    if (idx == 0) return g_targetMode == TargetMode::DUAL || g_targetMode == TargetMode::LEFT_ONLY;
    if (idx == 1) return g_targetMode == TargetMode::DUAL || g_targetMode == TargetMode::RIGHT_ONLY;
    return false;
}

static size_t connectedPuckCount() {
    size_t n = 0;
    for (size_t i = 0; i < 2; ++i) {
        if (g_pucks[i].state == BleState::CONNECTED) n++;
    }
    return n;
}

static int16_t combinedBattery() {
    int16_t minBat = -1;
    for (size_t i = 0; i < 2; ++i) {
        if (g_pucks[i].state == BleState::CONNECTED && g_pucks[i].battery >= 0 && g_pucks[i].battery <= 100) {
            if (minBat < 0 || g_pucks[i].battery < minBat) {
                minBat = g_pucks[i].battery;
            }
        }
    }
    return minBat;
}

static bool anyLeftButtonHeld() {
    static const uint8_t leftBits[8] = {0, 1, 2, 3, 8, 9, 10, 11};
    for (uint8_t b : leftBits) {
        if (g_emittedPressed[b]) return true;
    }
    return false;
}

static size_t activeObcClientCount() {
    size_t n = 0;
    for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
        if (g_obcClients[i].active && g_obcClients[i].sock.connected()) n++;
    }
    return n;
}

static size_t activeOutputClientCount() {
    size_t n = 0;
    if (obcEnabled()) n += activeObcClientCount();
    if (hidEnabled()) n += (size_t)g_hidConnCount;
    return n;
}

static void pushEvent(const char* src, const char* puckBtn, const char* obcAct, bool pressed, uint8_t btnBit = 0xFF) {
    EventLogEntry& e = g_events[g_eventHead];
    e.seq     = ++g_eventSeq;
    e.tsMs    = millis();
    e.pressed = pressed;
    e.btnBit  = btnBit;
    strncpy(e.source, src, sizeof(e.source) - 1);
    e.source[sizeof(e.source) - 1] = '\0';
    strncpy(e.puckBtn, puckBtn, sizeof(e.puckBtn) - 1);
    e.puckBtn[sizeof(e.puckBtn) - 1] = '\0';
    strncpy(e.obcAction, obcAct, sizeof(e.obcAction) - 1);
    e.obcAction[sizeof(e.obcAction) - 1] = '\0';

    g_eventHead = (g_eventHead + 1) % MAX_EVENT_LOG;
    if (g_eventCount < MAX_EVENT_LOG) g_eventCount++;
}

static void jsonEscapeAppend(String& out, const char* s) {
    for (size_t i = 0; s[i] != '\0'; ++i) {
        char c = s[i];
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if ((uint8_t)c >= 0x20) {
            out += c;
        }
    }
}

// ---------------- WS2812 RGB LED (Configurable GPIO & Order) ----------------
static void setLed(uint8_t r, uint8_t g, uint8_t b) {
    if (g_ledPin < 0 || g_ledPin > 48) return;
    rgbLedWriteOrdered((uint8_t)g_ledPin, ledColorOrderEnum(g_ledOrder), r, g, b);
}

static void updateLed(uint32_t nowMs) {
    if (g_ledPin < 0 || g_ledPin > 48) return;
    if (!g_ledEnabled) {
        setLed(0, 0, 0);
        return;
    }
    if (g_otaInProgress) {
        bool on = ((nowMs / 150) % 2) == 0;
        setLed(on ? 32 : 0, 0, on ? 32 : 0);
        return;
    }
    if (nowMs < g_ledPulseUntilMs) {
        setLed(0, 48, 48);  // Cyan flash on output transmission
        return;
    }
    if (g_apModeActive) {
        bool on = ((nowMs / 500) % 2) == 0;
        setLed(on ? 24 : 0, 0, on ? 32 : 0);  // Slow magenta blink: OpenClick-Setup SoftAP
        return;
    }
    if (obcEnabled() && WiFi.status() != WL_CONNECTED) {
        bool on = ((nowMs / 400) % 2) == 0;
        setLed(on ? 20 : 0, on ? 20 : 0, on ? 20 : 0);
        return;
    }
    if (g_blePaused) {
        setLed(0, 0, 0);    // Dark while pucks are sleeping / BLE paused
        return;
    }
    if (g_pucks[0].state == BleState::CONNECTING || g_pucks[1].state == BleState::CONNECTING) {
        setLed(24, 0, 24);  // Purple: connecting / handshake
        return;
    }
    if (connectedPuckCount() > 0) {
        if (activeOutputClientCount() > 0) {
            setLed(0, 32, 0);   // Green: fully bridged (OBC or BLE HID host)
        } else {
            setLed(40, 20, 0);  // Amber: Click connected, waiting for app/host
        }
        return;
    }
    setLed(0, 0, 24);  // Blue: scanning BLE
}

// ---------------- NVS Config & Presets ----------------
static void resetDefaultMap() {
    memcpy(g_btnMap, DEFAULT_BTN_MAP, sizeof(g_btnMap));
    memcpy(g_hidMap, DEFAULT_HID_MAP, sizeof(g_hidMap));
}

static bool isValidRepoSlug(const String& s) {
    return s.length() < sizeof(g_ghRepo) && ocbIsValidRepoSlug(s.c_str());
}

static void applyPreset(const String& preset) {
    resetDefaultMap();
    if (preset == "swap_shift") {
        g_btnMap[12] = OBC_SHIFT_DOWN;
        g_btnMap[8]  = OBC_SHIFT_UP;
        g_hidMap[12] = HID_ACT_MINUS;
        g_hidMap[8]  = HID_ACT_PLUS;
    } else if (preset == "right_emergency") {
        g_btnMap[12] = OBC_SHIFT_UP;
        g_btnMap[6]  = OBC_SHIFT_UP;    // Y -> SHIFT_UP
        g_btnMap[5]  = OBC_SHIFT_DOWN;  // B -> SHIFT_DOWN
        g_btnMap[7]  = OBC_STEER_LEFT;  // Z -> STEER_LEFT
        g_btnMap[4]  = OBC_STEER_RIGHT; // A -> STEER_RIGHT
        g_hidMap[12] = HID_ACT_PLUS;
        g_hidMap[6]  = HID_ACT_PLUS;
        g_hidMap[5]  = HID_ACT_MINUS;
        g_hidMap[7]  = HID_ACT_LEFT;
        g_hidMap[4]  = HID_ACT_RIGHT;
    } else if (preset == "zwift_kb") {
        g_hidMap[12] = HID_ACT_PLUS;    // + -> Zwift gear up (+)
        g_hidMap[8]  = HID_ACT_MINUS;   // - -> Zwift gear down (-)
        g_hidMap[0]  = HID_ACT_LEFT;
        g_hidMap[1]  = HID_ACT_UP;
        g_hidMap[2]  = HID_ACT_RIGHT;
        g_hidMap[3]  = HID_ACT_DOWN;
        g_hidMap[4]  = HID_ACT_SPACE;   // A -> PowerUp / ActionBar
        g_hidMap[5]  = HID_ACT_ESC;     // B -> Menu / Back
        g_hidMap[6]  = HID_ACT_3;       // Y -> Camera 3
        g_hidMap[7]  = HID_ACT_ENTER;   // Z -> Select / U-turn prompt
    } else if (preset == "rouvy_kb") {
        g_hidMap[12] = HID_ACT_PERIOD;  // + -> '.' (Rouvy virtual shift up)
        g_hidMap[8]  = HID_ACT_COMMA;   // - -> ',' (Rouvy virtual shift down)
        g_hidMap[0]  = HID_ACT_LEFT;
        g_hidMap[1]  = HID_ACT_UP;
        g_hidMap[2]  = HID_ACT_RIGHT;
        g_hidMap[3]  = HID_ACT_DOWN;
        g_hidMap[4]  = HID_ACT_SPACE;   // A
        g_hidMap[5]  = HID_ACT_ESC;     // B
        g_hidMap[6]  = HID_ACT_C;       // Y -> Camera
        g_hidMap[7]  = HID_ACT_M;       // Z -> Map / Menu
    } else if (preset == "media") {
        g_hidMap[12] = HID_ACT_VOL_UP;
        g_hidMap[8]  = HID_ACT_VOL_DOWN;
        g_hidMap[1]  = HID_ACT_VOL_UP;
        g_hidMap[3]  = HID_ACT_VOL_DOWN;
        g_hidMap[0]  = HID_ACT_PREV_TRACK;
        g_hidMap[2]  = HID_ACT_NEXT_TRACK;
        g_hidMap[4]  = HID_ACT_PLAY_PAUSE;
        g_hidMap[5]  = HID_ACT_MUTE;
        g_hidMap[6]  = HID_ACT_SPACE;
        g_hidMap[7]  = HID_ACT_ESC;
    }
}

static bool isPlaceholderWifiSsid(const char* s) {
    return ocbIsPlaceholderWifiSsid(s);
}

static void saveWifiCredentials(const char* ssid, const char* pass) {
    strncpy(g_wifiSsid, ssid, sizeof(g_wifiSsid) - 1);
    g_wifiSsid[sizeof(g_wifiSsid) - 1] = '\0';
    strncpy(g_wifiPass, pass ? pass : "", sizeof(g_wifiPass) - 1);
    g_wifiPass[sizeof(g_wifiPass) - 1] = '\0';
    if (!g_prefs.begin("clickbridge", false)) return;
    g_prefs.putString("wifi_ssid", g_wifiSsid);
    g_prefs.putString("wifi_pass", g_wifiPass);
    g_prefs.end();
}

static void clearWifiCredentials() {
    g_wifiSsid[0] = '\0';
    g_wifiPass[0] = '\0';
    if (!g_prefs.begin("clickbridge", false)) return;
    g_prefs.remove("wifi_ssid");
    g_prefs.remove("wifi_pass");
    g_prefs.end();
}

static void loadConfig() {
    resetDefaultMap();
    if (!g_prefs.begin("clickbridge", false)) {
        if (!isPlaceholderWifiSsid(WIFI_SSID)) {
            strncpy(g_wifiSsid, WIFI_SSID, sizeof(g_wifiSsid) - 1);
            g_wifiSsid[sizeof(g_wifiSsid) - 1] = '\0';
            strncpy(g_wifiPass, WIFI_PASSWORD, sizeof(g_wifiPass) - 1);
            g_wifiPass[sizeof(g_wifiPass) - 1] = '\0';
        }
        return;
    }

    String savedSsid = g_prefs.getString("wifi_ssid", "");
    String savedPass = g_prefs.getString("wifi_pass", "");
    if (!isPlaceholderWifiSsid(savedSsid.c_str())) {
        strncpy(g_wifiSsid, savedSsid.c_str(), sizeof(g_wifiSsid) - 1);
        g_wifiSsid[sizeof(g_wifiSsid) - 1] = '\0';
        strncpy(g_wifiPass, savedPass.c_str(), sizeof(g_wifiPass) - 1);
        g_wifiPass[sizeof(g_wifiPass) - 1] = '\0';
        Serial.printf("[WIFI] Loaded Wi-Fi SSID from NVS: \"%s\"\n", g_wifiSsid);
    } else if (!isPlaceholderWifiSsid(WIFI_SSID)) {
        strncpy(g_wifiSsid, WIFI_SSID, sizeof(g_wifiSsid) - 1);
        g_wifiSsid[sizeof(g_wifiSsid) - 1] = '\0';
        strncpy(g_wifiPass, WIFI_PASSWORD, sizeof(g_wifiPass) - 1);
        g_wifiPass[sizeof(g_wifiPass) - 1] = '\0';
        g_prefs.putString("wifi_ssid", g_wifiSsid);
        g_prefs.putString("wifi_pass", g_wifiPass);
        Serial.printf("[WIFI] Seeded NVS credentials from secrets.h (SSID=\"%s\")\n", g_wifiSsid);
    } else {
        g_wifiSsid[0] = '\0';
        g_wifiPass[0] = '\0';
        Serial.println("[WIFI] No Wi-Fi credentials in NVS (secrets.h has placeholder)");
    }

    uint8_t om = g_prefs.getUChar("outmode", (uint8_t)OutputMode::OBC_ONLY);
    if (om <= (uint8_t)OutputMode::BOTH) {
        g_outputMode = (OutputMode)om;
    }
    uint8_t m = g_prefs.getUChar("mode", (uint8_t)TargetMode::DUAL);
    if (m <= (uint8_t)TargetMode::RIGHT_ONLY) {
        g_targetMode = (TargetMode)m;
    }
    g_kaEnabled       = g_prefs.getBool("ka", true);
    g_leftAutoReset   = g_prefs.getBool("leftrst", false);
    g_ledEnabled      = g_prefs.getBool("led", true);
    int8_t lp         = g_prefs.getChar("led_pin", 21);
    if (lp == -1 || (lp >= 0 && lp <= 48)) {
        g_ledPin = lp;
    }
    uint8_t lo        = g_prefs.getUChar("led_ord", 0);
    if (lo <= 5) {
        g_ledOrder = lo;
    }
    g_rideLinkedSleep = g_prefs.getBool("rideslp", true);
    uint8_t slp       = g_prefs.getUChar("idleslp", 10);
    if (slp == 0 || slp == 5 || slp == 10 || slp == 15 || slp == 30) {
        g_idleSleepMin = slp;
    }
    String repo = g_prefs.getString("ghrepo", "joshhills/openclick-bridge");
    if (isValidRepoSlug(repo)) {
        strncpy(g_ghRepo, repo.c_str(), sizeof(g_ghRepo) - 1);
        g_ghRepo[sizeof(g_ghRepo) - 1] = '\0';
    }

    uint8_t stored[16];
    if (g_prefs.getBytesLength("btnmap") == sizeof(stored)) {
        g_prefs.getBytes("btnmap", stored, sizeof(stored));
        for (size_t i = 0; i < 16; ++i) {
            if (isValidObcAction(stored[i])) {
                g_btnMap[i] = stored[i];
            }
        }
    }
    if (g_prefs.getBytesLength("hidmap") == sizeof(stored)) {
        g_prefs.getBytes("hidmap", stored, sizeof(stored));
        for (size_t i = 0; i < 16; ++i) {
            if (isValidHidAction(stored[i])) {
                g_hidMap[i] = stored[i];
            }
        }
    }
    g_prefs.end();
}

static void saveConfig() {
    if (!g_prefs.begin("clickbridge", false)) return;
    g_prefs.putUChar("outmode", (uint8_t)g_outputMode);
    g_prefs.putUChar("mode", (uint8_t)g_targetMode);
    g_prefs.putBool("ka", g_kaEnabled);
    g_prefs.putBool("leftrst", g_leftAutoReset);
    g_prefs.putBool("led", g_ledEnabled);
    g_prefs.putChar("led_pin", g_ledPin);
    g_prefs.putUChar("led_ord", g_ledOrder);
    g_prefs.putBool("rideslp", g_rideLinkedSleep);
    g_prefs.putUChar("idleslp", g_idleSleepMin);
    g_prefs.putString("ghrepo", g_ghRepo);
    g_prefs.putBytes("btnmap", g_btnMap, sizeof(g_btnMap));
    g_prefs.putBytes("hidmap", g_hidMap, sizeof(g_hidMap));
    g_prefs.end();
}

// ---------------- BLE HID Keyboard Profile ----------------
static const uint8_t HID_REPORT_MAP[] = {
    // Report ID 1: Standard Keyboard (8-byte boot/input report)
    USAGE_PAGE(1),      0x01,       // Generic Desktop Controls
    USAGE(1),           0x06,       // Keyboard
    COLLECTION(1),      0x01,       // Application
    REPORT_ID(1),       0x01,       //   Report ID (1)
    USAGE_PAGE(1),      0x07,       //   Keyboard/Keypad
    USAGE_MINIMUM(1),   0xE0,       //   Left Control
    USAGE_MAXIMUM(1),   0xE7,       //   Right GUI
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x01,
    REPORT_SIZE(1),     0x01,
    REPORT_COUNT(1),    0x08,
    HIDINPUT(1),        0x02,       //   Modifier byte
    REPORT_COUNT(1),    0x01,
    REPORT_SIZE(1),     0x08,
    HIDINPUT(1),        0x01,       //   Reserved byte
    REPORT_COUNT(1),    0x05,
    REPORT_SIZE(1),     0x01,
    USAGE_PAGE(1),      0x08,       //   LEDs
    USAGE_MINIMUM(1),   0x01,
    USAGE_MAXIMUM(1),   0x05,
    HIDOUTPUT(1),       0x02,       //   LED output report
    REPORT_COUNT(1),    0x01,
    REPORT_SIZE(1),     0x03,
    HIDOUTPUT(1),       0x01,       //   LED padding
    REPORT_COUNT(1),    0x06,
    REPORT_SIZE(1),     0x08,
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x65,
    USAGE_PAGE(1),      0x07,       //   Keyboard/Keypad
    USAGE_MINIMUM(1),   0x00,
    USAGE_MAXIMUM(1),   0x65,
    HIDINPUT(1),        0x00,       //   Keycodes (6 bytes)
    END_COLLECTION(0),

    // Report ID 2: Consumer Control (1-byte bitmask for media & TV menu)
    USAGE_PAGE(1),      0x0C,       // Consumer
    USAGE(1),           0x01,       // Consumer Control
    COLLECTION(1),      0x01,       // Application
    REPORT_ID(1),       0x02,       //   Report ID (2)
    LOGICAL_MINIMUM(1), 0x00,
    LOGICAL_MAXIMUM(1), 0x01,
    REPORT_SIZE(1),     0x01,
    REPORT_COUNT(1),    0x08,
    USAGE(1),           0xE9,       //   bit 0: Volume Up
    USAGE(1),           0xEA,       //   bit 1: Volume Down
    USAGE(1),           0xE2,       //   bit 2: Mute
    USAGE(1),           0xCD,       //   bit 3: Play/Pause
    USAGE(1),           0xB5,       //   bit 4: Next Track
    USAGE(1),           0xB6,       //   bit 5: Prev Track
    USAGE(1),           0x40,       //   bit 6: Menu
    USAGE(1),           0xB7,       //   bit 7: Stop
    HIDINPUT(1),        0x02,
    END_COLLECTION(0)
};

class HidServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
        g_hidConnCount = pServer ? pServer->getConnectedCount() : 1;
        strncpy(g_hidPeerMac, connInfo.getAddress().toString().c_str(), sizeof(g_hidPeerMac) - 1);
        g_hidPeerMac[sizeof(g_hidPeerMac) - 1] = '\0';
        uint32_t now = millis();
        g_lastActivityMs      = now;
        g_hidPairPauseUntilMs = now + 6000UL;
        g_hidStopScanReq      = true;
        g_hidLogConnect       = true;
    }
    void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& /*connInfo*/, int reason) override {
        g_hidConnCount = pServer ? pServer->getConnectedCount() : 0;
        if (g_hidConnCount == 0) {
            strcpy(g_hidPeerMac, "-");
        }
        g_hidPairPauseUntilMs = 0;
        g_hidLastDiscReason   = reason;
        g_hidLogDisconnect    = true;
    }
    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
        g_hidAuthEncrypted = connInfo.isEncrypted();
        if (g_hidAuthEncrypted) {
            g_hidPairPauseUntilMs = millis() + 1200UL;
        }
        g_hidLogAuth = true;
    }
};

static HidServerCallbacks g_hidServerCbs;

static void initBleHidKeyboard() {
    if (!hidEnabled()) return;

    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

    g_hidServer = NimBLEDevice::createServer();
    g_hidServer->setCallbacks(&g_hidServerCbs, false);
    g_hidServer->advertiseOnDisconnect(true);

    g_hid = new NimBLEHIDDevice(g_hidServer);
    g_hidInputKb    = g_hid->getInputReport(1);
    g_hidInputMedia = g_hid->getInputReport(2);
    g_hid->getOutputReport(1);

    g_hid->setManufacturer("OpenClick Bridge");
    g_hid->setPnp(0x02, 0xE502, 0xA111, 0x0110);
    g_hid->setHidInfo(0x00, 0x01);
    g_hid->setReportMap(const_cast<uint8_t*>(HID_REPORT_MAP), sizeof(HID_REPORT_MAP));
    g_hid->setBatteryLevel(100);

    g_hidServer->start();

    g_hidAdv = NimBLEDevice::getAdvertising();
    g_hidAdv->setAppearance(HID_KEYBOARD);
    g_hidAdv->addServiceUUID(g_hid->getHidService()->getUUID());
    g_hidAdv->setName("OpenClick Keyboard");
    g_hidAdv->enableScanResponse(true);
    g_hidAdv->start();

    Serial.printf("[%8lu ms] [HID] Advertising BLE keyboard \"OpenClick Keyboard\"\n", (unsigned long)millis());
}

static void sendHidReportFromState() {
    if (!hidEnabled() || !g_hidInputKb || !g_hidInputMedia) return;

    uint8_t kb[8]   = {};
    uint8_t media   = 0;
    size_t  keyIdx  = 2;

    for (uint8_t bit = 0; bit < 16; ++bit) {
        if (!g_emittedPressed[bit]) continue;
        uint8_t act = g_hidMap[bit];
        if (!isValidHidAction(act) || act == HID_ACT_NONE) continue;
        const HidKeySpec& sp = HID_SPECS[act];
        if (sp.kind == 1) {
            kb[0] |= sp.mod;
            bool dup = false;
            for (size_t k = 2; k < keyIdx; ++k) {
                if (kb[k] == sp.code) { dup = true; break; }
            }
            if (!dup && keyIdx < sizeof(kb)) {
                kb[keyIdx++] = sp.code;
            }
        } else if (sp.kind == 2) {
            media |= sp.code;
        }
    }

    if (g_hidConnCount == 0) {
        memcpy(g_lastKbReport, kb, sizeof(kb));
        g_lastMediaMask = media;
        return;
    }

    bool sent = false;
    if (memcmp(kb, g_lastKbReport, sizeof(kb)) != 0) {
        memcpy(g_lastKbReport, kb, sizeof(kb));
        g_hidInputKb->setValue(kb, sizeof(kb));
        g_hidInputKb->notify();
        sent = true;
    }
    if (media != g_lastMediaMask) {
        g_lastMediaMask = media;
        g_hidInputMedia->setValue(&media, 1);
        g_hidInputMedia->notify();
        sent = true;
    }
    if (sent) {
        g_hidPacketsSent++;
        g_ledPulseUntilMs = millis() + 100;
    }
}

static void sendHidSingleTap(uint8_t hidAct) {
    if (!hidEnabled() || g_hidConnCount == 0 || !isValidHidAction(hidAct) || hidAct == HID_ACT_NONE) return;
    const HidKeySpec& sp = HID_SPECS[hidAct];
    if (sp.kind == 1 && g_hidInputKb) {
        uint8_t kb[8] = {sp.mod, 0x00, sp.code, 0, 0, 0, 0, 0};
        g_hidInputKb->setValue(kb, sizeof(kb));
        g_hidInputKb->notify();
        delay(45);
        memset(kb, 0, sizeof(kb));
        g_hidInputKb->setValue(kb, sizeof(kb));
        g_hidInputKb->notify();
        g_hidPacketsSent += 2;
        g_ledPulseUntilMs = millis() + 100;
    } else if (sp.kind == 2 && g_hidInputMedia) {
        uint8_t m = sp.code;
        g_hidInputMedia->setValue(&m, 1);
        g_hidInputMedia->notify();
        delay(45);
        m = 0;
        g_hidInputMedia->setValue(&m, 1);
        g_hidInputMedia->notify();
        g_hidPacketsSent += 2;
        g_ledPulseUntilMs = millis() + 100;
    }
}

// ---------------- OpenBikeControl Protocol & TCP Server ----------------
static void buildStatusMsg(uint8_t out[3]) {
    int16_t bat = combinedBattery();
    out[0] = OBC_MSG_STATUS;
    out[1] = (bat >= 0 && bat <= 100) ? (uint8_t)bat : 0xFF;
    out[2] = (connectedPuckCount() > 0) ? 0x01 : 0x00;
}

static void sendStatusToSlot(ObcClientSlot& slot) {
    if (!slot.active || !slot.sock.connected()) return;
    uint8_t msg[3];
    buildStatusMsg(msg);
    slot.sock.write(msg, sizeof(msg));
}

static void broadcastObcStatus() {
    uint8_t msg[3];
    buildStatusMsg(msg);
    for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
        if (g_obcClients[i].active && g_obcClients[i].sock.connected()) {
            g_obcClients[i].sock.write(msg, sizeof(msg));
        }
    }
}

static void broadcastObcButtons(const uint8_t* pairs, size_t pairCount) {
    if (pairCount == 0) return;
    uint8_t pkt[1 + 32];
    if (pairCount > 16) pairCount = 16;
    pkt[0] = OBC_MSG_BUTTONS;
    memcpy(pkt + 1, pairs, pairCount * 2);
    size_t pktLen = 1 + pairCount * 2;

    size_t sentClients = 0;
    for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
        if (g_obcClients[i].active && g_obcClients[i].sock.connected()) {
            g_obcClients[i].sock.write(pkt, pktLen);
            sentClients++;
        }
    }
    if (sentClients > 0) {
        g_obcPacketsSent++;
    }
    g_ledPulseUntilMs = millis() + 100;
}

static int appInfoMsgLen(const uint8_t* buf, size_t len) {
    if (len < 3) return -1;
    size_t i = 3 + buf[2];
    if (i >= len) return -1;
    i += 1 + buf[i];
    if (i >= len) return -1;
    i += 1 + buf[i];
    return (i <= len) ? (int)i : -1;
}

static void processObcSlotRx(ObcClientSlot& slot) {
    while (slot.rxLen > 0) {
        uint8_t t = slot.rxBuf[0];
        if (t == OBC_MSG_PING) {
            slot.pingsAnswered++;
            sendStatusToSlot(slot);
            memmove(slot.rxBuf, slot.rxBuf + 1, slot.rxLen - 1);
            slot.rxLen -= 1;
        } else if (t == OBC_MSG_HAPTIC) {
            if (slot.rxLen < 4) break;
            memmove(slot.rxBuf, slot.rxBuf + 4, slot.rxLen - 4);
            slot.rxLen -= 4;
        } else if (t == OBC_MSG_APP_INFO) {
            int msgLen = appInfoMsgLen(slot.rxBuf, slot.rxLen);
            if (msgLen < 0) break;

            slot.protoVer = slot.rxBuf[1];
            uint8_t idLen = slot.rxBuf[2];
            size_t copyId = idLen < sizeof(slot.appId) - 1 ? idLen : sizeof(slot.appId) - 1;
            memcpy(slot.appId, slot.rxBuf + 3, copyId);
            slot.appId[copyId] = '\0';

            size_t j = 3 + idLen;
            uint8_t verLen = slot.rxBuf[j];
            size_t copyVer = verLen < sizeof(slot.appVer) - 1 ? verLen : sizeof(slot.appVer) - 1;
            memcpy(slot.appVer, slot.rxBuf + j + 1, copyVer);
            slot.appVer[copyVer] = '\0';

            j += 1 + verLen;
            uint8_t cnt = slot.rxBuf[j];
            slot.supportedTotal = cnt;
            slot.supportedCount = cnt < sizeof(slot.supportedBtns) ? cnt : sizeof(slot.supportedBtns);
            if (slot.supportedCount > 0) {
                memcpy(slot.supportedBtns, slot.rxBuf + j + 1, slot.supportedCount);
            }
            slot.hasAppInfo = true;

            Serial.printf("[%8lu ms] [OBC] AppInfo: id=\"%s\" ver=\"%s\" supported=%u\n",
                          (unsigned long)millis(), slot.appId, slot.appVer, (unsigned)cnt);

            sendStatusToSlot(slot);

            memmove(slot.rxBuf, slot.rxBuf + msgLen, slot.rxLen - msgLen);
            slot.rxLen -= msgLen;
        } else {
            Serial.printf("[%8lu ms] [OBC] Unknown msg type 0x%02X, dropping %u B\n",
                          (unsigned long)millis(), t, (unsigned)slot.rxLen);
            slot.rxLen = 0;
        }
    }
}

static void pollObcServer() {
    if (!g_netServicesReady) return;

    while (g_obcServer.hasClient()) {
        WiFiClient incoming = g_obcServer.accept();
        if (!incoming) break;

        int freeSlot = -1;
        for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
            if (!g_obcClients[i].active || !g_obcClients[i].sock.connected()) {
                if (g_obcClients[i].active) {
                    g_obcClients[i].sock.stop();
                    g_obcClients[i].active = false;
                }
                freeSlot = (int)i;
                break;
            }
        }

        if (freeSlot < 0) {
            incoming.stop();
        } else {
            ObcClientSlot& s = g_obcClients[freeSlot];
            s.sock           = incoming;
            s.sock.setNoDelay(true);
            s.active         = true;
            s.rxLen          = 0;
            s.protoVer       = 0;
            s.hasAppInfo     = false;
            s.pingsAnswered  = 0;
            s.supportedCount = 0;
            s.supportedTotal = 0;
            s.connectedAtMs  = millis();
            strcpy(s.appId, "pending");
            strcpy(s.appVer, "-");

            Serial.printf("[%8lu ms] [OBC] Client connected from %s (slot %d)\n",
                          (unsigned long)millis(), s.sock.remoteIP().toString().c_str(), freeSlot);
            sendStatusToSlot(s);
        }
    }

    for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
        ObcClientSlot& s = g_obcClients[i];
        if (!s.active) continue;

        if (!s.sock.connected()) {
            Serial.printf("[%8lu ms] [OBC] Client disconnected (slot %u, app=%s, pings=%lu)\n",
                          (unsigned long)millis(), (unsigned)i, s.appId, (unsigned long)s.pingsAnswered);
            s.sock.stop();
            s.active = false;
            continue;
        }

        while (s.sock.available() > 0 && s.rxLen < sizeof(s.rxBuf)) {
            int n = s.sock.read(s.rxBuf + s.rxLen, sizeof(s.rxBuf) - s.rxLen);
            if (n <= 0) break;
            s.rxLen += (size_t)n;
        }
        if (s.rxLen > 0) {
            processObcSlotRx(s);
        }
    }
}

// ---------------- BLE Callbacks, Deduplication & Dual-Slot Link ----------------
class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        if (g_otaInProgress || g_blePaused) return;

        uint8_t mfrCount = dev->getManufacturerDataCount();
        for (uint8_t i = 0; i < mfrCount; ++i) {
            std::string m = dev->getManufacturerData(i);
            if (m.size() >= 5) {
                uint16_t companyId = (uint8_t)m[0] | ((uint16_t)(uint8_t)m[1] << 8);
                uint8_t  puckType  = (uint8_t)m[2];
                if (companyId != ZWIFT_MFR_ID) continue;

                int targetSlot = -1;
                if (puckType == TYPE_CLICK_V2_LEFT) targetSlot = 0;
                else if (puckType == TYPE_CLICK_V2_RIGHT) targetSlot = 1;
                if (targetSlot < 0 || !slotEnabled((size_t)targetSlot)) continue;

                bool triggered = false;
                portENTER_CRITICAL(&g_mux);
                PuckSlot& slot = g_pucks[targetSlot];
                if (slot.state == BleState::SCANNING && !slot.found && slot.slotResumeAtMs == 0) {
                    slot.foundAddr      = dev->getAddress();
                    slot.foundPuckId[0] = (uint8_t)m[3];
                    slot.foundPuckId[1] = (uint8_t)m[4];
                    slot.foundRssi      = dev->getRSSI();
                    slot.found          = true;
                    triggered           = true;
                }
                portEXIT_CRITICAL(&g_mux);

                if (triggered) {
                    NimBLEDevice::getScan()->stop();
                    return;
                }
            }
        }
    }
};

class PuckClientCallbacks : public NimBLEClientCallbacks {
public:
    explicit PuckClientCallbacks(uint8_t slotIdx) : m_slotIdx(slotIdx) {}
    void onDisconnect(NimBLEClient* /*pClient*/, int reason) override {
        g_pucks[m_slotIdx].disconnectReason = reason;
        g_pucks[m_slotIdx].disconnected     = true;
    }
private:
    uint8_t m_slotIdx;
};

static ScanCallbacks       g_scanCallbacks;
static PuckClientCallbacks g_clientCbs[2] = {PuckClientCallbacks(0), PuckClientCallbacks(1)};

static void enqueueNotify(uint8_t slotIdx, uint8_t charTag, const uint8_t* pData, size_t length) {
    if (length >= 6 && memcmp(pData, RIDE_ON_BYTES, 6) == 0) {
        g_pucks[slotIdx].rideOnAck = true;
    }
    if (!g_rxQueue) return;

    RxFrame frame;
    frame.tsMs    = millis();
    frame.slotIdx = slotIdx;
    frame.charTag = charTag;
    frame.len     = (uint16_t)(length < sizeof(frame.data) ? length : sizeof(frame.data));
    if (frame.len > 0) memcpy(frame.data, pData, frame.len);
    xQueueSend(g_rxQueue, &frame, 0);
}

static void onAsyncSlot0(NimBLERemoteCharacteristic* /*c*/, uint8_t* d, size_t l, bool /*n*/) { enqueueNotify(0, 2, d, l); }
static void onSyncTxSlot0(NimBLERemoteCharacteristic* /*c*/, uint8_t* d, size_t l, bool /*n*/) { enqueueNotify(0, 4, d, l); }
static void onAsyncSlot1(NimBLERemoteCharacteristic* /*c*/, uint8_t* d, size_t l, bool /*n*/) { enqueueNotify(1, 2, d, l); }
static void onSyncTxSlot1(NimBLERemoteCharacteristic* /*c*/, uint8_t* d, size_t l, bool /*n*/) { enqueueNotify(1, 4, d, l); }

static bool decodeVarint(const uint8_t* buf, size_t len, size_t offset, uint64_t* outVal) {
    return ocbDecodeVarint(buf, len, offset, outVal);
}

static bool otherSlotHoldsBit(uint8_t srcSlot, uint8_t bit) {
    size_t other = (srcSlot == 0) ? 1 : 0;
    if (g_pucks[other].state != BleState::CONNECTED || !g_pucks[other].hasPrevMask) return false;
    return ((g_pucks[other].prevMask >> bit) & 1U) == 0;
}

static bool emitButtonEdge(uint8_t slotIdx, uint8_t bit, bool pressed, uint32_t nowMs,
                           uint8_t* pairs, size_t* pairCount) {
    if (g_emittedPressed[bit] == pressed) {
        g_dedupedCount++;
        return false;
    }
    uint32_t lastTs = pressed ? g_lastEmitPressMs[bit] : g_lastEmitRelMs[bit];
    if (lastTs != 0 && (nowMs - lastTs < DEDUPE_WINDOW_MS)) {
        g_dedupedCount++;
        return false;
    }

    g_emittedPressed[bit] = pressed;
    if (pressed) g_lastEmitPressMs[bit] = nowMs;
    else         g_lastEmitRelMs[bit]   = nowMs;
    g_lastActivityMs = nowMs;

    uint8_t obcId = g_btnMap[bit];
    uint8_t hidId = g_hidMap[bit];
    const char* srcTag = (slotIdx == 0) ? "BLE-L" : "BLE-R";
    const char* actStr = (g_outputMode == OutputMode::HID_ONLY)
                             ? hidActionName(hidId)
                             : ((obcEnabled() && obcId != OBC_NONE) ? obcActionName(obcId) : hidActionName(hidId));

    Serial.printf("[%8lu ms] [%s] %-7s %-10s -> OBC:%s HID:%s\n",
                  (unsigned long)nowMs, srcTag,
                  pressed ? "PRESS" : "RELEASE",
                  buttonName(bit), obcActionName(obcId), hidActionName(hidId));

    pushEvent(srcTag, buttonName(bit), actStr, pressed, bit);
    if (obcEnabled() && obcId != OBC_NONE && *pairCount < 16) {
        pairs[(*pairCount) * 2]     = obcId;
        pairs[(*pairCount) * 2 + 1] = pressed ? 0x01 : 0x00;
        (*pairCount)++;
    }
    return true;
}

static void releaseSlotHeldButtons(PuckSlot& p) {
    if (!p.hasPrevMask || p.prevMask == 0xFFFF) return;
    uint8_t pairs[32];
    size_t pairCount = 0;
    bool anyEdge = false;
    uint32_t nowMs = millis();

    for (uint8_t bit = 0; bit < 16; ++bit) {
        if (((p.prevMask >> bit) & 1U) == 0 && !otherSlotHoldsBit(p.slotIdx, bit)) {
            if (emitButtonEdge(p.slotIdx, bit, false, nowMs, pairs, &pairCount)) {
                anyEdge = true;
            }
        }
    }
    if (pairCount > 0 && obcEnabled()) {
        broadcastObcButtons(pairs, pairCount);
    }
    if (anyEdge && hidEnabled()) {
        sendHidReportFromState();
    }
    p.prevMask = 0xFFFF;
}

static void handleBleFrame(const RxFrame& f) {
    if (f.slotIdx >= 2 || f.len == 0) return;
    PuckSlot& p = g_pucks[f.slotIdx];
    const uint8_t* d = f.data;
    size_t len = f.len;
    p.rxFrames++;

    if (len >= 6 && memcmp(d, RIDE_ON_BYTES, 6) == 0) {
        return;
    }

    if (len >= 3 && d[0] == 0x23 && d[1] == 0x08) {
        p.btnFrames++;
        uint64_t val = 0;
        if (!decodeVarint(d, len, 2, &val)) return;
        uint16_t mask = (uint16_t)(val & 0xFFFF);

        if (!p.hasPrevMask) {
            p.hasPrevMask = true;
            p.prevMask = 0xFFFF;
            if (mask == 0xFFFF) return;
        }
        if (mask == p.prevMask) return;

        p.lastBtnAtMs = f.tsMs;
        uint16_t changed = mask ^ p.prevMask;
        bool bothConnected = (g_pucks[0].state == BleState::CONNECTED && g_pucks[1].state == BleState::CONNECTED);
        uint16_t allowedBits = ocbAllowedMaskForSlot(p.slotIdx, bothConnected);

        uint8_t pairs[32];
        size_t pairCount = 0;
        bool anyEdge = false;

        for (uint8_t bit = 0; bit < 16; ++bit) {
            if (changed & (1U << bit)) {
                if (!(allowedBits & (1U << bit))) {
                    g_dedupedCount++;
                    continue;
                }
                bool pressed = ((mask >> bit) & 1U) == 0;
                if (emitButtonEdge(p.slotIdx, bit, pressed, f.tsMs, pairs, &pairCount)) {
                    anyEdge = true;
                }
            }
        }
        p.prevMask = mask;
        if (pairCount > 0 && obcEnabled()) {
            broadcastObcButtons(pairs, pairCount);
        }
        if (anyEdge && hidEnabled()) {
            sendHidReportFromState();
        }
        return;
    }

    if (len >= 3 && d[0] == 0x19 && d[1] == 0x10) {
        uint64_t val = 0;
        if (decodeVarint(d, len, 2, &val)) {
            int16_t pct = (int16_t)val;
            if (pct != p.battery) {
                p.battery = pct;
                Serial.printf("[%8lu ms] [BAT-%s] %d%%\n", (unsigned long)f.tsMs, p.sideName, (int)pct);
                if (obcEnabled()) broadcastObcStatus();
                if (hidEnabled() && g_hid) {
                    int16_t cb = combinedBattery();
                    if (cb >= 0 && cb <= 100) g_hid->setBatteryLevel((uint8_t)cb, g_hidConnCount > 0);
                }
            }
        }
        return;
    }

    if (d[0] == 0xFF && len >= 2) {
        if (d[1] == 0x03) {
            p.challengesSeen++;
            if (p.slotIdx == 0 && len >= 4 && zwiftReady() && WiFi.status() == WL_CONNECTED) {
                zwiftQueueChallenge(d + 3, len - 3);
                Serial.printf("[%8lu ms] [BLE-%s] [CHALLENGE] ch=%u len=%u -> queued for Zwift D-Lock\n",
                              (unsigned long)f.tsMs, p.sideName, (unsigned)f.charTag, (unsigned)len);
            } else {
                Serial.printf("[%8lu ms] [BLE-%s] [CHALLENGE] ch=%u len=%u (ignored)\n",
                              (unsigned long)f.tsMs, p.sideName, (unsigned)f.charTag, (unsigned)len);
            }
            return;
        }
        if (len == 5 && d[1] == 0x05 && d[2] == 0x00 && d[3] == 0xEA && d[4] == 0x05) {
            p.stoppedSeen++;
            Serial.printf("[%8lu ms] [BLE-%s] [STOPPED] idle window closed (ff 05 00 ea 05)\n",
                          (unsigned long)f.tsMs, p.sideName);
            return;
        }
        Serial.printf("[%8lu ms] [BLE-%s] [VENDOR] ch=%u len=%u hex=[",
                      (unsigned long)f.tsMs, p.sideName, (unsigned)f.charTag, (unsigned)len);
        size_t nPrint = len < 12 ? len : 12;
        for (size_t i = 0; i < nPrint; ++i) {
            Serial.printf("%s%02X", i ? " " : "", d[i]);
        }
        Serial.println(len > 12 ? " ...]" : "]");
        return;
    }

    if (d[0] == 0x2A) {
        return;
    }

    Serial.printf("[%8lu ms] [BLE-%s] [RAW] ch=%u len=%u hex=[",
                  (unsigned long)f.tsMs, p.sideName, (unsigned)f.charTag, (unsigned)len);
    size_t nPrint = len < 16 ? len : 16;
    for (size_t i = 0; i < nPrint; ++i) {
        Serial.printf("%s%02X", i ? " " : "", d[i]);
    }
    Serial.println(len > 16 ? " ...]" : "]");
}

static void drainBleQueue() {
    RxFrame f;
    while (g_rxQueue && xQueueReceive(g_rxQueue, &f, 0) == pdTRUE) {
        handleBleFrame(f);
    }
}

static void readStringChar(NimBLERemoteService* svc, const NimBLEUUID& uuid, char* out, size_t outSz) {
    NimBLERemoteCharacteristic* chr = svc->getCharacteristic(uuid);
    if (!chr || !chr->canRead()) return;
    NimBLEAttValue val = chr->readValue();
    if (val.size() > 0) {
        size_t n = val.size() < outSz - 1 ? val.size() : outSz - 1;
        memcpy(out, val.data(), n);
        out[n] = '\0';
    }
}

static void resetSlotFields(PuckSlot& p, BleState newState, bool preserveIdentity = false) {
    p.state         = newState;
    p.found         = false;
    p.rideOnAck     = false;
    p.disconnected  = false;
    p.hasPrevMask   = false;
    p.prevMask      = 0xFFFF;
    p.connectedAtMs = 0;
    p.lastBtnAtMs   = 0;
    p.rxFrames      = 0;
    p.btnFrames     = 0;
    if (!preserveIdentity) {
        p.battery = -1;
        strcpy(p.mac, "-");
        strcpy(p.puckId, "-");
        strcpy(p.serial, "-");
        strcpy(p.hwRev, "-");
        strcpy(p.fwRev, "-");
    }
}

static void cleanupSlot(PuckSlot& p, const char* reasonMsg, bool disableAfter) {
    releaseSlotHeldButtons(p);

    // Clear remote characteristic pointers BEFORE disconnecting
    p.chrSyncRx = nullptr;
    p.chrBat    = nullptr;

    if (p.client && p.client->isConnected()) {
        p.client->disconnect();
    }
    drainBleQueue();

    bool fastMode = (!disableAfter && p.pendingAutoResetReconnect);
    BleState nextState = disableAfter ? BleState::SLOT_OFF : BleState::RECONNECT_WAIT;
    resetSlotFields(p, nextState, fastMode);
    if (disableAfter) {
        p.pendingAutoResetReconnect = false;
        p.lastResetSentMs           = 0;
        p.fastReconnectUntilMs      = 0;
    } else if (fastMode) {
        p.reconnectAtMs = millis() + AUTO_RESET_RECONNECT_MS;
        g_lastBgScanMs  = 0;
    } else {
        p.reconnectAtMs = millis() + RECONNECT_DELAY_MS;
    }

    if (obcEnabled()) broadcastObcStatus();
    Serial.printf("[%8lu ms] [BLE-%s] %s -> %s\n",
                  (unsigned long)millis(), p.sideName, reasonMsg, bleStateStr(nextState));
}

static void enterBleSleep(const char* reason, bool permanentPause) {
    if (g_pScan && g_pScan->isScanning()) {
        g_pScan->stop();
    }
    g_scanIsContinuous = false;

    for (size_t i = 0; i < 2; ++i) {
        g_pucks[i].pendingAutoResetReconnect = false;
        g_pucks[i].lastResetSentMs           = 0;
        g_pucks[i].fastReconnectUntilMs      = 0;
        if (slotEnabled(i) && g_pucks[i].state != BleState::SLOT_OFF) {
            cleanupSlot(g_pucks[i], reason, false);
            g_pucks[i].state = BleState::SCANNING;
        }
    }

    g_blePaused     = true;
    g_bleResumeAtMs = permanentPause ? 0 : (millis() + SLEEP_COOLDOWN_MS);
    g_scanModeLabel = permanentPause ? "PAUSED" : "SLEEP_COOLDOWN";
    strncpy(g_blePauseReason, reason, sizeof(g_blePauseReason) - 1);
    g_blePauseReason[sizeof(g_blePauseReason) - 1] = '\0';

    Serial.printf("[%8lu ms] [SLEEP] BLE %s (%s)\n",
                  (unsigned long)millis(),
                  permanentPause ? "paused indefinitely" : "sleeping pucks for 210s",
                  g_blePauseReason);
    updateLed(millis());
}

static void resumeBleFromSleep(const char* reason) {
    g_blePaused           = false;
    g_bleResumeAtMs       = 0;
    g_blePauseReason[0]   = '\0';
    g_lastActivityMs      = millis();
    g_lastAppDisconnectMs = 0;

    for (size_t i = 0; i < 2; ++i) {
        g_pucks[i].slotResumeAtMs = 0;
        if (slotEnabled(i) && g_pucks[i].state != BleState::CONNECTED) {
            resetSlotFields(g_pucks[i], BleState::SCANNING);
        }
    }
    Serial.printf("[%8lu ms] [SLEEP] Resuming BLE scan (%s)\n", (unsigned long)millis(), reason);
    updateLed(millis());
}

static void applyTargetModeToSlots() {
    if (g_pScan && g_pScan->isScanning()) {
        g_pScan->stop();
    }
    for (size_t i = 0; i < 2; ++i) {
        PuckSlot& p = g_pucks[i];
        bool en = slotEnabled(i);
        if (!en && p.state != BleState::SLOT_OFF) {
            cleanupSlot(p, "slot disabled by mode change", true);
        } else if (en && p.state == BleState::SLOT_OFF) {
            p.slotResumeAtMs = 0;
            resetSlotFields(p, BleState::SCANNING);
        }
    }
}

static bool connectAndHandshakeSlot(PuckSlot& p) {
    if (g_pScan && g_pScan->isScanning()) {
        g_pScan->stop();
        delay(20);
    }
    if (hidEnabled() && g_hidAdv && g_hidAdv->isAdvertising()) {
        g_hidAdv->stop();
        delay(10);
    }
    struct HidAdvGuard {
        ~HidAdvGuard() {
            if (hidEnabled() && g_hidAdv && g_hidConnCount == 0 && !g_otaInProgress) {
                g_hidAdv->start();
            }
        }
    } hidAdvGuard;

    g_scanIsContinuous = false;
    g_scanModeLabel    = "OFF";

    NimBLEAddress addr;
    uint8_t pId[2];
    int8_t rssi;
    portENTER_CRITICAL(&g_mux);
    addr   = p.foundAddr;
    pId[0] = p.foundPuckId[0];
    pId[1] = p.foundPuckId[1];
    rssi   = p.foundRssi;
    p.found = false;
    portEXIT_CRITICAL(&g_mux);

    p.state = BleState::CONNECTING;
    updateLed(millis());

    Serial.printf("[%8lu ms] [BLE-%s] Connecting (%02X%02X) mac=%s rssi=%d\n",
                  (unsigned long)millis(), p.sideName, pId[0], pId[1], addr.toString().c_str(), rssi);

    bool fastReconn = (p.pendingAutoResetReconnect && p.client != nullptr && p.serial[0] != '-');

    if (!p.client) {
        p.client = NimBLEDevice::createClient();
        p.client->setClientCallbacks(&g_clientCbs[p.slotIdx], false);
        p.client->setConnectTimeout(5000);
    }

    p.chrSyncRx    = nullptr;
    p.chrBat       = nullptr;
    p.disconnected = false;
    p.rideOnAck    = false;

    if (!p.client->connect(addr, !fastReconn, false, true)) {
        Serial.printf("[%8lu ms] [BLE-%s] connect() failed (fast=%d)\n",
                      (unsigned long)millis(), p.sideName, fastReconn ? 1 : 0);
        p.pendingAutoResetReconnect = false;
        p.fastReconnectUntilMs      = 0;
        return false;
    }

    strncpy(p.mac, addr.toString().c_str(), sizeof(p.mac) - 1);
    snprintf(p.puckId, sizeof(p.puckId), "%02X%02X", pId[0], pId[1]);

    if (!fastReconn) {
        NimBLERemoteService* devInfoSvc = p.client->getService(SVC_DEVICE_INFO);
        if (devInfoSvc) {
            readStringChar(devInfoSvc, CHR_SERIAL, p.serial, sizeof(p.serial));
            readStringChar(devInfoSvc, CHR_HW_REV, p.hwRev, sizeof(p.hwRev));
            readStringChar(devInfoSvc, CHR_FW_REV, p.fwRev, sizeof(p.fwRev));
        }

        NimBLERemoteService* batSvc = p.client->getService(SVC_BATTERY);
        if (batSvc) {
            p.chrBat = batSvc->getCharacteristic(CHR_BATTERY_LVL);
            if (p.chrBat && p.chrBat->canRead()) {
                NimBLEAttValue v = p.chrBat->readValue();
                if (v.size() >= 1) p.battery = (int16_t)v.data()[0];
            }
        }
    }

    NimBLERemoteService* zwiftSvc = p.client->getService(SVC_ZWIFT_CTRL);
    if (!zwiftSvc) {
        p.pendingAutoResetReconnect = false;
        p.fastReconnectUntilMs      = 0;
        return false;
    }

    NimBLERemoteCharacteristic* chrAsync  = zwiftSvc->getCharacteristic(CHR_ASYNC);
    NimBLERemoteCharacteristic* chrSyncRx = zwiftSvc->getCharacteristic(CHR_SYNC_RX);
    NimBLERemoteCharacteristic* chrSyncTx = zwiftSvc->getCharacteristic(CHR_SYNC_TX);
    if (!chrAsync || !chrSyncRx || !chrSyncTx) {
        p.pendingAutoResetReconnect = false;
        p.fastReconnectUntilMs      = 0;
        return false;
    }

    p.chrSyncRx = chrSyncRx;
    auto cbAsync  = (p.slotIdx == 0) ? onAsyncSlot0 : onAsyncSlot1;
    auto cbSyncTx = (p.slotIdx == 0) ? onSyncTxSlot0 : onSyncTxSlot1;

    if (p.slotIdx == 0) {
        uint8_t discardBuf[72];
        size_t  discardLen = 0;
        zwiftTakePendingReply(discardBuf, sizeof(discardBuf), &discardLen);
    }

    bool useZwiftUnlock  = (p.slotIdx == 0 && zwiftReady());
    const uint8_t* hsBuf = useZwiftUnlock ? RIDE_ON_0203_BYTES : RIDE_ON_BYTES;
    size_t         hsLen = useZwiftUnlock ? sizeof(RIDE_ON_0203_BYTES) : sizeof(RIDE_ON_BYTES);

    if (!chrAsync->subscribe(true, cbAsync, true) ||
        !chrSyncTx->subscribe(false, cbSyncTx, true) ||
        !chrSyncRx->writeValue(hsBuf, hsLen, false)) {
        p.pendingAutoResetReconnect = false;
        p.fastReconnectUntilMs      = 0;
        return false;
    }

    uint32_t waitStart = millis();
    while (!p.rideOnAck && !p.disconnected && (millis() - waitStart < HANDSHAKE_TIMEOUT_MS)) {
        drainBleQueue();
        if (g_httpStarted) {
            g_httpServer.handleClient();
        }
        if (g_netServicesReady && obcEnabled()) {
            pollObcServer();
        }
        delay(5);
    }
    drainBleQueue();

    if (p.disconnected || !p.rideOnAck) {
        Serial.printf("[%8lu ms] [BLE-%s] RideOn handshake failed\n", (unsigned long)millis(), p.sideName);
        return false;
    }

    if (useZwiftUnlock) {
        delay(80);
        if (!chrSyncRx->writeValue(CMD_000800, sizeof(CMD_000800), false)) return false;
        delay(80);
        if (!chrSyncRx->writeValue(CMD_000810, sizeof(CMD_000810), false)) return false;
        Serial.printf("[%8lu ms] [BLE-L] Activated with Zwift trio (awaiting ff 03 unlock)\n",
                      (unsigned long)millis());
    } else {
        if (!chrSyncRx->writeValue(POST_HANDSHAKE_BYTES, sizeof(POST_HANDSHAKE_BYTES), false)) return false;
    }

    p.connectedAtMs   = millis();
    p.lastKeepAliveMs = p.connectedAtMs;
    if (!p.pendingAutoResetReconnect) {
        g_lastActivityMs = p.connectedAtMs;
    }
    p.pendingAutoResetReconnect = false;
    p.lastResetSentMs           = 0;
    p.fastReconnectUntilMs      = 0;
    p.hasPrevMask     = false;
    p.prevMask        = 0xFFFF;
    p.challengesSeen  = 0;
    p.stoppedSeen     = 0;
    p.keepAlivesSent  = 0;
    p.rxFrames        = 0;
    p.btnFrames       = 0;
    p.state           = BleState::CONNECTED;
    updateLed(millis());
    if (obcEnabled()) broadcastObcStatus();

    Serial.printf("[%8lu ms] [BLE-%s] Ready: id=%s serial=%s fw=%s bat=%d%% (connected=%u)\n",
                  (unsigned long)millis(), p.sideName, p.puckId, p.serial, p.fwRev, (int)p.battery,
                  (unsigned)connectedPuckCount());
    return true;
}

static bool isHidPairingPauseActive(uint32_t nowMs) {
    uint32_t untilMs = g_hidPairPauseUntilMs;
    if (untilMs == 0) return false;
    if ((int32_t)(untilMs - nowMs) > 0) return true;
    g_hidPairPauseUntilMs = 0;
    return false;
}

static void manageBleScanning(uint32_t nowMs) {
    if (!g_pScan) return;

    if (g_otaInProgress || g_blePaused) {
        if (g_pScan->isScanning()) g_pScan->stop();
        g_scanIsContinuous = false;
        g_scanModeLabel    = g_otaInProgress ? "OTA" : ((g_bleResumeAtMs == 0) ? "PAUSED" : "SLEEP_COOLDOWN");
        return;
    }

    if (isHidPairingPauseActive(nowMs)) {
        if (g_pScan->isScanning()) g_pScan->stop();
        g_scanIsContinuous = false;
        g_scanModeLabel    = "HID_PAIRING";
        return;
    }

    for (size_t i = 0; i < 2; ++i) {
        if (g_pucks[i].slotResumeAtMs != 0 && (int32_t)(nowMs - g_pucks[i].slotResumeAtMs) >= 0) {
            g_pucks[i].slotResumeAtMs = 0;
            Serial.printf("[%8lu ms] [BLE-%s] Slot sleep cooldown finished; resuming scan\n",
                          (unsigned long)nowMs, g_pucks[i].sideName);
        }
    }

    for (size_t i = 0; i < 2; ++i) {
        if (g_pucks[i].found || g_pucks[i].state == BleState::CONNECTING) {
            if (g_pScan->isScanning()) g_pScan->stop();
            g_scanIsContinuous = false;
            g_scanModeLabel    = "OFF";
            return;
        }
    }

    size_t needScan  = 0;
    size_t connCount = connectedPuckCount();
    for (size_t i = 0; i < 2; ++i) {
        if (slotEnabled(i) && g_pucks[i].state == BleState::SCANNING && g_pucks[i].slotResumeAtMs == 0) {
            needScan++;
        }
    }

    if (needScan == 0) {
        if (g_pScan->isScanning()) g_pScan->stop();
        g_scanIsContinuous = false;
        g_scanModeLabel    = "OFF";
        return;
    }

    bool fastScanWanted = false;
    if (slotEnabled(0) && g_pucks[0].state == BleState::SCANNING &&
        g_pucks[0].slotResumeAtMs == 0 && g_pucks[0].pendingAutoResetReconnect) {
        if ((int32_t)(g_pucks[0].fastReconnectUntilMs - nowMs) > 0) {
            fastScanWanted = true;
        } else {
            g_pucks[0].pendingAutoResetReconnect = false;
            g_pucks[0].fastReconnectUntilMs      = 0;
        }
    }

    if (connCount == 0 || fastScanWanted) {
        g_scanModeLabel = fastScanWanted ? "FAST_RECONNECT" : "CONTINUOUS";
        if (!g_pScan->isScanning() || !g_scanIsContinuous) {
            if (g_pScan->isScanning()) g_pScan->stop();
            bool gentleHidAdv = !fastScanWanted && hidEnabled() && g_hidConnCount == 0;
            g_pScan->setInterval(gentleHidAdv ? 100 : 60);
            g_pScan->setWindow(gentleHidAdv ? 25 : 30);
            g_pScan->start(0, false);
            g_scanIsContinuous = true;
        }
    } else {
        if (g_scanIsContinuous && g_pScan->isScanning()) {
            g_pScan->stop();
            g_scanIsContinuous = false;
        }
        if (g_pScan->isScanning()) {
            g_scanModeLabel = "DUTY_BURST";
        } else if (g_lastBgScanMs == 0 || (nowMs - g_lastBgScanMs >= BG_SCAN_PERIOD_MS)) {
            g_lastBgScanMs = nowMs;
            g_pScan->setInterval(80);
            g_pScan->setWindow(25);
            g_pScan->start(BG_SCAN_BURST_MS, false);
            g_scanIsContinuous = false;
            g_scanModeLabel    = "DUTY_BURST";
        } else {
            g_scanModeLabel = "DUTY_IDLE";
        }
    }
}

static void manageAutoSleep(uint32_t nowMs) {
    if (g_otaInProgress) return;

    size_t curOut = activeOutputClientCount();
    if (curOut > 0 && g_prevObcClientCount == 0) {
        g_lastAppDisconnectMs = 0;
        if (g_blePaused && g_bleResumeAtMs != 0) {
            resumeBleFromSleep("client connected");
        }
    } else if (curOut == 0 && g_prevObcClientCount > 0) {
        g_lastAppDisconnectMs = nowMs;
    }
    g_prevObcClientCount = curOut;

    if (g_blePaused) {
        if (g_bleResumeAtMs != 0 && (int32_t)(nowMs - g_bleResumeAtMs) >= 0) {
            resumeBleFromSleep("3.5m sleep cooldown complete");
        }
        return;
    }

    if (connectedPuckCount() == 0 || curOut > 0) {
        return;
    }

    if (g_rideLinkedSleep && g_lastAppDisconnectMs != 0 &&
        nowMs > g_lastAppDisconnectMs &&
        (nowMs - g_lastAppDisconnectMs >= RIDE_END_GRACE_MS) &&
        (g_lastActivityMs <= g_lastAppDisconnectMs)) {
        enterBleSleep("ride ended (60s grace)", false);
        return;
    }

    if (g_idleSleepMin > 0 &&
        nowMs > g_lastActivityMs &&
        (nowMs - g_lastActivityMs >= (uint32_t)g_idleSleepMin * 60000UL)) {
        enterBleSleep("idle auto-sleep", false);
    }
}

// ---------------- Embedded Web Status, Controller UI & OTA (Port 80) ----------------
#include "web_ui.h"

static void appendSlotJson(String& j, const PuckSlot& p, uint32_t nowMs) {
    uint32_t upS = (p.state == BleState::CONNECTED && p.connectedAtMs > 0)
                       ? ((nowMs - p.connectedAtMs) / 1000)
                       : 0;
    uint32_t sleepInS = 0;
    if (p.slotResumeAtMs != 0 && (int32_t)(p.slotResumeAtMs - nowMs) > 0) {
        sleepInS = (p.slotResumeAtMs - nowMs + 999) / 1000;
    }
    j += "{\"state\":\"";
    j += bleStateStr(p.state);
    j += "\",\"enabled\":";
    j += (slotEnabled(p.slotIdx) ? "true" : "false");
    j += ",\"puck_id\":\"";
    jsonEscapeAppend(j, p.puckId);
    j += "\",\"mac\":\"";
    jsonEscapeAppend(j, p.mac);
    j += "\",\"serial\":\"";
    jsonEscapeAppend(j, p.serial);
    j += "\",\"hw_rev\":\"";
    jsonEscapeAppend(j, p.hwRev);
    j += "\",\"fw_rev\":\"";
    jsonEscapeAppend(j, p.fwRev);
    j += "\",\"battery\":";
    j += String(p.battery);
    j += ",\"uptime_s\":";
    j += String(upS);
    j += ",\"sleep_in_s\":";
    j += String(sleepInS);
    j += ",\"keepalives\":";
    j += String(p.keepAlivesSent);
    j += ",\"challenges\":";
    j += String(p.challengesSeen);
    j += ",\"stopped\":";
    j += String(p.stoppedSeen);
    j += ",\"resets\":";
    j += String(p.autoResetsSent);
    j += "}";
}

static void handleHttpRoot() {
    g_httpServer.send_P(200, "text/html", INDEX_HTML);
}

static void handleHttpLive() {
    uint32_t nowMs    = millis();
    uint32_t sinceSeq = g_httpServer.hasArg("since") ? (uint32_t)g_httpServer.arg("since").toInt() : 0;
    if (sinceSeq > g_eventSeq) {
        sinceSeq = 0;  // Recover cleanly if ESP32 rebooted while browser tab stayed open
    }

    uint16_t heldMask  = 0;
    uint16_t pulseMask = 0;
    for (uint8_t b = 0; b < 16; ++b) {
        if (g_emittedPressed[b]) {
            heldMask |= (uint16_t)(1U << b);
        } else if (sinceSeq == 0 && g_lastEmitPressMs[b] != 0 && (nowMs - g_lastEmitPressMs[b]) < 220) {
            pulseMask |= (uint16_t)(1U << b);
        }
    }
    if (sinceSeq > 0 && g_eventCount > 0) {
        uint32_t seqs[MAX_EVENT_LOG];
        uint8_t  bits[MAX_EVENT_LOG];
        bool     pressed[MAX_EVENT_LOG];
        for (size_t i = 0; i < g_eventCount; ++i) {
            seqs[i]    = g_events[i].seq;
            bits[i]    = g_events[i].btnBit;
            pressed[i] = g_events[i].pressed;
        }
        pulseMask |= ocbComputePulseMask(seqs, bits, pressed, g_eventCount, sinceSeq);
    }

    uint16_t litMask = heldMask | pulseMask;
    char buf[120];
    snprintf(buf, sizeof(buf),
             "{\"held\":%u,\"pulse\":%u,\"lit\":%u,\"l\":%u,\"r\":%u,\"seq\":%lu}",
             (unsigned)heldMask,
             (unsigned)pulseMask,
             (unsigned)litMask,
             (g_pucks[0].state == BleState::CONNECTED) ? 1U : 0U,
             (g_pucks[1].state == BleState::CONNECTED) ? 1U : 0U,
             (unsigned long)g_eventSeq);
    g_httpServer.send(200, "application/json", buf);
}

static void handleHttpStatus() {
    uint32_t nowMs = millis();
    const esp_partition_t* runPart = esp_ota_get_running_partition();
    const char* partLabel = runPart ? runPart->label : "unknown";

    uint32_t resumeInS = 0;
    if (g_blePaused && g_bleResumeAtMs != 0 && (int32_t)(g_bleResumeAtMs - nowMs) > 0) {
        resumeInS = (g_bleResumeAtMs - nowMs + 999) / 1000;
    }

    String j;
    j.reserve(4200);
    j += "{\"device_id\":\"";
    jsonEscapeAppend(j, g_deviceId);
    j += "\",\"fw_version\":\"";
    jsonEscapeAppend(j, FW_VERSION);
    j += "\",\"ota_part\":\"";
    jsonEscapeAppend(j, partLabel);
    j += "\",\"gh_repo\":\"";
    jsonEscapeAppend(j, g_ghRepo);
    j += "\",\"free_heap\":";
    j += String(ESP.getFreeHeap());
    j += ",\"output_mode\":\"";
    j += outputModeStr(g_outputMode);
    j += "\",\"output_mode_id\":";
    j += String((uint8_t)g_outputMode);
    j += ",\"led_enabled\":";
    j += (g_ledEnabled ? "true" : "false");
    j += ",\"led_pin\":";
    j += String((int)g_ledPin);
    j += ",\"led_order\":";
    j += String((unsigned)g_ledOrder);
    j += ",\"led_order_name\":\"";
    j += ledOrderName(g_ledOrder);
    j += "\",\"uptime_ms\":";
    j += String(nowMs);

    j += ",\"wifi\":{\"mode\":\"";
    j += (g_apModeActive ? "AP" : "STA");
    j += "\",\"ap_mode\":";
    j += (g_apModeActive ? "true" : "false");
    j += ",\"ssid\":\"";
    jsonEscapeAppend(j, g_apModeActive ? SETUP_AP_SSID : WiFi.SSID().c_str());
    j += "\",\"configured_ssid\":\"";
    jsonEscapeAppend(j, g_wifiSsid);
    j += "\",\"has_creds\":";
    j += ((g_wifiSsid[0] != '\0') ? "true" : "false");
    j += ",\"ip\":\"";
    jsonEscapeAppend(j, g_apModeActive ? WiFi.softAPIP().toString().c_str() : WiFi.localIP().toString().c_str());
    j += "\",\"mdns\":\"openclick-bridge.local\",\"rssi\":";
    j += String(g_apModeActive ? 0 : WiFi.RSSI());
    j += "}";

    j += ",\"ble\":{\"mode\":\"";
    j += targetModeStr(g_targetMode);
    j += "\",\"mode_id\":";
    j += String((uint8_t)g_targetMode);
    j += ",\"ka_enabled\":";
    j += (g_kaEnabled ? "true" : "false");
    j += ",\"left_auto_reset\":";
    j += (g_leftAutoReset ? "true" : "false");
    j += ",\"idle_sleep_min\":";
    j += String((unsigned)g_idleSleepMin);
    j += ",\"ride_sleep\":";
    j += (g_rideLinkedSleep ? "true" : "false");
    j += ",\"idle_s\":";
    j += String((nowMs > g_lastActivityMs) ? ((nowMs - g_lastActivityMs) / 1000) : 0);
    j += ",\"paused\":";
    j += (g_blePaused ? "true" : "false");
    j += ",\"pause_reason\":\"";
    jsonEscapeAppend(j, g_blePauseReason);
    j += "\",\"resume_in_s\":";
    j += String(resumeInS);
    j += ",\"scan_mode\":\"";
    j += g_scanModeLabel;
    j += "\",\"deduped\":";
    j += String(g_dedupedCount);
    j += ",\"connected_count\":";
    j += String((unsigned)connectedPuckCount());
    j += ",\"left\":";
    appendSlotJson(j, g_pucks[0], nowMs);
    j += ",\"right\":";
    appendSlotJson(j, g_pucks[1], nowMs);
    j += "}";

    j += ",\"obc\":{\"enabled\":";
    j += (obcEnabled() ? "true" : "false");
    j += ",\"port\":";
    j += String(OBC_TCP_PORT);
    j += ",\"packets_sent\":";
    j += String(g_obcPacketsSent);
    j += ",\"clients\":[";
    bool firstClient = true;
    for (size_t i = 0; i < MAX_OBC_CLIENTS; ++i) {
        if (g_obcClients[i].active && g_obcClients[i].sock.connected()) {
            if (!firstClient) j += ",";
            firstClient = false;
            j += "{\"ip\":\"";
            jsonEscapeAppend(j, g_obcClients[i].sock.remoteIP().toString().c_str());
            j += "\",\"app_id\":\"";
            jsonEscapeAppend(j, g_obcClients[i].appId);
            j += "\",\"version\":\"";
            jsonEscapeAppend(j, g_obcClients[i].appVer);
            j += "\",\"pings\":";
            j += String(g_obcClients[i].pingsAnswered);
            j += ",\"proto_ver\":";
            j += String((unsigned)g_obcClients[i].protoVer);
            j += ",\"has_app_info\":";
            j += (g_obcClients[i].hasAppInfo ? "true" : "false");
            j += ",\"supported_total\":";
            j += String((unsigned)g_obcClients[i].supportedTotal);
            j += ",\"supported_btns\":[";
            for (uint8_t sb = 0; sb < g_obcClients[i].supportedCount; ++sb) {
                if (sb > 0) j += ",";
                j += String((unsigned)g_obcClients[i].supportedBtns[sb]);
            }
            j += "]}";
        }
    }
    j += "]}";

    j += ",\"hid\":{\"enabled\":";
    j += (hidEnabled() ? "true" : "false");
    j += ",\"name\":\"OpenClick Keyboard\",\"connected\":";
    j += ((hidEnabled() && g_hidConnCount > 0) ? "true" : "false");
    j += ",\"conn_count\":";
    j += String((unsigned)g_hidConnCount);
    j += ",\"advertising\":";
    j += ((hidEnabled() && g_hidAdv && g_hidAdv->isAdvertising()) ? "true" : "false");
    j += ",\"peer\":\"";
    jsonEscapeAppend(j, g_hidPeerMac);
    j += "\",\"packets_sent\":";
    j += String(g_hidPacketsSent);
    j += "}";

    ZwiftStatusSnapshot zw = zwiftGetStatus();
    uint32_t zwAgeS = (zw.lastSolveMs > 0 && nowMs >= zw.lastSolveMs) ? ((nowMs - zw.lastSolveMs) / 1000) : 0;
    j += ",\"zwift\":{\"signed_in\":";
    j += (zw.signedIn ? "true" : "false");
    j += ",\"auth_dead\":";
    j += (zw.authDead ? "true" : "false");
    j += ",\"solving\":";
    j += (zw.solving ? "true" : "false");
    j += ",\"ntp_synced\":";
    j += (zw.ntpSynced ? "true" : "false");
    j += ",\"solves_ok\":";
    j += String((unsigned long)zw.solvesOk);
    j += ",\"solves_fail\":";
    j += String((unsigned long)zw.solvesFail);
    j += ",\"last_http\":";
    j += String(zw.lastHttp);
    j += ",\"last_reply_len\":";
    j += String((unsigned)zw.lastReplyLen);
    j += ",\"last_solve_age_s\":";
    j += String((unsigned long)zwAgeS);
    j += ",\"last_error\":\"";
    jsonEscapeAppend(j, zw.lastError);
    j += "\"}";

    j += ",\"map\":{";
    const uint8_t shownBits[10] = {12, 8, 0, 2, 1, 3, 4, 5, 6, 7};
    for (size_t i = 0; i < 10; ++i) {
        if (i > 0) j += ",";
        uint8_t b = shownBits[i];
        j += "\"";
        j += String(b);
        j += "\":";
        j += String(g_btnMap[b]);
    }
    j += "},\"hid_map\":{";
    for (size_t i = 0; i < 10; ++i) {
        if (i > 0) j += ",";
        uint8_t b = shownBits[i];
        j += "\"";
        j += String(b);
        j += "\":";
        j += String(g_hidMap[b]);
    }
    j += "}";

    j += ",\"events\":[";
    for (size_t i = 0; i < g_eventCount; ++i) {
        if (i > 0) j += ",";
        size_t idx = (g_eventHead + MAX_EVENT_LOG - 1 - i) % MAX_EVENT_LOG;
        const EventLogEntry& e = g_events[idx];
        j += "{\"seq\":";
        j += String(e.seq);
        j += ",\"ts_ms\":";
        j += String(e.tsMs);
        j += ",\"src\":\"";
        jsonEscapeAppend(j, e.source);
        j += "\",\"btn\":\"";
        jsonEscapeAppend(j, e.puckBtn);
        j += "\",\"act\":\"";
        jsonEscapeAppend(j, e.obcAction);
        j += "\",\"pressed\":";
        j += (e.pressed ? "true" : "false");
        j += "}";
    }
    j += "]}";

    g_httpServer.send(200, "application/json", j);
}

static void handleHttpConfig() {
    bool changedMode    = false;
    bool changedOutMode = false;
    if (g_httpServer.hasArg("out_mode")) {
        int om = g_httpServer.arg("out_mode").toInt();
        if (om >= 0 && om <= 2 && om != (int)g_outputMode) {
            g_outputMode   = (OutputMode)om;
            changedOutMode = true;
        }
    }
    if (g_httpServer.hasArg("mode")) {
        int m = g_httpServer.arg("mode").toInt();
        if (m >= 0 && m <= 2 && m != (int)g_targetMode) {
            g_targetMode = (TargetMode)m;
            changedMode = true;
        }
    }
    if (g_httpServer.hasArg("ka")) {
        g_kaEnabled = (g_httpServer.arg("ka").toInt() != 0);
    }
    if (g_httpServer.hasArg("left_rst")) {
        g_leftAutoReset = (g_httpServer.arg("left_rst").toInt() != 0);
    }
    if (g_httpServer.hasArg("led")) {
        g_ledEnabled = (g_httpServer.arg("led").toInt() != 0);
    }
    if (g_httpServer.hasArg("led_pin")) {
        int lp = g_httpServer.arg("led_pin").toInt();
        if (lp == -1 || (lp >= 0 && lp <= 48)) {
            if (g_ledPin >= 0 && g_ledPin <= 48 && lp != g_ledPin) {
                setLed(0, 0, 0);
            }
            g_ledPin = (int8_t)lp;
        }
    }
    if (g_httpServer.hasArg("led_order")) {
        int lo = g_httpServer.arg("led_order").toInt();
        if (lo >= 0 && lo <= 5) {
            g_ledOrder = (uint8_t)lo;
        }
    }
    updateLed(millis());
    if (g_httpServer.hasArg("ride_sleep")) {
        g_rideLinkedSleep = (g_httpServer.arg("ride_sleep").toInt() != 0);
    }
    if (g_httpServer.hasArg("idle_sleep")) {
        int slp = g_httpServer.arg("idle_sleep").toInt();
        if (slp == 0 || slp == 5 || slp == 10 || slp == 15 || slp == 30) {
            g_idleSleepMin = (uint8_t)slp;
        }
    }
    if (g_httpServer.hasArg("reset_map") && g_httpServer.arg("reset_map") == "1") {
        resetDefaultMap();
    }
    if (g_httpServer.hasArg("preset")) {
        applyPreset(g_httpServer.arg("preset"));
    }
    if (g_httpServer.hasArg("gh_repo")) {
        String repo = g_httpServer.arg("gh_repo");
        repo.trim();
        if (isValidRepoSlug(repo)) {
            strncpy(g_ghRepo, repo.c_str(), sizeof(g_ghRepo) - 1);
            g_ghRepo[sizeof(g_ghRepo) - 1] = '\0';
        }
    }
    for (uint8_t bit = 0; bit < 16; ++bit) {
        String key = "map_" + String(bit);
        if (g_httpServer.hasArg(key)) {
            int v = g_httpServer.arg(key).toInt();
            if (v >= 0 && v <= 255 && isValidObcAction((uint8_t)v)) {
                g_btnMap[bit] = (uint8_t)v;
            }
        }
        String hkey = "hid_" + String(bit);
        if (g_httpServer.hasArg(hkey)) {
            int hv = g_httpServer.arg(hkey).toInt();
            if (hv >= 0 && hv <= HID_ACT_MAX && isValidHidAction((uint8_t)hv)) {
                g_hidMap[bit] = (uint8_t)hv;
            }
        }
    }
    saveConfig();
    if (changedOutMode) {
        Serial.printf("[%8lu ms] [CFG] Output mode changed to %s; rebooting...\n",
                      (unsigned long)millis(), outputModeStr(g_outputMode));
        g_httpServer.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
        delay(350);
        ESP.restart();
        return;
    }
    if (changedMode) {
        applyTargetModeToSlots();
    }
    g_httpServer.send(200, "application/json", "{\"ok\":true}");
}

static void handleHttpTestBtn() {
    uint8_t obcId  = OBC_NONE;
    uint8_t hidId  = HID_ACT_NONE;
    uint8_t btnBit = 0xFF;
    const char* btnLbl = "VIRTUAL";

    if (g_httpServer.hasArg("bit")) {
        int b = g_httpServer.arg("bit").toInt();
        if (b < 0 || b >= 16) {
            g_httpServer.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid bit\"}");
            return;
        }
        btnBit = (uint8_t)b;
        obcId  = g_btnMap[b];
        hidId  = g_hidMap[b];
        btnLbl = buttonName(btnBit);
    } else if (g_httpServer.hasArg("obc")) {
        int id = g_httpServer.arg("obc").toInt();
        if (id <= 0 || id > 255 || !isValidObcAction((uint8_t)id)) {
            g_httpServer.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid obc\"}");
            return;
        }
        obcId = (uint8_t)id;
    } else {
        g_httpServer.send(400, "application/json", "{\"ok\":false,\"error\":\"missing bit or obc\"}");
        return;
    }

    g_lastActivityMs = millis();
    const char* actLbl = (g_outputMode == OutputMode::HID_ONLY)
                             ? hidActionName(hidId)
                             : ((obcEnabled() && obcId != OBC_NONE) ? obcActionName(obcId) : hidActionName(hidId));

    if (obcEnabled() && obcId != OBC_NONE) {
        uint8_t pressPair[2] = {obcId, 0x01};
        broadcastObcButtons(pressPair, 1);
    }
    pushEvent("WEB", btnLbl, actLbl, true, btnBit);

    if (hidEnabled() && hidId != HID_ACT_NONE) {
        sendHidSingleTap(hidId);
    } else {
        delay(60);
    }

    if (obcEnabled() && obcId != OBC_NONE) {
        uint8_t relPair[2] = {obcId, 0x00};
        broadcastObcButtons(relPair, 1);
    }
    pushEvent("WEB", btnLbl, actLbl, false, btnBit);

    Serial.printf("[%8lu ms] [WEB] Virtual %-10s -> OBC:%s HID:%s\n",
                  (unsigned long)millis(), btnLbl, obcActionName(obcId), hidActionName(hidId));
    g_httpServer.send(200, "application/json", "{\"ok\":true}");
}

static void handleHttpBleReconnect() {
    String slotArg = g_httpServer.hasArg("slot") ? g_httpServer.arg("slot") : "all";
    if (g_blePaused) {
        resumeBleFromSleep("web UI reconnect");
    }
    if (g_pScan && g_pScan->isScanning()) g_pScan->stop();

    for (size_t i = 0; i < 2; ++i) {
        bool targetThis = (slotArg == "all") || (slotArg == String(i));
        if (targetThis && slotEnabled(i)) {
            g_pucks[i].slotResumeAtMs            = 0;
            g_pucks[i].pendingAutoResetReconnect = false;
            g_pucks[i].lastResetSentMs           = 0;
            g_pucks[i].fastReconnectUntilMs      = 0;
            cleanupSlot(g_pucks[i], "reconnect requested via web UI", false);
        }
    }
    g_httpServer.send(200, "application/json", "{\"ok\":true}");
}

static void handleHttpBleSleep() {
    String mode = g_httpServer.hasArg("mode") ? g_httpServer.arg("mode") : "cooldown";
    if (mode == "resume") {
        resumeBleFromSleep("manual resume via web UI");
    } else if (mode == "pause") {
        enterBleSleep("manual pause via web UI", true);
    } else if (mode == "slot_sleep") {
        int s = g_httpServer.hasArg("slot") ? g_httpServer.arg("slot").toInt() : -1;
        if (s >= 0 && s <= 1 && slotEnabled((size_t)s)) {
            if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
            g_pucks[s].pendingAutoResetReconnect = false;
            g_pucks[s].lastResetSentMs           = 0;
            g_pucks[s].fastReconnectUntilMs      = 0;
            cleanupSlot(g_pucks[s], "manual slot disconnect/sleep (3.5m)", false);
            g_pucks[s].state          = BleState::SCANNING;
            g_pucks[s].slotResumeAtMs = millis() + SLEEP_COOLDOWN_MS;
        }
    } else {
        enterBleSleep("manual sleep (3.5m) via web UI", false);
    }
    g_httpServer.send(200, "application/json", "{\"ok\":true}");
}

static void handleHttpBleReset() {
    int s = g_httpServer.hasArg("slot") ? g_httpServer.arg("slot").toInt() : 0;
    if (s < 0 || s > 1) {
        g_httpServer.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid slot\"}");
        return;
    }
    PuckSlot& p = g_pucks[s];
    if (p.state != BleState::CONNECTED || !p.chrSyncRx) {
        g_httpServer.send(409, "application/json", "{\"ok\":false,\"error\":\"slot not connected\"}");
        return;
    }
    bool ok = p.chrSyncRx->writeValue(POD_RESET_BYTE, sizeof(POD_RESET_BYTE), false);
    if (ok) {
        uint32_t nowMs = millis();
        p.lastResetSentMs           = nowMs;
        p.pendingAutoResetReconnect = true;
        p.fastReconnectUntilMs      = nowMs + FAST_RECONNECT_TIMEOUT_MS;
        p.autoResetsSent++;
        g_lastActivityMs = nowMs;
        Serial.printf("[%8lu ms] [BLE-%s] [RESET] Manual 0x18 reset sent via web UI (total=%lu)\n",
                      (unsigned long)nowMs, p.sideName, (unsigned long)p.autoResetsSent);
        g_httpServer.send(200, "application/json", "{\"ok\":true}");
    } else {
        g_httpServer.send(500, "application/json", "{\"ok\":false,\"error\":\"0x18 write failed\"}");
    }
}

static void handleHttpWifiConfig() {
    if (g_httpServer.hasArg("clear") && g_httpServer.arg("clear") == "1") {
        clearWifiCredentials();
        Serial.printf("[%8lu ms] [WIFI] Cleared NVS Wi-Fi credentials via web UI; rebooting into setup AP\n",
                      (unsigned long)millis());
        g_httpServer.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
        delay(400);
        ESP.restart();
        return;
    }

    String ssid = g_httpServer.hasArg("ssid") ? g_httpServer.arg("ssid") : "";
    ssid.trim();
    String pass = g_httpServer.hasArg("pass") ? g_httpServer.arg("pass") : "";

    if (ssid.length() < 1 || ssid.length() > 32 || isPlaceholderWifiSsid(ssid.c_str()) || pass.length() > 63) {
        g_httpServer.send(400, "application/json",
                          "{\"ok\":false,\"error\":\"Valid 1-32 char SSID required (password <= 63 chars)\"}");
        return;
    }

    saveWifiCredentials(ssid.c_str(), pass.c_str());
    Serial.printf("[%8lu ms] [WIFI] Saved NVS Wi-Fi SSID \"%s\" via web UI; rebooting...\n",
                  (unsigned long)millis(), g_wifiSsid);
    g_httpServer.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
    delay(400);
    ESP.restart();
}

static void handleHttpZwiftLogin() {
    String email = g_httpServer.hasArg("email") ? g_httpServer.arg("email") : "";
    String pass  = g_httpServer.hasArg("password") ? g_httpServer.arg("password") : "";
    email.trim();

    if (email.length() == 0 || pass.length() == 0) {
        zwiftWipeString(pass);
        g_httpServer.send(400, "application/json", "{\"ok\":false,\"error\":\"Email and password required\"}");
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        zwiftWipeString(pass);
        g_httpServer.send(503, "application/json", "{\"ok\":false,\"error\":\"Wi-Fi must be connected first\"}");
        return;
    }

    char errBuf[64] = "";
    bool ok = zwiftLoginSync(email, pass, errBuf, sizeof(errBuf));
    zwiftWipeString(email);
    zwiftWipeString(pass);

    if (!ok) {
        String j = "{\"ok\":false,\"error\":\"";
        jsonEscapeAppend(j, errBuf[0] ? errBuf : "Zwift login failed");
        j += "\"}";
        g_httpServer.send(401, "application/json", j);
        return;
    }

    bool resetLeft = false;
    PuckSlot& left = g_pucks[0];
    if (left.state == BleState::CONNECTED && left.chrSyncRx) {
        if (left.chrSyncRx->writeValue(POD_RESET_BYTE, sizeof(POD_RESET_BYTE), false)) {
            uint32_t nowMs = millis();
            left.lastResetSentMs           = nowMs;
            left.pendingAutoResetReconnect = true;
            left.fastReconnectUntilMs      = nowMs + FAST_RECONNECT_TIMEOUT_MS;
            left.autoResetsSent++;
            resetLeft = true;
            Serial.printf("[%8lu ms] [ZWIFT] Rebooting Left (0x18) to trigger fresh D-Lock unlock\n",
                          (unsigned long)nowMs);
        }
    }

    String resp = String("{\"ok\":true,\"reset_left\":") + (resetLeft ? "true" : "false") + "}";
    g_httpServer.send(200, "application/json", resp);
}

static void handleHttpZwiftLogout() {
    zwiftClearSession();
    g_httpServer.send(200, "application/json", "{\"ok\":true}");
}

static void handleHttpOtaUpload() {
    HTTPUpload& upload = g_httpServer.upload();
    if (upload.status == UPLOAD_FILE_START) {
        g_otaInProgress = true;
        g_otaOk         = false;
        g_otaError[0]   = '\0';

        if (g_pScan && g_pScan->isScanning()) g_pScan->stop();
        if (g_hidAdv && g_hidAdv->isAdvertising()) g_hidAdv->stop();
        for (size_t i = 0; i < 2; ++i) {
            if (g_pucks[i].state == BleState::CONNECTED || g_pucks[i].state == BleState::CONNECTING) {
                cleanupSlot(g_pucks[i], "OTA update starting", false);
            }
        }
        Serial.printf("[%8lu ms] [OTA] Upload start: %s\n", (unsigned long)millis(), upload.filename.c_str());
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
            snprintf(g_otaError, sizeof(g_otaError), "%s", Update.errorString());
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (!g_otaError[0]) {
            if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
                snprintf(g_otaError, sizeof(g_otaError), "%s", Update.errorString());
            }
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if (!g_otaError[0]) {
            if (Update.end(true)) {
                g_otaOk = true;
                Serial.printf("[%8lu ms] [OTA] Flash verified: %u bytes\n",
                              (unsigned long)millis(), (unsigned)upload.totalSize);
            } else {
                snprintf(g_otaError, sizeof(g_otaError), "%s", Update.errorString());
            }
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        snprintf(g_otaError, sizeof(g_otaError), "aborted");
        g_otaInProgress = false;
    }
}

static void handleHttpOtaDone() {
    if (g_otaOk) {
        g_httpServer.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
        delay(400);
        ESP.restart();
    } else {
        g_otaInProgress = false;
        String err = String("{\"ok\":false,\"error\":\"") + g_otaError + "\"}";
        g_httpServer.send(500, "application/json", err);
    }
}

// ---------------- Network & mDNS Setup ----------------
static void ensureHttpServerStarted() {
    if (g_httpStarted) return;
    g_httpServer.on("/", HTTP_GET, handleHttpRoot);
    g_httpServer.on("/api/live", HTTP_GET, handleHttpLive);
    g_httpServer.on("/api/status", HTTP_GET, handleHttpStatus);
    g_httpServer.on("/api/config", HTTP_POST, handleHttpConfig);
    g_httpServer.on("/api/wifi", HTTP_POST, handleHttpWifiConfig);
    g_httpServer.on("/api/zwift_login", HTTP_POST, handleHttpZwiftLogin);
    g_httpServer.on("/api/zwift_logout", HTTP_POST, handleHttpZwiftLogout);
    g_httpServer.on("/api/test_btn", HTTP_POST, handleHttpTestBtn);
    g_httpServer.on("/api/ble_reconnect", HTTP_POST, handleHttpBleReconnect);
    g_httpServer.on("/api/ble_sleep", HTTP_POST, handleHttpBleSleep);
    g_httpServer.on("/api/ble_reset", HTTP_POST, handleHttpBleReset);
    g_httpServer.on("/api/ota", HTTP_POST, handleHttpOtaDone, handleHttpOtaUpload);
    g_httpServer.on("/update", HTTP_POST, handleHttpOtaDone, handleHttpOtaUpload);
    g_httpServer.onNotFound([]() {
        if (g_apModeActive) {
            g_httpServer.sendHeader("Location", "http://192.168.4.1/", true);
            g_httpServer.send(302, "text/plain", "");
        } else {
            g_httpServer.send(404, "text/plain", "Not found");
        }
    });
    g_httpServer.begin();
    g_httpStarted = true;
}

static void startSetupAp(const char* reason) {
    g_apModeActive  = true;
    g_apIdleSinceMs = millis();

    WiFi.disconnect(true);
    delay(100);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(SETUP_AP_SSID);

    ensureHttpServerStarted();
    Serial.printf("[%8lu ms] [WIFI] Setup SoftAP \"%s\" started at http://%s/ (reason: %s)\n",
                  (unsigned long)millis(),
                  SETUP_AP_SSID,
                  WiFi.softAPIP().toString().c_str(),
                  reason);
}

static void startNetworkServicesIfReady() {
    if (g_netServicesReady || WiFi.status() != WL_CONNECTED) return;

    Serial.printf("[%8lu ms] [WIFI] Connected! IP=%s RSSI=%d dBm\n",
                  (unsigned long)millis(),
                  WiFi.localIP().toString().c_str(),
                  WiFi.RSSI());

    if (MDNS.begin("openclick-bridge")) {
        if (obcEnabled()) {
            MDNS.addService("openbikecontrol", "tcp", OBC_TCP_PORT);
            MDNS.addServiceTxt("openbikecontrol", "tcp", "version", "1");
            MDNS.addServiceTxt("openbikecontrol", "tcp", "id", (const char*)g_deviceId);
            MDNS.addServiceTxt("openbikecontrol", "tcp", "name", "OpenClick Bridge");
            MDNS.addServiceTxt("openbikecontrol", "tcp", "service-uuids", "d273f680-d548-419d-b9d1-fa0472345229");
            MDNS.addServiceTxt("openbikecontrol", "tcp", "manufacturer", "openclick-bridge");
            MDNS.addServiceTxt("openbikecontrol", "tcp", "model", "ESP32-S3 OpenBikeControl Bridge");
        }
        MDNS.addService("http", "tcp", HTTP_PORT);
        Serial.printf("[%8lu ms] [MDNS] Advertising openclick-bridge.local (_http._tcp:%u%s)\n",
                      (unsigned long)millis(), HTTP_PORT,
                      obcEnabled() ? " & _openbikecontrol._tcp:36867" : "");
    } else {
        Serial.printf("[%8lu ms] [MDNS] MDNS.begin failed\n", (unsigned long)millis());
    }

    if (obcEnabled()) {
        g_obcServer.begin();
        g_obcServer.setNoDelay(true);
        Serial.printf("[%8lu ms] [OBC] TCP server listening on port %u\n",
                      (unsigned long)millis(), OBC_TCP_PORT);
    }

    ensureHttpServerStarted();
    Serial.printf("[%8lu ms] [HTTP] Web UI listening on http://%s/ (http://openclick-bridge.local/)\n",
                  (unsigned long)millis(), WiFi.localIP().toString().c_str());

    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com", "time.google.com");
    Serial.println("[NTP] SNTP time sync started for Zwift TLS verification");

    g_netServicesReady = true;
}

// ---------------- Arduino Setup & Loop ----------------
void setup() {
    Serial.begin(115200);
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0 < 2000)) {
        delay(10);
    }
    delay(150);

    uint8_t baseMac[6] = {};
    esp_efuse_mac_get_default(baseMac);
    snprintf(g_deviceId, sizeof(g_deviceId), "openclick-bridge-%02x%02x", baseMac[4], baseMac[5]);

    const esp_partition_t* runPart = esp_ota_get_running_partition();

    Serial.println();
    Serial.println("============================================================");
    Serial.printf("  OpenClick Bridge %s (Universal Dual-BLE + OBC/HID + OTA)\n", FW_VERSION);
    Serial.println("============================================================");
    Serial.printf("Device ID: %s | Partition: %s | MAC: %02x:%02x:%02x:%02x:%02x:%02x\n",
                  g_deviceId,
                  runPart ? runPart->label : "?",
                  baseMac[0], baseMac[1], baseMac[2], baseMac[3], baseMac[4], baseMac[5]);

    g_pucks[0].slotIdx      = 0;
    g_pucks[0].expectedType = TYPE_CLICK_V2_LEFT;
    g_pucks[0].sideName     = "L";
    g_pucks[1].slotIdx      = 1;
    g_pucks[1].expectedType = TYPE_CLICK_V2_RIGHT;
    g_pucks[1].sideName     = "R";

    loadConfig();
    if (g_ledEnabled && g_ledPin >= 0) {
        setLed(20, 20, 20);  // Brief white on power-up using configured GPIO & color order
    }
    updateLed(millis());
    for (size_t i = 0; i < 2; ++i) {
        g_pucks[i].slotResumeAtMs = 0;
        resetSlotFields(g_pucks[i], slotEnabled(i) ? BleState::SCANNING : BleState::SLOT_OFF);
    }

    g_rxQueue = xQueueCreate(48, sizeof(RxFrame));
    g_lastActivityMs = millis();

    // Wi-Fi STA setup (KEEP WiFi.setSleep(true) for Wi-Fi + Dual-BLE coexistence!)
    if (g_wifiSsid[0] == '\0') {
        if (obcEnabled()) {
            startSetupAp("no Wi-Fi credentials in NVS");
        } else {
            Serial.println("[WIFI] HID-only mode with no saved Wi-Fi; running standalone BLE HID");
        }
    } else {
        WiFi.mode(WIFI_STA);
        WiFi.setSleep(true);
        WiFi.setHostname("openclick-bridge");
        WiFi.setAutoReconnect(true);
        Serial.printf("[%8lu ms] [WIFI] Connecting to SSID \"%s\"...\n", (unsigned long)millis(), g_wifiSsid);
        WiFi.begin(g_wifiSsid, g_wifiPass);

        uint32_t waitLimitMs = obcEnabled() ? WIFI_BOOT_TIMEOUT_MS : 10000UL;
        uint32_t wifiWaitStart = millis();
        while (WiFi.status() != WL_CONNECTED && (millis() - wifiWaitStart < waitLimitMs)) {
            updateLed(millis());
            delay(100);
        }
        if (WiFi.status() == WL_CONNECTED) {
            startNetworkServicesIfReady();
        } else if (obcEnabled()) {
            startSetupAp("STA connect timeout (20s)");
        } else {
            Serial.println("[WIFI] STA offline in HID-only mode; continuing standalone BLE HID");
        }
    }

    // NimBLE setup (skip during SoftAP provisioning to conserve RAM and avoid 2.4 GHz AP interference)
    if (!g_apModeActive) {
        zwiftInit();
        NimBLEDevice::init(hidEnabled() ? "OpenClick Keyboard" : "");
        NimBLEDevice::setPower(9);

        if (hidEnabled()) {
            initBleHidKeyboard();
        }

        g_pScan = NimBLEDevice::getScan();
        g_pScan->setScanCallbacks(&g_scanCallbacks, false);
        g_pScan->setActiveScan(true);
        g_pScan->setInterval(60);
        g_pScan->setWindow(30);
        g_pScan->setMaxResults(0);

        Serial.printf("[%8lu ms] [BLE] Initial out=%s mode=%s ka=%d rst=%d led=%d(pin=%d,%s) idle_slp=%um ride_slp=%d\n",
                      (unsigned long)millis(),
                      outputModeStr(g_outputMode),
                      targetModeStr(g_targetMode),
                      g_kaEnabled ? 1 : 0,
                      g_leftAutoReset ? 1 : 0,
                      g_ledEnabled ? 1 : 0,
                      (int)g_ledPin,
                      ledOrderName(g_ledOrder),
                      (unsigned)g_idleSleepMin,
                      g_rideLinkedSleep ? 1 : 0);
    }
}

void loop() {
    uint32_t nowMs = millis();
    updateLed(nowMs);

    if (g_apModeActive) {
        if (g_httpStarted) {
            g_httpServer.handleClient();
        }
        if (!g_otaInProgress && g_wifiSsid[0] != '\0') {
            if (WiFi.softAPgetStationNum() > 0) {
                g_apIdleSinceMs = nowMs;
            } else if (nowMs - g_apIdleSinceMs >= AP_IDLE_RETRY_MS) {
                Serial.printf("[%8lu ms] [WIFI] Setup AP idle 5m; rebooting to retry saved SSID \"%s\"...\n",
                              (unsigned long)nowMs, g_wifiSsid);
                delay(100);
                ESP.restart();
            }
        }
        delay(5);
        return;
    }

    if (g_wifiSsid[0] != '\0') {
        if (WiFi.status() == WL_CONNECTED) {
            g_wifiDownSinceMs     = 0;
            g_lastWifiHardResetMs = 0;
            startNetworkServicesIfReady();
        } else if (obcEnabled()) {
            if (g_wifiDownSinceMs == 0) {
                g_wifiDownSinceMs = nowMs;
            }
            uint32_t downMs = nowMs - g_wifiDownSinceMs;
            if (downMs >= WIFI_REBOOT_OFFLINE_MS) {
                Serial.printf("[%8lu ms] [WIFI] Offline >5 min; rebooting cleanly...\n", (unsigned long)nowMs);
                delay(100);
                ESP.restart();
            } else if (downMs >= WIFI_HARD_RESET_MS &&
                       (g_lastWifiHardResetMs == 0 || (nowMs - g_lastWifiHardResetMs >= WIFI_HARD_RESET_MS))) {
                g_lastWifiHardResetMs = nowMs;
                g_lastWifiCheckMs     = nowMs;
                Serial.printf("[%8lu ms] [WIFI] Offline >60s; forcing clean WiFi.disconnect(true) + reconnect\n",
                              (unsigned long)nowMs);
                WiFi.disconnect(true);
                delay(100);
                WiFi.mode(WIFI_STA);
                WiFi.setSleep(true);
                WiFi.setHostname("openclick-bridge");
                WiFi.begin(g_wifiSsid, g_wifiPass);
            } else if (nowMs - g_lastWifiCheckMs >= WIFI_RETRY_MS) {
                g_lastWifiCheckMs = nowMs;
                Serial.printf("[%8lu ms] [WIFI] Reconnecting to \"%s\"...\n", (unsigned long)nowMs, g_wifiSsid);
                WiFi.reconnect();
            }
        } else if (nowMs - g_lastWifiCheckMs >= 30000UL) {
            // In HID-only mode, retry gently in the background and never reboot mid-ride
            g_lastWifiCheckMs = nowMs;
            WiFi.reconnect();
        }
    }

    if (g_httpStarted) {
        g_httpServer.handleClient();
    }
    if (g_netServicesReady && obcEnabled()) {
        pollObcServer();
    }

    if (g_otaInProgress) {
        delay(2);
        return;
    }

    if (g_hidLogConnect) {
        g_hidLogConnect = false;
        Serial.printf("[%8lu ms] [HID] Host connected: %s (hosts=%u; pausing central scan 6s for pairing)\n",
                      (unsigned long)nowMs, g_hidPeerMac, (unsigned)g_hidConnCount);
    }
    if (g_hidLogAuth) {
        g_hidLogAuth = false;
        Serial.printf("[%8lu ms] [HID] Auth complete (encrypted=%d, peer=%s)\n",
                      (unsigned long)nowMs, g_hidAuthEncrypted ? 1 : 0, g_hidPeerMac);
    }
    if (g_hidLogDisconnect) {
        g_hidLogDisconnect = false;
        Serial.printf("[%8lu ms] [HID] Host disconnected (reason=%d, hosts=%u)\n",
                      (unsigned long)nowMs, g_hidLastDiscReason, (unsigned)g_hidConnCount);
    }
    if (g_hidStopScanReq) {
        g_hidStopScanReq = false;
        if (g_pScan && g_pScan->isScanning()) {
            g_pScan->stop();
        }
        g_scanIsContinuous = false;
        g_scanModeLabel    = "HID_PAIRING";
    }

    bool hidPairing = isHidPairingPauseActive(nowMs);
    drainBleQueue();

    uint8_t dlockReply[3 + ZWIFT_MAX_REPLY_BODY];
    size_t  dlockReplyLen = 0;
    if (zwiftTakePendingReply(dlockReply, sizeof(dlockReply), &dlockReplyLen) && dlockReplyLen > 0) {
        PuckSlot& left = g_pucks[0];
        if (left.state == BleState::CONNECTED && left.chrSyncRx) {
            bool ok = left.chrSyncRx->writeValue(dlockReply, dlockReplyLen, false);
            Serial.printf("[%8lu ms] [BLE-L] [UNLOCK] Wrote D-Lock reply (%u B) -> 0003 ok=%d\n",
                          (unsigned long)nowMs, (unsigned)dlockReplyLen, ok ? 1 : 0);
        }
    }

    if (!g_blePaused) {
        for (size_t i = 0; i < 2; ++i) {
            PuckSlot& p = g_pucks[i];
            if (!slotEnabled(i) || p.slotResumeAtMs != 0) continue;

            if (!hidPairing && p.state == BleState::SCANNING && p.found) {
                if (!connectAndHandshakeSlot(p)) {
                    cleanupSlot(p, "connect/handshake failed", false);
                }
            } else if (p.state == BleState::CONNECTED) {
                if (p.disconnected || (p.client && !p.client->isConnected())) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "BLE disconnected (reason=%d)", p.disconnectReason);
                    cleanupSlot(p, msg, false);
                } else {
                    if (i == 0 && g_leftAutoReset && !hidPairing && !anyLeftButtonHeld()) {
                        bool withinActiveWindow = (activeOutputClientCount() > 0) ||
                                                  (nowMs > g_lastActivityMs && (nowMs - g_lastActivityMs < AUTO_RESET_MAX_IDLE_MS));
                        if (withinActiveWindow &&
                            p.connectedAtMs > 0 && nowMs > p.connectedAtMs &&
                            (nowMs - p.connectedAtMs >= LEFT_PERIODIC_RESET_MS) &&
                            (p.lastResetSentMs == 0 || (nowMs - p.lastResetSentMs >= 10000UL))) {
                            p.lastResetSentMs = nowMs;
                            if (p.chrSyncRx && p.chrSyncRx->writeValue(POD_RESET_BYTE, sizeof(POD_RESET_BYTE), false)) {
                                p.pendingAutoResetReconnect = true;
                                p.fastReconnectUntilMs      = nowMs + FAST_RECONNECT_TIMEOUT_MS;
                                p.autoResetsSent++;
                                Serial.printf("[%8lu ms] [BLE-L] [AUTO-RESET] 28s periodic -> sent 0x18 (total=%lu)\n",
                                              (unsigned long)nowMs, (unsigned long)p.autoResetsSent);
                            }
                        }
                    }
                    if (g_kaEnabled && (nowMs - p.lastKeepAliveMs >= KEEPALIVE_INTERVAL_MS)) {
                        p.lastKeepAliveMs = nowMs;
                        const uint8_t* kaBytes = (i == 0 && zwiftReady()) ? RIDE_ON_BYTES : POST_HANDSHAKE_BYTES;
                        size_t         kaLen   = (i == 0 && zwiftReady()) ? sizeof(RIDE_ON_BYTES) : sizeof(POST_HANDSHAKE_BYTES);
                        if (p.chrSyncRx && p.chrSyncRx->writeValue(kaBytes, kaLen, false)) {
                            p.keepAlivesSent++;
                        }
                    }
                }
            } else if (p.state == BleState::RECONNECT_WAIT) {
                if ((int32_t)(nowMs - p.reconnectAtMs) >= 0) {
                    resetSlotFields(p, BleState::SCANNING, p.pendingAutoResetReconnect);
                }
            }
        }
    }

    nowMs = millis();
    manageAutoSleep(nowMs);
    manageBleScanning(nowMs);

    if (nowMs - g_lastStatusLogMs >= 15000) {
        g_lastStatusLogMs = nowMs;
        Serial.printf("[%8lu ms] [STATUS] wifi=%s out=%s mode=%s scan=%s paused=%d L=%s(%d%%,btn=%lu,rx=%lu) R=%s(%d%%,btn=%lu,rx=%lu) obc=%u/%lu hid=%u/%lu\n",
                      (unsigned long)nowMs,
                      (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString().c_str() : "DOWN",
                      outputModeStr(g_outputMode),
                      targetModeStr(g_targetMode),
                      g_scanModeLabel,
                      g_blePaused ? 1 : 0,
                      bleStateStr(g_pucks[0].state), (int)g_pucks[0].battery,
                      (unsigned long)g_pucks[0].btnFrames, (unsigned long)g_pucks[0].rxFrames,
                      bleStateStr(g_pucks[1].state), (int)g_pucks[1].battery,
                      (unsigned long)g_pucks[1].btnFrames, (unsigned long)g_pucks[1].rxFrames,
                      (unsigned)activeObcClientCount(),
                      (unsigned long)g_obcPacketsSent,
                      (unsigned)g_hidConnCount,
                      (unsigned long)g_hidPacketsSent);
    }

    delay(5);
}
