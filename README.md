# OpenClick Bridge (`v1.0.0`)

Standalone, wall-powered **ESP32-S3-Zero** firmware that bridges **Zwift Click v2** handlebar controllers over Bluetooth Low Energy directly to **MyWhoosh** (or any OpenBikeControl-compatible app) over Wi-Fi—with zero host computer, zero official companion login/unlock, and zero subscription apps.

> **Disclaimer:** OpenClick Bridge is an independent open-source project and is **not affiliated with, endorsed by, or supported by Zwift, Inc. or MyWhoosh**. All product names and trademarks belong to their respective owners.

---

## Features

- **Concurrent Dual-BLE:** Connects simultaneously to both the **Left (`0x0B`)** and **Right (`0x0A`)** Click v2 pucks via `NimBLE-Arduino` v2.6.0 (no bonding), using **Per-Puck Bit Ownership** (`0x0F0F` Left / `0xF0F0` Right) to eliminate 100–200 ms cross-puck relay double-shifts, and seamlessly falling back to single-puck relay if Right disconnects.
- **OpenBikeControl over Wi-Fi:** Advertises `_openbikecontrol._tcp` (`port 36867`) and `_http._tcp` (`port 80`) via mDNS (`openclick-bridge.local`), handling both MyWhoosh's `0x00` heartbeat pings and post-`AppInfo` status handshakes.
- **Smart Coin-Cell Battery Protection:**
  - Configurable **Idle Auto-Sleep** (default `10 min`) and **Ride-Linked Sleep** (`60 s` after the OpenBikeControl app closes).
  - Holds BLE scanning quiet for a **3.5-minute cooldown (`210 s`)** after disconnecting so Click v2 controllers finish their ~2-minute advertising tail and enter micro-amp deep sleep instead of being trapped awake by wall power.
  - Auto-resumes immediately when MyWhoosh reconnects or after cooldown ends.
- **Wi-Fi Watchdog:** Forces a clean `WiFi.disconnect(true)` + reconnect after `60 s` offline and performs a clean reboot after `5 min` offline.
- **Embedded Web UI (`http://openclick-bridge.local/`):**
  - Live interactive **Handlebar Controller View** (real-time button press highlighting + click-to-test).
  - Independent Left & Right puck cards showing battery %, low-battery warnings (`<= 20%`), uptime, and puck firmware/hardware revisions (`0x2A26` / `0x2A27`).
  - NVS-persisted button mapping editor, one-click mapping presets (`Default`, `Swap +/-`, `Right Emergency`), **Board LED On/Off** toggle, and manual **Sleep / Pause / Resume** controls.
  - **Browser Wi-Fi OTA Updates (`POST /update` and `/api/ota`):** Dual 2 MB OTA app slots (`PartitionScheme=no_fs`).

---

## Repository Structure

```text
.
├── firmware/
│   ├── 01_ble_sniffer/            # Milestone 1: BLE 0x094A advertisement discovery
│   ├── 02_ble_click_handshake/    # Milestone 2/2.5: GATT handshake, button decode & probes
│   ├── 03_obc_wifi_bridge/        # Milestone 3/4 (v1.0.0): Production Dual-BLE + OBC + Web UI
│   │   ├── 03_obc_wifi_bridge.ino
│   │   └── web_ui.h
│   └── secrets.example.h          # Copy to firmware/secrets.h (git-ignored)
├── tools/
│   ├── mock_obc_client.py         # Mac-only stdlib OpenBikeControl + mDNS test harness
│   └── serial_read.py             # Minimal stdlib USB CDC serial capture helper
├── docs/
│   └── PROTOCOL_NOTES.md          # Empirical Click v2 BLE & OpenBikeControl protocol notes
├── dist/                          # Credential-free release .bin (git-ignored)
├── LAB_LOG.md                     # Milestone-by-milestone HIL engineering log
└── LICENSE                        # MIT License
```

---

## Hardware & Build Requirements

- **Board:** Waveshare ESP32-S3-Zero (`ESP32-S3 QFN56`, 4 MB Flash, 2 MB QSPI PSRAM, WS2812 RGB LED on `GPIO21` in `LED_COLOR_ORDER_RGB`).
- **Arduino ESP32 Core:** `esp32:esp32` `3.2.0`
- **Library:** `NimBLE-Arduino` `2.6.0`
- **Board FQBN (Dual OTA):**
  ```text
  esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=4M,PartitionScheme=no_fs,PSRAM=enabled
  ```

### Quick Start (USB Build & Flash)

1. **Configure 2.4 GHz Wi-Fi credentials** (kept local and git-ignored):
   ```sh
   cp firmware/secrets.example.h firmware/secrets.h
   # Edit firmware/secrets.h with your 2.4 GHz SSID and password
   ```
2. **Compile & flash via `arduino-cli`** (adjust the port for your system):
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
3. **Verify at your desk (macOS):**
   ```sh
   python3 tools/mock_obc_client.py
   ```
   Open **`http://openclick-bridge.local/`** in your browser, wake your Click v2 controllers (`-` / `+`), and verify live button highlights and virtual gear changes.
4. **Ride with MyWhoosh:**
   - Power the ESP32-S3-Zero from any USB wall adapter near your trainer.
   - Wake your Click v2 pucks (`-` / `+`), open **MyWhoosh -> Connections -> OpenBikeControl**, and select **`OpenClick Bridge`**.

### Browser OTA Updates (`/update`)

Once flashed once over USB with `PartitionScheme=no_fs`, future updates can be flashed directly from the Web UI under **Firmware & Browser OTA Update**, or via `curl`:
```sh
curl -F "firmware=@build/03_obc_wifi_bridge/03_obc_wifi_bridge.ino.bin" http://openclick-bridge.local/update
```
*(Note: Any release binary exported to `dist/openclick-bridge-v1.0.0-esp32s3.bin` is compiled with placeholder `YOUR_WIFI_SSID` / `YOUR_WIFI_PASSWORD` credentials for clean inspection/reference; compile locally with your `firmware/secrets.h` to retain Wi-Fi connectivity.)*

---

## Credits & Acknowledgements

This project builds on protocol reverse-engineering and open-source discoveries from:
- **[tusharpandey13/whoosh-connect](https://github.com/tusharpandey13/whoosh-connect)** — Zwift Click v2 BLE handshake (`RideOn` + `ff 04 00`), D-Lock challenge bypass findings, and MyWhoosh OpenBikeControl ping/post-`AppInfo` fixes.
- **BikeControl** — Zwift FC82 UUIDs, active-low bitmask definitions, and OpenBikeControl protocol specs.
- **clickbridge** & **zwoosh** — Earlier community Click BLE investigations.
- **OpenBikeControl** — Open standard for indoor cycling controller discovery and messaging (`_openbikecontrol._tcp`).

---

## License

MIT — see [LICENSE](LICENSE).
