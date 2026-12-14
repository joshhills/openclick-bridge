# OpenClick Bridge (`v1.2.0`)

Standalone, wall-powered ESP32-S3 firmware that bridges Zwift Click v2 wireless handlebar shifters over BLE to indoor cycling apps and desktop platforms—over **Wi-Fi (OpenBikeControl)** and/or **Bluetooth Keyboard (BLE HID)**—with zero host computer, zero paid third-party bridge apps, and optional **on-device Zwift D-Lock auto-unlock** directly on the ESP32-S3.

> *"Independent open-source firmware for interoperability with OpenBikeControl and standard Bluetooth HID keyboards. Not affiliated with, endorsed by, or sponsored by Zwift, Inc. or MyWhoosh. Contains no proprietary keys, firmware images, or copyrighted assets."*

---

## Architecture & Compatibility

```text
  Left Click (0x0B)  ──┐
  -  ◀ ▲ ▶ ▼           ├──BLE (No Bonding)──▶  ESP32-S3 OpenClick Bridge
  Right Click (0x0A) ──┘                          ├── Wi-Fi (TCP :36867 mDNS) ──▶ MyWhoosh / icTrainer / TPV
  +  Y A B Z                                      ├── BLE HID Keyboard          ──▶ Zwift / Rouvy / Apple TV / Mac / PC
                                                  ├── TLS :443 (Optional)       ──▶ Zwift D-Lock Auth (NVS token)
                                                  └── Web UI (HTTP :80)         ──▶ Live SVG, Config, Wi-Fi, OTA
```

- **OpenBikeControl over Wi-Fi (`_openbikecontrol._tcp:36867`):** Native support for **MyWhoosh**, **TrainingPeaks Virtual**, **icTrainer**, and **25+ OpenBikeControl-compatible apps** (plus **BikeControl**).
- **Bluetooth Keyboard (`OpenClick Keyboard` BLE HID):** Standard 6KRO keyboard + Consumer Control media keys for **Zwift**, **Rouvy**, **Apple TV**, **iPad**, **Windows**, **macOS**, and desktop/media apps (**Spotify**, **YouTube**)—works even offline with Wi-Fi disabled.
- **Hardware Support:** Runs on **any ESP32-S3 board** with `>= 4 MB` flash (Waveshare ESP32-S3-Zero, ESP32-S3-DevKitC, Seeed XIAO ESP32S3, Adafruit QT Py ESP32-S3, etc.) with NVS-configurable WS2812 RGB LED GPIO (`-1` to disable) and color order (`RGB`, `GRB`, `BGR`, `BRG`, `RBG`, `GBR`).

---

## Left-Puck D-Lock Options (`FW 1.2.0`)

Empirical testing on Click v2 firmware `1.2.0` (`HW B.0`) proved an asymmetry between the two pucks:
- **Right Puck (`0x0A`):** Has **no D-Lock** (`challenges=0`). Never mutes. Stays connected indefinitely in **Dual Concurrent** mode as long as Left is connected alongside it (solo `RIGHT_ONLY` drops after ~65 s idle).
- **Left Puck (`0x0B`):** Enforces Zwift's cloud ECDSA D-Lock (`ff 03` -> `23 B` signed reply). Once expired, it grants only a ~35 s post-boot grace window before muting `23 08` button reporting.

| Mode | Zwift Account Needed? | Left Puck (`-`, D-Pad) | Right Puck (`+`, `Y/A/B/Z`) | Continuity |
|---|---|---|---|---|
| **1. On-Device Auto-Unlock *(Recommended)*** | Optional free account (signed in once in Web UI) | **Unlocked natively** (`23 B` TLS reply) | Works natively | **Zero dropouts, zero blips, full 10 buttons** |
| **2. Offline Right-Puck-First** | **None** | Connected quietly as keep-alive anchor | **Zero D-Lock** (`Right Emergency` preset) | **Zero dropouts, zero blips, 5 right buttons** |
| **3. Opt-In Periodic Reset (`0x18`)** | **None** | Reboots Left every 28 s | Works uninterrupted | ~4.5 s physical reboot blip every ~28 s on Left |

> **What does "Sign Out / Clear Token" do?**  
> Clicking **Sign Out / Clear Token** immediately wipes the stored OAuth refresh token (`zwift_rt`) from NVS and stops the ESP32 from signing future `ff 03` challenges. Because Click v2 firmware caches a granted unlock in its own hardware timer (typically several hours), an **already-unlocked Left puck keeps working cleanly until that hardware timer naturally expires**; after expiry, it reverts to locked behavior (and Right continues unaffected).

---

## Features

