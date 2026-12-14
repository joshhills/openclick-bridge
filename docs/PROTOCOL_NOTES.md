# Zwift Click v2 & OpenBikeControl Protocol Notes

Empirical protocol findings captured on ESP32-S3 (`NimBLE-Arduino` v2.6.0) against Zwift Click v2 hardware (`HW B.0`, `FW 1.2.0`) and MyWhoosh OpenBikeControl.

> **Disclaimer:** OpenClick Bridge is an independent open-source project and is not affiliated with, endorsed by, or supported by Zwift, Inc. or MyWhoosh.

---

## 1. Zwift Click v2 BLE Protocol

### 1.1 Advertisement Filtering
- **Manufacturer ID:** `0x094A` (little-endian `4A 09` at start of manufacturer data).
- **Payload Layout (after 2-byte company ID):**
  - Byte `0`: Device type (`0x09` = Click v1, `0x0A` = Click v2 **Right**, `0x0B` = Click v2 **Left**).
  - Bytes `1..2`: 4-hex puck identifier.
- **Address Type:** Random (`BLE_ADDR_RANDOM`).
- **Local Name:** `"Zwift Click"`, advertising service `0xFC82`.

### 1.2 GATT Services & Characteristics
| Service | Characteristic | Properties | Purpose |
|---|---|---|---|
| `0x180A` Device Info | `0x2A29`, `0x2A25`, `0x2A27`, `0x2A26` | Read | Manufacturer (`Zwift Inc`), Serial, HW Rev (`B.0`), FW Rev (`1.2.0`) |
| `0x180F` Battery | `0x2A19` | Read | Battery percentage (`0..100`) |
| `0xFC82` Controller | `00000002-19ca-4651-86e5-fa29dcdd09d1` (`ASYNC`) | Notify | Device -> Host button, battery, log, and vendor frames |
| `0xFC82` Controller | `00000003-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_RX`) | Write No Rsp | Host -> Device commands (`RideOn`, `ff 04 00`) |
| `0xFC82` Controller | `00000004-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_TX`) | Read / Indicate | Device -> Host synchronous replies (`RideOn` echo) |

### 1.3 Handshake (No Bonding)
1. Connect without BLE bonding (`MTU ~251`).
2. Subscribe to **notifications** on `0002` (`ASYNC`) and **indications** on `0004` (`SYNC_TX`).
3. Write ASCII `RideOn` (`52 69 64 65 4F 6E`) to `0003` (`SYNC_RX`) using **write-without-response**.
4. Wait up to 5 s for `RideOn` echo on `0004` (~100 ms measured).
5. Write `ff 04 00` to `0003` (`SYNC_RX`) using **write-without-response**.

### 1.4 Notification Frames on `0002`
- **`23 08 <LEB128 varint>` — Button Bitmask (Active-Low):**
  - Bit `0` = pressed, bit `1` = released; all released = `0xFFFF` (`ff ff ff ff 0f`).
  - **Left puck (`0x0B`):** `0=LEFT`, `1=UP`, `2=RIGHT`, `3=DOWN`, `8=SHIFT_L (-)` (plus `9..11` aux bits). Note: the D-pad is a mechanical rocker on a center pivot, so opposing pairs (`LEFT+RIGHT`, `UP+DOWN`) cannot be held simultaneously (max 3 simultaneous keys on Left: e.g. `LEFT + DOWN + -`).
  - **Right puck (`0x0A`):** `4=A`, `5=B`, `6=Y`, `7=Z`, `12=SHIFT_R (+)` (plus `13..15` aux bits). Independent switches allow holding all 5 keys simultaneously.
- **`19 10 <varint>` — Battery Heartbeat:** Reports battery percentage periodically.
- **`ff 03 ...` — D-Lock Challenge (82–100 bytes):** Safely **ignored** on FW `1.2.0`; answering via Zwift cloud is not required for button streaming.
- **`ff 05 00 ea/fa 05 ...` — Idle Window Notice:** Stay connected; do **not** send `0x18` RESET on locked firmware (causes a disconnect/reconnect loop).
- **`2a ...` — Internal Log Frames:** Safe to ignore.

