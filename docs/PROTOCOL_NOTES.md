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

### 1.2 Complete GATT Table (Verified on `FW 1.2.0` / `HW B.0`)
| Service | Characteristic | Handle (`0x0B`) | Properties | Purpose |
|---|---|---|---|---|
| `0x1800` GAP | `0x2A00`, `0x2A01`, `0x2A04`, `0x2AA6`, `0x2AC9` | `0x0003..0x000B` | Read / Write | `"Zwift Click"` GAP metadata |
| `0x1801` GATT | `0x2A05` | `0x000E` | Indicate | Service Changed |
| `0x180A` Device Info | `0x2A29`, `0x2A25`, `0x2A27`, `0x2A26` | `0x0012..0x0018` | Read | Manufacturer (`Zwift Inc`), Serial, HW Rev (`B.0`), FW Rev (`1.2.0`) |
| `0xFC82` Controller | `00000002-19ca-4651-86e5-fa29dcdd09d1` (`ASYNC`) | `0x001B` | Notify | Device -> Host button, battery, log, challenge, and vendor frames |
| `0xFC82` Controller | `00000003-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_RX`) | `0x001E` | Write No Rsp | Host -> Device commands (`RideOn`, `00 08 00`, `00 08 10`, `ff 04 00`, `0x18`) |
| `0xFC82` Controller | `00000004-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_TX`) | `0x0020` | Read / Indicate | Device -> Host synchronous replies (`RideOn` echo, `02 03` / `00 08 ..` replies) |
| `0xFC82` Controller | `00000100-19ca-4651-86e5-fa29dcdd09d1` | `0x0023` | Write / Write No Rsp / Notify | Auxiliary command channel (`02 02` WNR right after `RideOn` replies `0x0A`) |
| `0xFC82` Controller | `00000101-19ca-4651-86e5-fa29dcdd09d1` | `0x0027` | Write / Write No Rsp / Notify | Auxiliary channel |
| `0xFC82` Controller | `00000102-19ca-4651-86e5-fa29dcdd09d1` | `0x002B` | Write No Rsp / Notify | Auxiliary channel |
| `0x180F` Battery | `0x2A19` | `0x0030` | Read / Notify | Battery percentage (`0..100`) |

### 1.3 Handshake (No Bonding)

**Standard / Offline Path (`RIGHT 0x0A`, or unauthenticated `LEFT 0x0B`):**
1. Connect without BLE bonding (`MTU ~251`).
2. Subscribe to **notifications** on `0002` (`ASYNC`) and **indications** on `0004` (`SYNC_TX`).
3. Write ASCII `RideOn` (`52 69 64 65 4F 6E`) to `0003` (`SYNC_RX`) using **write-without-response**.
4. Wait up to 5 s for `RideOn` echo on `0004` (~100 ms measured).
5. Write `ff 04 00` to `0003` (`SYNC_RX`) using **write-without-response**.

**Zwift D-Lock Unlock Path (`LEFT 0x0B` when signed in via `zwift_dlock.h`):**
1. Connect without BLE bonding (`MTU ~251`) and subscribe to `0002` (notify) + `0004` (indicate).
2. Write **`RideOn 02 03`** (`52 69 64 65 4F 6E 02 03`) to `0003` (WNR) and wait for `RideOn` echo on `0004`.
3. Write **`00 08 00`** (+80 ms) and **`00 08 10`** (+80 ms) to `0003` (WNR) — **do not write bare `ff 04 00`**, so an empty ack never races the signed D-Lock reply.
4. When `LEFT (0x0B)` emits `ff 03 00 <challenge>` on `0002`, POST `<challenge>` (`frame[3:]`) to Zwift's D-Lock backend and write **`ff 04 00 <23 B reply>`** back to `0003` (WNR).
5. Periodic keep-alive (25 s): write plain `RideOn` (6 B) instead of `ff 04 00`.

### 1.4 Notification Frames on `0002`
- **`23 08 <LEB128 varint>` — Button Bitmask (Active-Low):**
  - Bit `0` = pressed, bit `1` = released; all released = `0xFFFF` (`ff ff ff ff 0f`).
  - **Left puck (`0x0B`):** `0=LEFT`, `1=UP`, `2=RIGHT`, `3=DOWN`, `8=SHIFT_L (-)` (plus `9..11` aux bits). Note: the D-pad is a mechanical rocker on a center pivot, so opposing pairs (`LEFT+RIGHT`, `UP+DOWN`) cannot be held simultaneously (max 3 simultaneous keys on Left: e.g. `LEFT + DOWN + -`).
  - **Right puck (`0x0A`):** `4=A`, `5=B`, `6=Y`, `7=Z`, `12=SHIFT_R (+)` (plus `13..15` aux bits). Independent switches allow holding all 5 keys simultaneously.
- **`19 10 <varint>` — Battery Heartbeat:** Reports battery percentage periodically.
- **`ff 03 00 <protobuf>` — D-Lock Challenge (82–103 bytes):**
  - Wire layout (`frame[3:]`): `0a 21 <33 B compressed SEC1 point> 10 <varint 33751040> 1a <n> <nonce>`.
  - `zwiftboard`'s `RideOn 02 03` + `00 08 00` + `00 08 10` activation produces a signable challenge (returning `HTTP 200`, `23 B` signed reply `0a 15 <21 B>`), whereas plain `RideOn` alone frequently yields a `40 B` field-3 nonce that Zwift rejects with `HTTP 204`.
