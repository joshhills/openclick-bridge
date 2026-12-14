# OpenClick Bridge (`v1.0.0`)

Standalone, wall-powered ESP32-S3 firmware that bridges wireless handlebar shifters over BLE directly to MyWhoosh via OpenBikeControl over Wi-Fi—with zero host computer, zero companion login/unlock, and zero subscription apps.

> *"Independent open-source firmware for interoperability with OpenBikeControl. Not affiliated with, endorsed by, or sponsored by Zwift, Inc. or MyWhoosh. Contains no proprietary keys, firmware images, or copyrighted assets."*

---

## Features

- **Concurrent Dual-BLE:** Connects simultaneously to Left (`0x0B`) and Right (`0x0A`) Zwift Click v2 controllers via `NimBLE-Arduino` v2.6.0 (no bonding), using **Per-Puck Bit Ownership** (`0x0F0F` / `0xF0F0`) to eliminate 100–200 ms cross-puck relay double-shifts, with seamless single-puck fallback.
- **OpenBikeControl over Wi-Fi:** Advertises `_openbikecontrol._tcp` (`36867`) and `_http._tcp` (`80`) via mDNS (`openclick-bridge.local`), handling both `0x00` heartbeat pings and post-`AppInfo` status handshakes.
- **Smart Coin-Cell Battery Protection:** Idle auto-sleep (default `10 min`) + Ride-Linked Sleep (`60 s` after the OpenBikeControl app disconnects) with a **3.5-minute BLE scan cooldown (`210 s`)** so controllers enter micro-amp deep sleep instead of being kept awake by wall power.
- **Wi-Fi Watchdog:** Forces a clean `WiFi.disconnect(true)` + reconnect after `60 s` offline and reboots cleanly after `5 min` offline.
- **Embedded Web UI (`http://openclick-bridge.local/`):**
  - Live interactive **Handlebar Controller View** (real-time press highlight + click-to-test).
  - Left & Right puck cards with battery %, low-battery warnings (`<= 20%`), uptime, and puck `FW / HW` revisions (`0x2A26` / `0x2A27`).
  - NVS-persisted button mapping, presets (`Default`, `Swap +/-`, `Right Emergency`), **Board LED On/Off** toggle, manual **Sleep / Pause / Resume** controls, client-side **GitHub Release Update Check**, and **Browser Wi-Fi OTA (`/update`)**.

---

## Quick Start

1. **Configure Wi-Fi credentials** (git-ignored):
   ```sh
   cp firmware/secrets.example.h firmware/secrets.h
   # Set WIFI_SSID (2.4 GHz) and WIFI_PASSWORD in firmware/secrets.h
   ```
2. **Compile & flash to an ESP32-S3** (tested on Waveshare ESP32-S3-Zero, `esp32:esp32` `3.2.0`, `NimBLE-Arduino` `2.6.0`):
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
3. **Ride & Update:**
   - Power the ESP32-S3 via USB, wake the shifters, and select **OpenClick Bridge** under **Connections → OpenBikeControl** in MyWhoosh.
   - Open `http://openclick-bridge.local/` to view telemetry, remap buttons, click **Check for Updates** (queries `joshhills/openclick-bridge` releases in-browser), or flash future `.bin` builds via `/update`.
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
gh attestation verify openclick-bridge-v1.0.0-esp32s3.bin --repo joshhills/openclick-bridge
```

---

## Credits

Built on protocol discoveries and open-source work from:
- **[tusharpandey13/whoosh-connect](https://github.com/tusharpandey13/whoosh-connect)**
- **BikeControl**
- **clickbridge**
- **zwoosh**
- **OpenBikeControl**

---

## License

MIT — see [LICENSE](LICENSE).