---

## 2. Left vs. Right Puck Keep-Alive & Relay Findings

Empirical tests on FW `1.2.0` revealed three critical hardware behaviors:

1. **Keep-Alive Asymmetry:**
   - **`LEFT (0x0B)` + `25 s` `ff 04 00` keep-alive:** Stays connected indefinitely (`533+ s` verified) with zero disconnects, even after its physical blue LED turns off, and reports the very first press immediately after long idle periods.
   - **`RIGHT (0x0A)` alone:** Even with `25 s` `ff 04 00` keep-alives active, `RIGHT` powers down its radio and drops the BLE link (`reason=520`, HCI supervision timeout) after **`~63–66 s`** of idle, then stops advertising after ~4 min until physically pressed.
   - **Dual Concurrent (`0x0B` + `0x0A`):** When `LEFT` is held awake by `25 s` `ff 04 00` keep-alives alongside `RIGHT`, **`RIGHT` also stays connected indefinitely (`101+ s`+ verified)** with zero disconnects.

2. **One-Way Hardware Relay & Cross-Puck Jitter:**
   - Click v2 firmware relays **`Right -> Left` internally**, so `LEFT` alone emits Right's button bits too (`Left -> Right` relay does not exist).
   - When both pucks are connected concurrently to the bridge, a tap on `RIGHT` arrives directly on `RIGHT` (`0x0A`) and again relayed via `LEFT` (`0x0B`) **100–200 ms later**—slow enough to defeat short time-based deduplication windows.
   - **Solution — Per-Puck Bit Ownership:** When both slots are connected, Slot 0 (`LEFT`) owns `0x0F0F` (bits `0..3, 8..11`) and Slot 1 (`RIGHT`) owns `0xF0F0` (bits `4..7, 12..15`). If either puck disconnects, ownership opens back to `0xFFFF` so Left seamlessly resumes relaying both.

3. **Wall-Powered Coin-Cell Protection (3.5-Min Scan Cooldown):**
   - Because Click v2 advertises for ~2 minutes after losing a BLE connection before entering micro-amp deep sleep, simply disconnecting on idle would cause an always-on wall-powered ESP32 to immediately reconnect and drain both CR2032s within days.
   - After idle timeout or 60 s post-ride grace, the bridge disconnects both pucks and **pauses BLE scanning for `210 s` (3.5 min)** so the pucks finish advertising and enter deep sleep before scanning resumes.

---

## 3. OpenBikeControl (Wi-Fi -> MyWhoosh)

- **mDNS Service:** `_openbikecontrol._tcp` on TCP port `36867` (`TCP_NODELAY = 1`), plus `_http._tcp` on port `80`.
- **TXT Records:**
  - `version=1`
  - `id=openclick-bridge-<mac_suffix>`
  - `name=OpenClick Bridge`
  - `service-uuids=d273f680-d548-419d-b9d1-fa0472345229`
  - `manufacturer=openclick-bridge`
  - `model=ESP32-S3 OpenBikeControl Bridge`
- **Binary Framing:**
  - `0x01` (`MSG_BUTTONS`, Device -> App): `01 <btn_id> <01|00> ...` (`0x01=SHIFT_UP`, `0x02=SHIFT_DOWN`, `0x10..0x13=Nav`, `0x14=SELECT`, `0x15=BACK`, `0x16=MENU`, `0x18/0x19=STEER_L/R`, `0x40=CAMERA`).
  - `0x02` (`MSG_STATUS`, Device -> App): `02 <battery 0..100 or 0xFF> <connected 00|01>`.
  - `0x00` (`MSG_PING`, App -> Device): 1-byte ping every ~4 s -> **must reply with `MSG_STATUS`**.
  - `0x03` (`MSG_HAPTIC`, App -> Device): fixed 4 bytes (consume & ignore).
  - `0x04` (`MSG_APP_INFO`, App -> Device): `[0x04][ver][id_len][id...][ver_len][ver...][cnt][ids...]` -> **must re-send `MSG_STATUS` immediately after parsing** (MyWhoosh ignores button packets if status is only sent on initial TCP accept).