- **Concurrent Dual-BLE & Per-Puck Ownership:** Slot 0 = Left (`0x0B`), Slot 1 = Right (`0x0A`), with duty-cycled background scanning (`2 s` every `8 s`) when one slot is empty and **Per-Puck Bit Ownership (`0x0F0F` / `0xF0F0`)** to eliminate `100–200 ms` cross-puck relay double-shifts.
- **On-Device Zwift D-Lock Solver (`v1.2.0`):** Dedicated 12 KB stack TLS worker (`Amazon Root CA 1` root verification + NTP clock sync) exchanges credentials once via Keycloak (`Zwift Game Client`), stores only the `refresh_token` in NVS, activates Left with Zwift's `RideOn 02 03` / `00 08 00` / `00 08 10` trio, signs `ff 03` challenges on `us-or-rly101.zwift.com`, and writes `ff 04 00 <23 B reply>`.
- **Live Controller View & Mapping Presets:** Interactive SVG handlebar tester with event-sequence pulse latching (`/api/live?since=seq`) so rapid taps never vanish, plus per-button OBC + BLE HID mappings and presets (**MyWhoosh (OBC)**, **Zwift Keyboard**, **Rouvy**, **Media / Spotify**, **Swap +/-**, **Right Emergency**).
- **Smart Coin-Cell Battery Protection:** Configurable Idle Auto-Sleep (`10 min` default) + Ride-Linked Sleep (`60 s` after clients disconnect) with a **3.5-minute BLE scan cooldown (`210 s`)** so controllers finish their advertising tail and enter micro-amp deep sleep instead of being kept awake by wall power.
- **Zero-Compile Provisioning & Browser OTA:** Persistent NVS Wi-Fi credentials with automatic **`OpenClick-Setup`** SoftAP fallback (`http://192.168.4.1/`), client-side **GitHub Release Update Check**, and **Browser Wi-Fi OTA (`/update`)** on a dual-OTA `no_fs` 4 MB layout.

---

## Quick Start

### Option A: Zero-Compile Prebuilt Release (Recommended)

