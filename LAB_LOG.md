# Lab Notebook — OpenClick Bridge (`ESP32-S3-Zero`)

> **Disclaimer:** OpenClick Bridge is an independent open-source project and is not affiliated with, endorsed by, or supported by Zwift, Inc. or MyWhoosh. Specific hardware MACs, serial numbers, Wi-Fi SSIDs, and LAN IP addresses have been redacted for public version control.

## 1. Hardware & Toolchain Baseline

| Item | Verified Value |
|---|---|
| Target Board | Waveshare ESP32-S3-Zero (`ESP32-S3 QFN56` rev `v0.2`, 4MB Flash, 2MB QSPI PSRAM) |
| Board MAC | `aa:bb:cc:dd:ee:00` (redacted) |
| Serial Port | `/dev/cu.usbmodem101` (Hardware USB CDC) |
| Onboard RGB LED | WS2812 on `GPIO21` — **verified color order: `LED_COLOR_ORDER_RGB`** (default `GRB` rendered Amber as solid green and Green flash as red; use `rgbLedWriteOrdered(LED_PIN, LED_COLOR_ORDER_RGB, r, g, b)` from Milestone 3 onward) |
| Local Wi-Fi SSID | `<your-2.4ghz-ssid>` (credentials kept in git-ignored `firmware/secrets.h`) |
| Arduino CLI | `arduino-cli` `v1.6.0` |
| ESP32 Core | `esp32:esp32` `3.2.0` |
| BLE Library | `NimBLE-Arduino` `2.6.0` (v2.x API: `NimBLEScanCallbacks`, `start(ms)`) |
| Verified FQBN | `esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=4M,PartitionScheme=no_fs,PSRAM=enabled` (`No FS 4MB: 2MB APP x2` OTA slots `app0`/`app1`, `2,031,616` B each; NVS at `0x9000`) |

---

## 2. Reference Protocol Facts (Verified Against `tusharpandey13/whoosh-connect`)

See [docs/PROTOCOL_NOTES.md](docs/PROTOCOL_NOTES.md) for the distilled protocol specification. Key summary:
- **Zwift Click v2 BLE (`0x094A` / `0xFC82`):** No bonding; subscribe `0002` (notify) + `0004` (indicate), write `RideOn` (`52 69 64 65 4F 6E`) to `0003` (no-rsp), await `RideOn` echo on `0004`, write `ff 04 00` to `0003`. Ignore `ff 03` D-Lock challenges and `ff 05 00 ea/fa 05` frames (do not send `0x18` reset).
- **OpenBikeControl (`_openbikecontrol._tcp`, port `36867`):** Reply to `0x00` pings with `MSG_STATUS (0x02)` and re-send `MSG_STATUS` immediately after parsing `MSG_APP_INFO (0x04)`.

---

## 3. Milestone Log

### Milestone 1: `01_ble_sniffer` — Zwift Click v2 Advertisement Discovery
- **Goal:** Verify build/flash/serial pipeline on Waveshare ESP32-S3-Zero, confirm WS2812 LED on `GPIO21`, scan continuously for `0x094A` / `0xFC82` advertisements, and capture raw MAC, address type, RSSI, name, service UUIDs, and manufacturer payloads for both Left and Right Click v2 pucks.
- **Sketch:** `firmware/01_ble_sniffer/01_ble_sniffer.ino`
- **Build & Flash Verified:** Compiled cleanly (`576,942` bytes / 18% flash, `33,252` bytes / 10% RAM) and flashed via `arduino-cli` (`esptool v4.8.1`, `Hash of data verified`).
- **Baseline Serial Telemetry Verified (115200 USB CDC):**
  ```text
  [    5018 ms] [HEARTBEAT] scanning=1 total_ble_adv=172 zwift_hits=0
  [   10018 ms] [HEARTBEAT] scanning=1 total_ble_adv=385 zwift_hits=0
  [   15018 ms] [HEARTBEAT] scanning=1 total_ble_adv=535 zwift_hits=0
  [   20018 ms] [HEARTBEAT] scanning=1 total_ble_adv=660 zwift_hits=0
  ```