- **`ff 05 00 fa/ea 05 <len> <serial...>` (20–31 bytes) vs. `ff 05 00 ea 05` (5 bytes):**
  - 24/30/31-byte frames containing the puck serial in ASCII are periodic **vendor status frames**, not idle-stop notifications.
  - Exact 5-byte `ff 05 00 ea 05` marks the ~50 s idle reporting window closing on an unlocked puck.
- **`2a 08 03 ...` (23–24 bytes):** Periodic ~600 ms protobuf status heartbeat (`2A 08 03 12 12 12 10 08 28 10 00 18 <80 02|D8 04> 22 05 FF FF FF FF 1F 28 <00|FB 01>`). Verified empirically that `FF FF FF FF 1F` remains invariant even when buttons are held while muted.

---

## 2. Left vs. Right Puck D-Lock, TLS Unlock & Relay Findings

### 2.1 On-Device Zwift D-Lock Authentication (`v1.2.0`)
Verified end-to-end directly on ESP32-S3 (`WiFiClientSecure` pinned to `Amazon Root CA 1`, SNTP clock synced):
1. **OAuth2 Token Grant (`POST https://secure.zwift.com/auth/realms/zwift/protocol/openid-connect/token`):**
   - Form fields: `grant_type=password`, `client_id=Zwift Game Client`, `username=<email>`, `password=<password>` (`application/x-www-form-urlencoded`).
   - Returns JSON with `access_token`, `refresh_token`, and `expires_in`. Only `refresh_token` is persisted in NVS (`zwift_rt`), and refreshed via `grant_type=refresh_token` with a 60 s expiry leeway.
2. **D-Lock Signing (`POST https://us-or-rly101.zwift.com/api/d-lock-service/device/authenticate`):**
   - Headers: `Authorization: Bearer <access_token>`, `Content-Type: application/x-protobuf-lite`, `Accept: application/x-protobuf-lite`.
   - Body: raw binary bytes `frame[3:]` (stripping `FF 03 00`).
   - Verified response: `HTTP 200 OK` with **23-byte binary protobuf reply** (note: binary payload may contain `0x00` bytes and must be read via raw stream bytes, not NUL-terminated strings).
   - Write `[0xFF, 0x04, 0x00, <23 B reply>]` (26 B total) to `0003` (`SYNC_RX`).
   - Result verified on live hardware: `LEFT (0x0B)` stayed continuously connected (`308+ s`, `resets=0`) with zero `0x18` reboots and processed `254` dual-puck button events seamlessly alongside `RIGHT (0x0A)`.
   - Clearing the ESP32's NVS token (`Sign Out / Clear Token`) prevents future challenge signing, while an already-unlocked `0x0B` puck retains its cached hardware unlock window for several hours until expiry.

### 2.2 Cold-Puck Empirical Probing Summary (No Zwift Token)
Empirical HIL testing on FW `1.2.0` (`HW B.0`) using both `03_obc_wifi_bridge` and dedicated `04_ble_dlock_probe` established:
- **`RIGHT (0x0A)` has NO D-Lock:** Never emits `ff 03` (`challenges=0`) and never mutes button reporting. Solo `RIGHT_ONLY` powers down its radio after `~63–66 s` idle (`reason=520`) regardless of `25 s ff 04 00` keep-alives, **but stays connected indefinitely (`306+ s` verified) when `LEFT (0x0B)` is connected concurrently** in Dual-BLE mode.
- **`LEFT (0x0B)` while cold/expired:** Grants an unauthenticated ~35 s window from boot/connect before turning off its blue LED and muting `23 08` while staying BLE-connected. Neither `25 s` `ff 04 00`, nor `RideOn`-only (`10 s` `RideOn`), nor `02 03`/`00 08 00`/`00 08 10` alone, nor `0100 <- 02 02` (`0x0A` reply, `f3=40` `ff 03` still emitted at `8.9 s`), nor plain BLE disconnect/reconnect (`chal=0`, `btn=0`) unlocks a cold `0x0B`. Only `0x18` hardware reset (~4.5 s physical blackout) re-arms a fresh unauthenticated window (`left_auto_reset`, opt-in OFF by default).

### 2.3 One-Way Hardware Relay & Cross-Puck Jitter
- Click v2 firmware relays **`Right -> Left` internally**, so `LEFT` alone emits Right's button bits too (`Left -> Right` relay does not exist).
- When both pucks are connected concurrently to the bridge, a tap on `RIGHT` arrives directly on `RIGHT` (`0x0A`) and again relayed via `LEFT` (`0x0B`) **100–200 ms later**—slow enough to defeat short time-based deduplication windows.
- **Solution — Per-Puck Bit Ownership:** When both slots are connected, Slot 0 (`LEFT`) owns `0x0F0F` (bits `0..3, 8..11`) and Slot 1 (`RIGHT`) owns `0xF0F0` (bits `4..7, 12..15`). If either puck disconnects, ownership opens back to `0xFFFF` so Left seamlessly resumes relaying both.

### 2.4 Wall-Powered Coin-Cell Protection (3.5-Min Scan Cooldown)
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
    - Observed in MyWhoosh (`app_id=mywhoosh v5.7.0` on MyWhoosh 6.4.0 iPad): advertises 14 supported IDs (`0x01`, `0x02`, `0x03`, `0x10`–`0x19`, `0x40`); does not advertise `0x44` (`HUD`). While actively riding, MyWhoosh responds to virtual shifting (`0x01`/`0x02`, with Virtual Shifting enabled in settings) and steering (`0x18`/`0x19`), whereas `0x10`–`0x17` and `0x40` are ignored in-ride (D-pad/`SELECT` act only on select menus).