1. Download `openclick-bridge-v1.2.0-esp32s3-merged.bin` from [GitHub Releases](https://github.com/joshhills/openclick-bridge/releases) and flash it once at offset `0x0`:
   ```sh
   esptool.py --chip esp32s3 --port /dev/cu.usbmodem101 write_flash 0x0 openclick-bridge-v1.2.0-esp32s3-merged.bin
   ```
   *(Already running OpenClick Bridge `v1.0.0+`? Just upload `openclick-bridge-v1.2.0-esp32s3.bin` directly on `/update` in the Web UI—NVS Wi-Fi credentials, mappings, and tokens are preserved.)*
2. Connect to the **`OpenClick-Setup`** Wi-Fi AP (LED blinks magenta), open **`http://192.168.4.1/`**, enter your 2.4 GHz Wi-Fi credentials, and click **Save Wi-Fi & Reboot**.
3. Open **`http://openclick-bridge.local/`**:
   - *(Optional, for full 10-button Left+Right riding)* Under **Zwift Left-Puck Auto-Unlock (Optional)**, sign in once with a free Zwift account.
   - Configure your **Output Mode** (`OpenBikeControl`, `Bluetooth Keyboard`, or `Both`), **Preset**, and board **LED HW** pin (`21` RGB for Waveshare S3-Zero, `48` GRB for DevKitC, `-1` if none).
4. Wake both shifters (`-` and `+`) and connect your cycling app!

### Option B: Build from Source (`arduino-cli`)

1. **Configure Wi-Fi credentials** (git-ignored; automatically seeded into NVS on first boot if non-placeholder):
   ```sh
   cp firmware/secrets.example.h firmware/secrets.h
   # Edit firmware/secrets.h with your 2.4 GHz WIFI_SSID and WIFI_PASSWORD
   ```
2. **Compile & flash** (`esp32:esp32` `3.2.0`, `NimBLE-Arduino` `2.6.0`):
   ```sh
   arduino-cli compile \
     --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=4M,PartitionScheme=no_fs,PSRAM=enabled \
     --build-property "compiler.cpp.extra_flags=-I$(pwd)/firmware" \
     --build-path build/03_obc_wifi_bridge \
     firmware/03_obc_wifi_bridge

   arduino-cli upload \
     --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=4M,PartitionScheme=no_fs,PSRAM=enabled \
     --port /dev/cu.usbmodem101 \
     --input-dir build/03_obc_wifi_bridge
   ```
3. **Verify without a trainer/iPad:** Run `python3 tools/mock_obc_client.py` to test mDNS discovery, OpenBikeControl `AppInfo` handshake, `0x00` pings, and live shifting from your Mac.

---

## Board RGB LED Legend

| LED Color / Pattern | Meaning |
|---|---|
| **Slow Magenta Blink** | `OpenClick-Setup` Wi-Fi provisioning AP active (`http://192.168.4.1/`) |
| **White Blink** | Connecting / reconnecting to saved 2.4 GHz Wi-Fi |
| **Solid Blue** | Scanning BLE for Click v2 shifters |
| **Purple** | Connecting / completing BLE handshake |
| **Amber** | At least 1 puck connected, waiting for OpenBikeControl / BLE HID host |
| **Green** | Fully bridged (pucks connected + OBC app or BLE HID host active) |
| **Cyan Flash** | Button press transmitted |
| **Dark (Off)** | BLE paused / 3.5-min sleep cooldown active (or Board LED disabled in Web UI) |

---

## Security & Privacy

- **Verified TLS:** Zwift authentication (`secure.zwift.com` and `us-or-rly101.zwift.com`) validates server certificates against the pinned **`Amazon Root CA 1`** root certificate (`WiFiClientSecure::setCACert`) using SNTP clock sync—never `setInsecure()`.
- **Credential Hygiene:** Your Zwift password is never saved to flash and never logged to serial; login buffers are zeroed immediately after the OAuth grant. Only the OAuth `refresh_token` is stored in NVS (`zwift_rt`).
- **Transient Network Resilience:** Only explicit Keycloak rejections (`invalid_grant`, `invalid_client`, `unauthorized_client`) invalidate the stored refresh token; temporary Wi-Fi or 5xx outages preserve your session.

---

## Web HTTP API Reference (Port `80`)

| Endpoint | Method | Purpose |
|---|---|---|
| `/` | `GET` | Serves the single-page Web UI dashboard |
| `/api/live?since=<seq>` | `GET` | Fast JSON state (`held`, `pulse`, `lit`, `l`, `r`, `seq`) for SVG highlighting |
| `/api/status` | `GET` | Full JSON telemetry (Wi-Fi, Dual-BLE slots, OBC, HID, Zwift D-Lock, maps, events) |
| `/api/config` | `POST` | Persists `out_mode`, `mode`, `ka`, `left_rst`, `led`, `led_pin`, `led_order`, sleep timers, `gh_repo`, `obc_*`/`hid_*`, `preset` |
| `/api/wifi` | `POST` | Saves `ssid` / `pass` to NVS (or `clear=1` to reboot into `OpenClick-Setup`) |
| `/api/zwift_login` | `POST` | Exchanges `email` + `password` via Keycloak and reboots Left (`0x18`) if connected |
| `/api/zwift_logout` | `POST` | Clears `zwift_rt` from NVS and RAM |
| `/api/test_btn` | `POST` | Sends virtual button tap (`bit=<0..15>` or `obc=<id>`) |
| `/api/ble_reconnect` | `POST` | Force-reconnects `slot=0`, `slot=1`, or `slot=all` |
| `/api/ble_sleep` | `POST` | Enters 3.5-min cooldown (`cooldown`, `pause`, `resume`, or `slot_sleep`) |
| `/api/ble_reset` | `POST` | Sends hardware `0x18` reset to `slot=0` or `slot=1` |
| `/update` | `POST` | Multipart `.bin` firmware OTA upload with automatic reboot |

---

## Running Automated Tests

Pure protocol helpers (`protocol_helpers.h`) and host verification tools (`tools/mock_obc_client.py`) are covered by CI-enforced unit tests:

```sh
# C++17 native unit tests (varint, D-Lock challenge parsing, URL encode, JSON extraction, live pulse mask)
c++ -std=c++17 -Wall -Wextra -Werror tests/test_protocol_helpers.cpp -o /tmp/test_protocol_helpers
/tmp/test_protocol_helpers

# Python unit tests (OpenBikeControl framing & coalesced TCP buffer parser)
python3 -m unittest discover -s tests -v
```

---

## Verifying Release Binaries

Official `.bin` releases are built on GitHub Actions with `SHA256SUMS.txt` and SLSA build provenance attestations:

```sh
# Verify SHA-256 checksum
shasum -a 256 -c SHA256SUMS.txt   # macOS
# sha256sum -c SHA256SUMS.txt     # Linux

# Verify GitHub SLSA build provenance attestation
gh attestation verify openclick-bridge-v1.2.0-esp32s3.bin --repo joshhills/openclick-bridge
gh attestation verify openclick-bridge-v1.2.0-esp32s3-merged.bin --repo joshhills/openclick-bridge
```

See [docs/PROTOCOL_NOTES.md](docs/PROTOCOL_NOTES.md) for full protocol captures and [LAB_LOG.md](LAB_LOG.md) for the complete hardware-in-the-loop engineering log.

---

## Credits

Built on protocol discoveries and open-source work from:
- **[tusharpandey13/whoosh-connect](https://github.com/tusharpandey13/whoosh-connect)**
- **[thomaschampagne/zwiftboard](https://github.com/thomaschampagne/zwiftboard)**
- **BikeControl**
- **clickbridge**
- **zwoosh**
- **OpenBikeControl**

---

## License

MIT — see [LICENSE](LICENSE).