- **Status:** Verified & Complete.
- **Captured Hardware Bytes (MACs & IDs redacted):**
  - **Left puck (`0x0B`):** MAC `aa:bb:cc:dd:ee:01` (`RANDOM`), Name `"Zwift Click"`, Service `0xfc82`, Manufacturer Data `4A 09 0B <id_L>` (`type=CLICK_V2_LEFT(0x0B)`), RSSI `-47` to `-50` dBm, `conn=1`.
  - **Right puck (`0x0A`):** MAC `aa:bb:cc:dd:ee:02` (`RANDOM`), Name `"Zwift Click"`, Service `0xfc82`, Manufacturer Data `4A 09 0A <id_R>` (`type=CLICK_V2_RIGHT(0x0A)`), RSSI `-46` dBm, `conn=1`.
- **Engineering Observation:** Calling multiple `Serial.print` statements directly inside NimBLE's scan callback task caused intermittent USB CDC ring-buffer drops. From Milestone 2 onward, BLE callbacks enqueue frames into a FreeRTOS queue (`xQueueCreate`) and all `Serial` output happens from `loop()`.

---

### Milestone 2: `02_ble_click_handshake` — GATT Handshake & Button Decoding
- **Goal:** Connect without bonding to Click v2, read Device Info (`0x180A`) & Battery (`0x180F`), run the `RideOn` + `ff 04 00` handshake, decode LEB128 active-low button masks (`23 08 ...`), ignore `ff 03` D-Lock challenges, and observe `ff 05 00 ea/fa 05` behavior without `0x18` reset.
- **Sketch:** `firmware/02_ble_click_handshake/02_ble_click_handshake.ino`
- **Build & Flash Verified:** Compiled cleanly (`587,086` bytes / 18% flash, `32,556` bytes / 9% RAM).
- **Status:** Verified & Complete.
- **Captured Handshake & Device Telemetry (Left Puck `0x0B`):**
  - **Connection:** MAC `aa:bb:cc:dd:ee:01`, RSSI `-47` dBm, MTU `251`, no bonding.
  - **Device Info (`0x180A`):** Manufacturer `Zwift Inc`, Serial `0B-XXXXXXXXXXXX`, HW Rev `B.0`, FW Rev `1.2.0`.
  - **Battery (`0x180F` / `2A19`):** `100%`.
  - **Handshake:** Wrote `RideOn` (`52 69 64 65 4F 6E`) to `0003` -> echoed `RideOn` on `0004` in `100 ms` -> wrote `ff 04 00` to `0003`.
  - **D-Lock & Idle Window:** `challenges=1` ignored completely with zero disruption to buttons. Observed `FF 05 00 FA 05 ...` idle frames; staying connected without `0x18` reset allowed immediate subsequent button reporting (`SHIFT_R(+)` fired `750 ms` after a `FF 05 00 FA 05` frame).
  - **Dual-Puck Relay Verified on Left Puck (`0x0B`):**
    - Left puck buttons: `SHIFT_L(-)` (bit 8, `0xFEFF`), `DOWN` (bit 3, `0xFFF7`), `RIGHT` (bit 2, `0xFFF3` chorded with `DOWN`).
    - Right puck buttons relayed via Left puck: `SHIFT_R(+)` (bit 12, `0xEFFF`), `A` (bit 4, `0xFFEF`), `B` (bit 5, `0xFFDF`), `Y` (bit 6, `0xFFBF`).
- **LED Color Order Finding:** Coded Amber `(36,18,0)` rendered solid green and coded Green `(0,48,0)` flashed red, proving the Waveshare ESP32-S3-Zero WS2812 expects **`LED_COLOR_ORDER_RGB`** instead of `LED_COLOR_ORDER_GRB`.

---

### Milestone 2.5: Empirical Probing of Right Puck (`0x0A`) & 50s Keep-Alive (`0x0B`)
- **Experiment 1 Verified Findings (`RIGHT 0x0A` Alone, `aa:bb:cc:dd:ee:02`):**
  - Connected with `hs=RIDEON_STD` (`RideOn` + `ff 04 00`), `bat=100%`, Left puck asleep/untouched.
  - **Direct button emission confirmed:** Pressing `+`, `A`, `B`, `Z`, `Y` emitted `23 08` active-low masks directly from `0x0A` (`btn=57`, `dup=47` -> all 10 PRESS/RELEASE edges decoded cleanly).
  - **Zero D-Lock challenges & zero `ff 05 00` frames:** `chal=0`, `stop=0` across `80.3 s`.
  - **Idle radio sleep timeout:** At `dt_btn=65.8 s` (`dt_conn=80.3 s`), the Right puck powered down its radio and dropped the BLE link with `reason=520` (`0x0208` = NimBLE connection supervision timeout).
