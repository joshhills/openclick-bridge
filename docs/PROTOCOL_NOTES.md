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
| `0xFC82` Controller | `00000003-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_RX`) | `0x001E` | Write No Rsp | Host -> Device commands (`RideOn`, `ff 04 00`, `0x18`) |
| `0xFC82` Controller | `00000004-19ca-4651-86e5-fa29dcdd09d1` (`SYNC_TX`) | `0x0020` | Read / Indicate | Device -> Host synchronous replies (`RideOn` echo, `02 03` / `00 08 ..` replies) |
| `0xFC82` Controller | `00000100-19ca-4651-86e5-fa29dcdd09d1` | `0x0023` | Write / Write No Rsp / Notify | Auxiliary command channel (`02 02` WNR right after `RideOn` replies `0x0A`) |
| `0xFC82` Controller | `00000101-19ca-4651-86e5-fa29dcdd09d1` | `0x0027` | Write / Write No Rsp / Notify | Auxiliary channel |
| `0xFC82` Controller | `00000102-19ca-4651-86e5-fa29dcdd09d1` | `0x002B` | Write No Rsp / Notify | Auxiliary channel |
| `0x180F` Battery | `0x2A19` | `0x0030` | Read / Notify | Battery percentage (`0..100`) |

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
- **`ff 03 ...` — D-Lock Challenge (82–103 bytes):** Cryptographic protobuf challenge (`0a 21 <33B compressed point> 10 <varint> 1a <n> <nonce>`) signed by Zwift's `/api/d-lock-service/device/authenticate` backend and answered with `ff 04 00 <23B reply>`.
- **`ff 05 00 fa/ea 05 <len> <serial...>` (20–31 bytes) vs. `ff 05 00 ea 05` (5 bytes):**
  - 24/30/31-byte frames containing the puck serial in ASCII are periodic **vendor status frames**, not idle-stop notifications.
  - Exact 5-byte `ff 05 00 ea 05` marks the ~50 s idle reporting window closing on an unlocked puck.
- **`2a 08 03 ...` (23–24 bytes):** Periodic ~600 ms protobuf status heartbeat (`2A 08 03 12 12 12 10 08 28 10 00 18 <80 02|D8 04> 22 05 FF FF FF FF 1F 28 <00|FB 01>`). Verified empirically that `FF FF FF FF 1F` remains invariant even when buttons are held while muted.

---

## 2. Left vs. Right Puck D-Lock, Keep-Alive & Relay Findings

Empirical HIL testing on FW `1.2.0` (`HW B.0`) using both `03_obc_wifi_bridge` and dedicated `04_ble_dlock_probe` established:

1. **D-Lock Asymmetry (`LEFT 0x0B` vs. `RIGHT 0x0A`):**
   - **`RIGHT (0x0A)` has NO D-Lock:** Never emits `ff 03` (`challenges=0`) and never mutes button reporting. Solo `RIGHT_ONLY` powers down its radio after `~63–66 s` idle (`reason=520`) regardless of `25 s ff 04 00` keep-alives, **but stays connected indefinitely (`306+ s` verified) when `LEFT (0x0B)` is connected concurrently** in Dual-BLE mode.
   - **`LEFT (0x0B)` while recently Zwift-unlocked (hours after official Zwift session):** `LEFT` + `25 s` `ff 04 00` keep-alives stay responsive indefinitely (`533+ s` verified) across dark-LED idle windows and wake on the first physical press.
   - **`LEFT (0x0B)` once Zwift D-Lock expires (cold overnight):**
     - Grants an unauthenticated ~35-second window from boot/connect (extending across continuous rapid presses in some runs, then permanently muting once the blue LED turns off) while staying BLE-connected.
     - Neither `25 s` `ff 04 00` keep-alives, nor `RideOn`-only (`10 s` `RideOn` elicited `RideOn` echoes on `0004` + `30 B` `FF 05 00 FA 05` frames), nor `zwiftboard`'s `02 03` / `00 08 00` / `00 08 10` trio (`0004` replies `3E 08 02 10 05`, `3C 08 00 ...`, `3C 08 10`), nor `0100 <- 02 02` (`0100` reply `0x0A`, `ff 03` `f3=40` still fired at `dt_conn=8.9 s`), nor plain BLE disconnect/reconnect (`d`, ~1 s reconnect with `chal=0`, `btn=0`) unlocks a cold `0x0B`.
     - Writing **`0x18` reset** to `0003` (`SYNC_RX`) physically reboots `LEFT (0x0B)` (`reason=531`, ~3.5 s reboot + ~1.1 s cached GATT reconnect = **~4.5 s physical blackout**) and re-arms a fresh unauthenticated window. In `03_obc_wifi_bridge`, this is available as an **opt-in (`left_auto_reset`, OFF by default)** 28-second periodic workaround (`connectedAtMs`) and manual `Reset (0x18)` action.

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
