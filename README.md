# OpenClick Bridge (`v1.1.1`)

Standalone, wall-powered ESP32-S3 firmware that bridges Zwift Click v2 wireless handlebar shifters over BLE to indoor cycling apps and desktop platforms—over **Wi-Fi (OpenBikeControl)** and/or **Bluetooth Keyboard (BLE HID)**—with zero host computer and zero paid third-party bridge apps.

> *"Independent open-source firmware for interoperability with OpenBikeControl and standard Bluetooth HID keyboards. Not affiliated with, endorsed by, or sponsored by Zwift, Inc. or MyWhoosh. Contains no proprietary keys, firmware images, or copyrighted assets."*

---

## Compatibility

- **Apps (OpenBikeControl over Wi-Fi):** Works natively with **MyWhoosh**, **TrainingPeaks Virtual**, **icTrainer**, and **25+ OpenBikeControl-compatible apps** (as well as **BikeControl**).
- **Apps (Bluetooth Keyboard / BLE HID mode):** Advertises as `OpenClick Keyboard` for **Zwift**, **Rouvy**, **Apple TV**, **iPad**, **Windows**, **macOS**, and **media players** (Spotify, YouTube, etc.)—even offline without Wi-Fi.
- **Hardware:** Runs on **any ESP32-S3 board** with `>= 4 MB` flash (Waveshare ESP32-S3-Zero, ESP32-S3-DevKitC, Seeed XIAO ESP32S3, Adafruit QT Py ESP32-S3, etc.) with configurable WS2812 RGB LED GPIO (`-1` to disable) and color order (`RGB`, `GRB`, etc.) in the Web UI.

## Click v2 FW `1.2.0` Left-Puck D-Lock Behavior

Empirical testing on Click v2 firmware `1.2.0` (`HW B.0`) proved an important hardware asymmetry between the two pucks:

- **Right Puck (`0x0A`) — No D-Lock, 100% Offline:** Never emits `ff 03` challenges and never mutes. When paired alongside the Left puck in **Dual Concurrent** mode, the Right puck stays connected indefinitely with zero dropouts and zero Zwift app involvement. (Solo `RIGHT_ONLY` drops after ~65 s idle.)
- **Left Puck (`0x0B`) — Time-Limited Cloud D-Lock:** Once its time-limited Zwift cloud unlock expires (hours after last connecting to the official Zwift app), the Left puck enters a short unauthenticated grace window (~35 s) on boot/connect before turning off its blue LED and muting `23 08` button reporting while staying BLE-connected.

**Three ways to ride cleanly:**
1. **Zero Zwift App, Zero Dropouts (Recommended Offline):** Keep **Dual Concurrent** BLE enabled so Left keeps Right awake, and click the **Right Emergency** preset to map shifting + steering onto the 5 D-Lock-free Right buttons (`+`, `Y`, `B`, `A`, `Z`).
2. **Full 10-Button Dual-Puck Shifting (No Blips):** Briefly wake the pucks near the free Zwift pairing screen (no subscription needed) before a ride to refresh the Left puck's cloud unlock, then close Zwift and ride normally on OpenClick Bridge. *(On-device Zwift D-Lock auto-unlock is planned for `v1.2.0`.)*
3. **Opt-In Periodic Left Reset (`0x18`):** Toggle **Periodic Left Reset (`0x18`, opt-in)** in the Web UI (disabled by default) to reboot a D-Lock-expired Left puck every 28 s (~4.5 s physical reboot blip per cycle) with zero Zwift account.

## Features