- **Experiment 2 (`LEFT 0x0B` Keep-Alive, `aa:bb:cc:dd:ee:01`):**
  - Connected continuously for `234.4 s` (`~4 minutes`) with `ka=FF0400` writing `ff 04 00` to `0003` every `25 s` (`dt_conn=28.1s, 53.1s, 78.1s, ...`, `ok=1`), zero disconnects.
  - Received 85-byte `ff 03` challenge at `dt_conn=7.9 s` (ignored).
  - Even after the Left puck's blue LED turned off and ~`185 s` of idle time, pressing **`-` on the Left puck ONCE** registered immediately on the **very first press** (`btn=12 dup=10`, PRESS + RELEASE decoded).
  - **Empirical Correction (Discovered Later in Cold-Puck Testing):** Both Milestone 2.5 Experiment 2 (`234 s`) and Milestone 3 (`533+ s`) occurred within a few hours of a prior official Zwift connection, while `LEFT (0x0B)` still held a valid time-limited Zwift cloud D-Lock unlock token. Once that token fully expired overnight (~14+ hours offline), `LEFT (0x0B)` muted `23 08` button reporting after its ~35 s post-boot grace window even with `25 s` `ff 04 00` keep-alives (whereas `RIGHT (0x0A)` stayed unmuted with `chal=0`). See Milestone 5.5 below.
- **Status:** Verified & Complete (with cold-D-Lock caveat noted).

---

### Milestone 3: `03_obc_wifi_bridge` — Standalone Wi-Fi + OpenBikeControl + Web UI Bridge
- **Sketch:** `firmware/03_obc_wifi_bridge/03_obc_wifi_bridge.ino`
- **Mac Test Harness:** `tools/mock_obc_client.py`
- **Build & Flash Verified:** Compiled cleanly (`1,171,318` bytes / 37% flash, `58,288` bytes / 17% RAM).
- **Network, mDNS & OBC Verification:**
  - Verified `_openbikecontrol._tcp:36867` & `_http._tcp:80` mDNS discovery via macOS `dns-sd`.
  - Verified `mock_obc_client.py` receiving `MSG_STATUS [INITIAL]`, `MSG_STATUS [POST_APPINFO (Fix #2 OK)]`, `MSG_STATUS [PING_REPLY (Fix #1 OK)]`, and live `MSG_BUTTONS` (`PRESS SHIFT_UP -> GEAR 13/30`, `RELEASE SHIFT_UP`).
  - Desk endurance test ran `533+ s` on `LEFT (0x0B)` (`keepalives=20`, `obc_pkts=34`).
- **Mock Client Bug Found & Fixed:** Rapid back-to-back 3-byte `MSG_BUTTONS` packets coalesced in one TCP `recv()` and mis-framed. Fixed `consume_obc_buttons()` in `tools/mock_obc_client.py` with boundary checks (`UNIT_OK`).
- **Status:** Verified & Complete.

---

### Milestone 3.5: Empirical Right-Puck Keep-Alive & Concurrent Dual-BLE
- **3.5a Empirical Findings (`RIGHT 0x0A` + `25 s ff 04 00` Keep-Alive & Dark-LED Adv):**
  - Switched running bridge to `RIGHT_ONLY (0x0A)` + `25 s` `ff 04 00` keep-alive (`170.6 s` after last press, both pucks' LEDs dark). `RIGHT (0x0A)` (`Serial 0A-YYYYYYYYYYYY`, FW `1.2.0`, HW `B.0`) was discovered in `385 ms` and connected.
  - Even with `25 s` `ff 04 00` keep-alives active (`ka=2`), `RIGHT (0x0A)` still powered down its radio and dropped with `reason=520` at **`dt_conn=62.7 s`**, matching Experiment 1 (`65.8 s` with `ka=OFF`).
  - Once `RIGHT (0x0A)` dropped (`~4 min` post-press), it emitted zero BLE advertisements across `56+ s` of scanning until physically pressed.
- **3.5b Concurrent Dual-BLE & Empirical Desk Findings:**
  - **Two Independent NimBLE Slots:** Slot 0 = `LEFT (0x0B)`, Slot 1 = `RIGHT (0x0A)`, with duty-cycled background scanning (`2.0 s` burst every `8.0 s` when 1 slot is empty) and independent `25 s` `ff 04 00` keep-alives.
  - **Right Stays Alive Past `101+ s` in Dual Mode:** While `LEFT` is kept awake alongside `RIGHT`, `RIGHT` also stayed connected past `101+ s` (`KeepAlives: 4`) with zero disconnects.
  - **100–200 ms Cross-Puck Relay Jitter & One-Way Asymmetry:** Click v2 relays `Right -> Left` internally (`Left -> Right` does not exist), and relayed copies arrive `100–200 ms` later, defeating a `50 ms` dedupe window.
  - **Fix Applied (`Per-Puck Bit Ownership`):** When both slots are `CONNECTED`, Slot 0 (`LEFT`) owns `0x0F0F` and Slot 1 (`RIGHT`) owns `0xF0F0` (with `25 ms` bounce guard). Ownership opens back to `0xFFFF` if either puck disconnects.
  - **Visual Controller Tester Added (`firmware/03_obc_wifi_bridge/web_ui.h` + `/api/live`):** Interactive inline SVG handlebar view with `120 ms` sequential polling and click-to-test.
  - **Mechanical D-Pad Observation:** Left puck D-pad is a rigid pivot rocker (`LEFT+RIGHT` and `UP+DOWN` cannot be held simultaneously; max 3 buttons held), whereas Right puck has 4 independent face buttons (all 5 buttons can be held simultaneously).
- **Status:** Verified & Complete.

---

### Milestone 4 (`v1.0.0`): Dual-OTA, Battery Auto-Sleep, Watchdog & Release Hygiene
- **Partition Upgrade (`PartitionScheme=no_fs`):** Switched from `huge_app` to `No FS 4MB` (`app0` + `app1` at `2,031,616` B each, NVS preserved at `0x9000`).
- **Smart Coin-Cell Battery Protection:**
  - **Idle Auto-Sleep (`idle_sleep_min`, default `10 min`)** + **Ride-Linked Sleep (`ride_sleep`, default `true`, `60 s` after OpenBikeControl app disconnects)**.
  - **3.5-Min Scan Cooldown (`210 s`):** Holds BLE scanning paused after disconnect so pucks finish their ~2-min advertising tail and enter micro-amp deep sleep instead of reconnecting; auto-resumes on app connect or cooldown expiry.
  - **Manual Controls:** Global `Sleep Pucks (3.5m)`, `Pause BLE`, `Resume BLE`, and per-puck `Disconnect / Sleep 3.5m`.
- **Wi-Fi Watchdog:** Forces `WiFi.disconnect(true)` + reconnect after `60 s` offline, and reboots cleanly after `5 min` offline.
- **QoL & UI Polish (`v1.0.0`):**
  - Neutral `OpenClick Bridge` (`openclick-bridge.local`) branding + MIT non-affiliation disclaimer.
  - `FW_VERSION` (`v1.0.0`) badge in Web UI header + explicit `FW x.y.z / HW x.y` (`0x2A26` / `0x2A27`) row on both Left & Right puck cards.
  - NVS-persisted **Board LED On/Off** toggle, **Low-Battery Warning** (`<= 20%`), **One-Click Mapping Presets** (`Default`, `Swap +/-`, `Right Emergency`), scrollable responsive tables, thickened handlebar SVG with green BLE-connected LED pills, and **Browser Wi-Fi OTA** (`POST /update` and `POST /api/ota`).
- **Verification & Release (`v1.0.0`):**
  - Caught & fixed `uint32_t` timestamp underflow in `manageAutoSleep()`.
  - Compiled cleanly at `1,204,962` B (`59%` of 2 MB OTA slot), `59,072` B RAM (`18%`).
  - Verified client-side GitHub Release update checker (`gh_repo` NVS setting defaulting to `joshhills/openclick-bridge`) and live `POST /update` OTA (`app0` -> `app1`), `GET /` (`200 OK`, `28,526 B`), `/api/status` (`fw_version: "v1.0.0"`, `ota_part: "app1"`, `mdns: "openclick-bridge.local"`), and `mock_obc_client.py` mDNS discovery + `AppInfo` + `0x00` ping replies.
  - Exported credential-free release binary `dist/openclick-bridge-v1.0.0-esp32s3.bin` (`YOUR_WIFI_SSID` placeholder verified).

---

### Milestone 5 (`v1.1.0` / `v1.1.1`): Universal Output Modes, Board-Agnostic LED & D-Lock Empirical Fixes
- **Plug-and-Play Wi-Fi & Prebuilt `.bin` (`v1.0.1`):** NVS `wifi_ssid` / `wifi_pass` persistence seeded from non-placeholder `secrets.h` + `OpenClick-Setup` (`192.168.4.1`) SoftAP fallback on empty NVS or `20 s` STA timeout.
- **Universal Outputs & Configurable Hardware (`v1.1.0`):**
  - NVS-persisted Output Mode: `OpenBikeControl (Wi-Fi)`, `Bluetooth Keyboard (BLE HID)` (`NimBLEHIDDevice` `OpenClick Keyboard` with 6KRO keyboard + Consumer media keys), or `Both`.
  - Configurable WS2812 LED GPIO (`-1` disabled or `0..48`) and color order (`RGB`, `GRB`, etc.).
- **D-Lock & Dual-Role Empirical Fixes (`v1.1.1`):**
  - **24/30/31-Byte `FF 05 00 FA/EA 05 <serial...>` Clarification:** Captured raw notifications proving `0x0B` emits 24–31 B vendor status frames starting with `FF 05 00 FA/EA 05` containing its serial—not idle-stop frames. Tightened stopped-frame detection to exact 5-byte `ff 05 00 ea 05` (`stopped: 0`).
  - **Left Puck (`0x0B`) D-Lock Mute & `0x18` Recovery Verified:** Tested `02 03` / `00 08 00` / `00 08 10` (replied on `0004` with `3E 08 02 10 05`, 75 B `3C 08 00 ...`, `3C 08 10`) and `0100 <- 02 02` (`false`), neither of which unmuted a D-Lock-expired `0x0B` (`2A` 24-byte heartbeats continued while `23 08` stayed muted). Writing a single `0x18` byte to `0003` cleanly rebooted `0x0B` (`reason=531`) and immediately restored `23 08` reporting for `160+ s` across presses before muting again once the blue LED turns off.
  - **Fix Implemented (`v1.1.1`):** Added opt-in (`left_auto_reset`, **OFF by default**) **28-second Periodic Left Reset (`0x18`, counting from `connectedAtMs`)** with `400 ms` fast reconnect, `FAST_RECONNECT` continuous scan even while `RIGHT` is connected, cached GATT handle reuse (`deleteAttributes = false`, skipping `0x180A`/`0x180F` reads) that preserves `g_lastActivityMs` (so Idle Auto-Sleep still powers down both pucks cleanly), manual `Reset (0x18)` UI button, and `HID_PAIRING` central scan pause (`6 s` / `1.2 s` post-auth) for smooth macOS pairing in `BOTH` mode.

---

### Milestone 5.5: Track 1 Cold-Puck BLE Probes (`04_ble_dlock_probe`)
- **Sketch:** `firmware/04_ble_dlock_probe/04_ble_dlock_probe.ino` (`591,778` B / `29%` OTA slot)
- **Test Baseline (`03_obc_wifi_bridge`, `LEFT_ONLY`, `ka=OFF`, `left_rst=OFF` after ~14h offline):**
  - Left puck (`0x0B`) connected cleanly, emitted `LEFT`/`RIGHT`/`UP`/`DOWN`/`SHIFT_L(-)` (`dt_conn=90–95 s`), then turned off its blue LED and stayed `CONNECTED` (`uptime_s=139`, `keepalives=0`, `challenges=2`, `stopped=0`) while ignoring subsequent presses — proving `25 s ff 04 00` keep-alives did not cause the mute.
- **Probe A — Full GATT Enumeration (`g`):** Enumerated all 5 services (`0x1800`, `0x1801`, `0x180A`, `0xFC82`, `0x180F`) and subscribed to all 7 Notify/Indicate characteristics (`2a05`, `0002`, `0004`, `0100`, `0101`, `0102`, `2a19`); no hidden services/characteristics exist.
- **Probe B — `0100`/`0101`/`0102` Sweep (`p`):** After mute, `0100`, `0101`, and `0102` accepted `02 02` and `00 09 00` via WNR (`ok=1`), rejected WR (`ok=0`), and sent zero replies.
- **Probe C — Plain Disconnect/Reconnect (`d`) & Live `0x2A` Diff Check:**
  - Plain BLE disconnect + `400 ms` reconnect (no `0x18`) reconnected in `~1.0 s` (`chal=0`), but stayed muted (`btn=0` across `136 s`).
  - Byte-level diff of `0x2A` confirmed only bytes 12–13 step (`2A 08 03 12 12 12 10 08 28 10 00 18 80 02 -> D8 04 ...`), while `22 05 FF FF FF FF 1F` remains invariant even when buttons are held while muted.
- **Probe E — Early `0100 <- 02 02` (`5:PRE_0202`) on Fresh `0x18` Boot:** Writing `02 02` (WNR) to `0100` immediately after `RideOn` elicited `[CHAR 0100] hex=[0A]` (`dt_conn=4.1 s`), confirming `0100` is active early in the session, yet `ff 03` (`len=85`, `f3_len=40`) still fired at `dt_conn=8.9 s`.
- **Probe D/F — `RideOn`-Only + `10 s RideOn` Keep-Alive (`2:RIDEON_ONLY` + `ka=RIDEON`):** Skipping `ff 04 00` produced the same `85 B` (`f3_len=40`) challenge at `dt_conn=8.6 s`; `10 s RideOn` elicited `RideOn` echoes on `0004` + `30 B FF 05 00 FA 05` frames every 10 s, but Left's blue LED still went dark and `btn=0` at `dt_conn=94.8 s`.
- **Conclusion:** Local BLE bypasses on a cold FW `1.2.0` Left puck (`0x0B`) are exhausted (`0x18` reboot has an unavoidable ~4.5 s physical MCU blackout). Right (`0x0A`) has zero D-Lock and stays alive indefinitely when Left is connected alongside it; Track 2 (`v1.2.0`) will add optional on-device Zwift D-Lock authentication (`/api/d-lock-service/device/authenticate`).

---

### Milestone 6 (`v1.2.0`): Optional On-Device Zwift D-Lock Auto-Unlock, Live UI Pulse Fix & Unit Tests
- **On-Device Zwift D-Lock TLS Module (`firmware/03_obc_wifi_bridge/zwift_dlock.h`):**
  - Pinned `Amazon Root CA 1` root certificate (`WiFiClientSecure::setCACert`) + SNTP `configTime(...)` verification (`ntp_synced`).
  - Dedicated 12 KB stack FreeRTOS worker (`zwiftTls` on Core 0) handling Keycloak OAuth (`secure.zwift.com`, `client_id="Zwift Game Client"`) and binary protobuf challenge signing (`us-or-rly101.zwift.com/api/d-lock-service/device/authenticate`), storing only `refresh_token` (`zwift_rt`) in NVS and zeroing password buffers immediately.
  - Wired `RideOn 02 03` -> `00 08 00` -> `00 08 10` activation on `LEFT (0x0B)` when signed in, `ff 03` -> `ff 04 00 <signed reply>` via `loop()`, and `RideOn` keep-alives (preventing empty `ff 04 00` races).
  - Added `/api/zwift_login`, `/api/zwift_logout`, `"zwift":{...}` telemetry in `/api/status`, and **Zwift Left-Puck Auto-Unlock (Optional)** card in `web_ui.h`.
- **Live Board Verification (`v1.2.0`):**
  - Compiled cleanly (`1,370,478` B / `67%` of 2 MB OTA slot, `60,536` B DRAM / `18%`), booted with `free_heap=153 KB` (`146 KB` under active Dual-BLE + HID + OBC).
  - Signed in via browser UI -> ESP32 solved `ff 03` on the first try with a **23-byte signed reply** -> `LEFT (0x0B)` stayed continuously unlocked (`uptime_s=308s`, `resets=0`) alongside `RIGHT (0x0A)` (`uptime_s=153s`, `254` dual-puck events, `deduped=86`), with `Sign Out / Clear Token` verified.
- **Set-and-Forget Polish, Live Controller View Fix & Tests:**
  - Extracted pure C++17 protocol logic into `firmware/03_obc_wifi_bridge/protocol_helpers.h` (`ocbDecodeVarint`, `ocbExtractChallengeF3Len`, `ocbAllowedMaskForSlot`, `ocbIsValidRepoSlug`, `ocbIsPlaceholderWifiSsid`, `ocbUrlEncode`, `ocbJsonExtractString`, `ocbJsonExtractInt64`, `ocbIsAuthRejectionCode`, `ocbComputePulseMask`).
  - Fixed Live Controller View missing rapid taps by upgrading `/api/live?since=<seq>` to latch `PRESS` transitions (`pulse` bitmask + `240 ms` browser `flashUntil[bit]` window, `75 ms` active / `500 ms` background polling, `since > g_eventSeq` reboot guard, and `statusInFlight` guard).
  - Added `tests/test_protocol_helpers.cpp` (compiled with `-Wall -Wextra -Werror`), `tests/test_mock_obc_client.py` (6 `unittest` cases), and GitHub Actions CI (`.github/workflows/ci.yml` + unit test gate in `.github/workflows/release.yml`).