- **Concurrent Dual-BLE Shifters:** Connects simultaneously to Left (`0x0B`) and Right (`0x0A`) Click v2 controllers via `NimBLE-Arduino` v2.6.0 (no bonding), using **Per-Puck Bit Ownership** (`0x0F0F` / `0xF0F0`) to eliminate cross-puck relay double-shifts, plus opt-in `0x18` periodic reset.
- **Universal Output Modes (NVS-Persisted):** Switch between **OpenBikeControl (Wi-Fi)**, **Bluetooth Keyboard (BLE HID)**, or **Both (OBC + BLE HID)** simultaneously.
- **Per-Button Mapping & One-Click Presets:** Map each physical button to both an OpenBikeControl action and a BLE HID keystroke/media key, with presets for **MyWhoosh (OBC)**, **Zwift Keyboard (`+`/`-`)**, **Rouvy (`.`/`,`)**, **Media / Spotify**, **Swap +/-**, and **Right Emergency**.
- **Smart Coin-Cell Battery Protection:** Idle auto-sleep (default `10 min`) + Ride-Linked Sleep (`60 s` after clients disconnect) with a **3.5-minute BLE scan cooldown (`210 s`)** so controllers enter micro-amp deep sleep instead of being kept awake by wall power.
- **Zero-Compile Wi-Fi Provisioning & OTA:** Persistent NVS Wi-Fi credentials with automatic **`OpenClick-Setup`** SoftAP fallback (`http://192.168.4.1/`), **GitHub Release Update Check**, and **Browser Wi-Fi OTA (`/update`)**.

---

## Quick Start

### Option A: Zero-Compile Prebuilt Release (Recommended)

1. Download `openclick-bridge-v1.1.1-esp32s3-merged.bin` from [GitHub Releases](https://github.com/joshhills/openclick-bridge/releases) and flash it at offset `0x0`:
   ```sh
   esptool.py --chip esp32s3 --port /dev/cu.usbmodem101 write_flash 0x0 openclick-bridge-v1.1.1-esp32s3-merged.bin
   ```
   *(Already running OpenClick Bridge `no_fs`? Just upload `openclick-bridge-v1.1.1-esp32s3.bin` directly on `/update` in the Web UI—your NVS Wi-Fi credentials and button mappings are preserved.)*
2. Connect to the **`OpenClick-Setup`** Wi-Fi AP (LED blinks magenta), open `http://192.168.4.1/`, enter your 2.4 GHz Wi-Fi credentials, and click **Save Wi-Fi & Reboot**.
3. Open `http://openclick-bridge.local/` to choose your output mode (`OpenBikeControl`, `Bluetooth Keyboard (BLE HID)`, or `Both`), pick a preset, or configure your board's LED pin (`21` RGB for Waveshare S3-Zero, `48` GRB for DevKitC, `-1` if none).

### Option B: Build from Source (`arduino-cli`)

1. **Configure Wi-Fi credentials** (git-ignored; automatically seeded into NVS on first boot if non-placeholder):
   ```sh
   cp firmware/secrets.example.h firmware/secrets.h
   # Set WIFI_SSID (2.4 GHz) and WIFI_PASSWORD in firmware/secrets.h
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
3. **Ride:**
   - **OpenBikeControl:** Wake the shifters and select **OpenClick Bridge** under **Connections → OpenBikeControl** in MyWhoosh / icTrainer / TPV.
   - **BLE HID Keyboard:** Pair your device (iPad, Apple TV, Mac, PC) with **`OpenClick Keyboard`** over Bluetooth, choose a keyboard preset (Zwift / Rouvy / Media), and ride.
   - For desk testing without an iPad/trainer, run `python3 tools/mock_obc_client.py`.

See [docs/PROTOCOL_NOTES.md](docs/PROTOCOL_NOTES.md) for the distilled BLE and OpenBikeControl protocol findings.

---

## Verifying Release Binaries

Official `.bin` releases are built on GitHub Actions with `SHA256SUMS.txt` and SLSA build provenance attestations. After downloading a release binary and `SHA256SUMS.txt`:

```sh
# Verify SHA-256 checksum
shasum -a 256 -c SHA256SUMS.txt   # macOS
# sha256sum -c SHA256SUMS.txt     # Linux

# Verify GitHub SLSA build provenance attestation
gh attestation verify openclick-bridge-v1.1.1-esp32s3.bin --repo joshhills/openclick-bridge
gh attestation verify openclick-bridge-v1.1.1-esp32s3-merged.bin --repo joshhills/openclick-bridge
```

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
