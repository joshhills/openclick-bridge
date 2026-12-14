#!/usr/bin/env python3
"""
Mac-only OpenBikeControl Mock Client for OpenClick Bridge verification.

Protocol reference: ./whoosh-connect-main/src/whoosh_connect/obc.py & obc_server.py
- Zero third-party Python dependencies (uses macOS `dns-sd` for mDNS discovery).
- Verifies:
  1. mDNS advertisement `_openbikecontrol._tcp` and its TXT records.
  2. Initial MSG_STATUS (0x02) upon TCP connection to port 36867.
  3. MyWhoosh MSG_APP_INFO (0x04) handshake and immediate post-handshake MSG_STATUS (Fix #2).
  4. Periodic 0x00 ping every 4.0s answered by MSG_STATUS (Fix #1).
  5. Live MSG_BUTTONS (0x01) press/release frames with simulated MyWhoosh gear (1..30).
"""

import argparse
import os
import pty
import re
import select
import socket
import subprocess
import sys
import time

MSG_PING = 0x00
MSG_BUTTONS = 0x01
MSG_STATUS = 0x02
MSG_HAPTIC = 0x03
MSG_APP_INFO = 0x04

OBC_NAMES = {
    0x01: "SHIFT_UP",
    0x02: "SHIFT_DOWN",
    0x03: "GEAR_SET",
    0x10: "UP",
    0x11: "DOWN",
    0x12: "LEFT",
    0x13: "RIGHT",
    0x14: "SELECT",
    0x15: "BACK",
    0x16: "MENU",
    0x17: "HOME",
    0x18: "STEER_LEFT",
    0x19: "STEER_RIGHT",
    0x40: "CAMERA",
    0x44: "HUD",
}

MYWHOOSH_SUPPORTED = [
    0x01, 0x02, 0x03,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19,
    0x40,
]


def build_app_info(app_id: str = "mywhoosh", version: str = "5.7.0") -> bytes:
    id_b = app_id.encode("utf-8")
    ver_b = version.encode("utf-8")
    btns = bytes(MYWHOOSH_SUPPORTED)
    return bytes([MSG_APP_INFO, 0x01, len(id_b)]) + id_b + bytes([len(ver_b)]) + ver_b + bytes([len(btns)]) + btns


def _run_dns_sd_lines(cmd: list[str], timeout_s: float) -> list[str]:
    """Run macOS dns-sd in a PTY so stdout is line-buffered instead of 4KB-buffered."""
    master_fd, slave_fd = pty.openpty()
    proc = subprocess.Popen(
        cmd,
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=slave_fd,
        close_fds=True,
    )
    os.close(slave_fd)
    buf = ""
    lines: list[str] = []
    deadline = time.monotonic() + timeout_s
    found_b_at = None
    try:
        while time.monotonic() < deadline:
            r, _, _ = select.select([master_fd], [], [], 0.1)
            if r:
                try:
                    chunk = os.read(master_fd, 4096).decode("utf-8", errors="replace")
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk.replace("\r\n", "\n")
                while "\n" in buf:
                    line, buf = buf.split("\n", 1)
                    lines.append(line)
                    if cmd[1] == "-B" and "_openbikecontrol._tcp." in line and " Add " in line and found_b_at is None:
                        found_b_at = time.monotonic()
                if cmd[1] == "-L" and any("version=" in l or "service-uuids=" in l for l in lines):
                    break
            if found_b_at is not None and (time.monotonic() - found_b_at) >= 0.35:
                break
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            proc.kill()
        os.close(master_fd)
    return lines


def discover_obc_mdns(preferred_instance: str = "openclick-bridge", timeout_s: float = 4.0) -> tuple[str, int, str, dict[str, str]]:
    """Discover _openbikecontrol._tcp using macOS dns-sd."""
    print("[mDNS] Browsing for _openbikecontrol._tcp ...", flush=True)
    lines = _run_dns_sd_lines(["dns-sd", "-B", "_openbikecontrol._tcp", "local."], timeout_s)
    instances: list[str] = []
    for line in lines:
        m = re.search(r"\bAdd\s+\d+\s+\d+\s+\S+\s+_openbikecontrol\._tcp\.\s+(.+?)\s*$", line)
        if m:
            inst = m.group(1).strip()
            if inst not in instances:
                instances.append(inst)

    if not instances:
        raise RuntimeError("No _openbikecontrol._tcp service discovered via mDNS")

    instance = preferred_instance if preferred_instance in instances else instances[0]
    print(f"[mDNS] Found instances={instances}; selecting {instance!r}...", flush=True)

    l_lines = _run_dns_sd_lines(["dns-sd", "-L", instance, "_openbikecontrol._tcp", "local."], timeout_s)
    host = None
    port = None
    txt_line = ""
    for line in l_lines:
        m_reach = re.search(r"can be reached at\s+(\S+):(\d+)", line)
        if m_reach:
            host = m_reach.group(1).rstrip(".")
            port = int(m_reach.group(2))
        elif host and ("version=" in line or "service-uuids=" in line):
            txt_line = line.strip()
            break

    if not host or not port:
        raise RuntimeError(f"Failed to resolve mDNS instance {instance!r}")

    txt: dict[str, str] = {}
    # dns-sd escapes spaces in TXT values with '\ '
    for tok in re.findall(r'([A-Za-z0-9_-]+)=((?:\\.|[^\s])+)', txt_line):
        k = tok[0]
        v = tok[1].replace("\\ ", " ").strip('"')
        txt[k] = v

    ip = socket.gethostbyname(host)
    return ip, port, host, txt


def consume_obc_buttons(buf: bytearray) -> list[tuple[int, int]]:
    """Consume one MSG_BUTTONS frame from buf without swallowing coalesced 0x01/0x02 frames."""
    pairs: list[tuple[int, int]] = []
    i = 1
    while i + 1 < len(buf):
        bid = buf[i]
        st = buf[i + 1]
        if st not in (0, 1):
            break
        if (
            i >= 3
            and (len(buf) - i) == 3
            and bid in (MSG_BUTTONS, MSG_STATUS)
            and buf[i + 2] in (0, 1)
        ):
            break
        pairs.append((bid, st))
        i += 2
    del buf[:i]
    return pairs


def main() -> int:
    ap = argparse.ArgumentParser(description="Mock OpenBikeControl client for OpenClick Bridge.")
    ap.add_argument("--host", default=None, help="Bridge IP or hostname (omit for mDNS auto-discovery)")
    ap.add_argument("--instance", default="openclick-bridge", help="Preferred mDNS instance name")
    ap.add_argument("--port", type=int, default=36867, help="TCP port (default 36867)")
    ap.add_argument("--ping-interval", type=float, default=4.0, help="Ping interval in seconds (default 4.0)")
    ap.add_argument("--timeout", type=float, default=0.0, help="Exit automatically after N seconds (0 = forever)")
    args = ap.parse_args()

    if args.host:
        host, port = args.host, args.port
        print(f"[NET] Connecting directly to {host}:{port}", flush=True)
    else:
        ip, port, mdns_host, txt = discover_obc_mdns(preferred_instance=args.instance)
        print(f"[mDNS] Resolved {mdns_host} -> {ip}:{port}", flush=True)
        for k, v in txt.items():
            print(f"       TXT {k}={v}", flush=True)
        host = ip

    sock = socket.create_connection((host, port), timeout=5.0)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    sock.setblocking(False)
    print(f"[TCP] Connected to {host}:{port}", flush=True)

    gear = 12
    sent_app_info = False
    post_appinfo_status_ok = False
    pings_sent = 0
    ping_replies = 0
    buttons_rx = 0
    awaiting_ping_reply = False

    start_ts = time.monotonic()
    last_ping_ts = start_ts
    buf = bytearray()

    try:
        while True:
            now = time.monotonic()
            if args.timeout > 0 and (now - start_ts) >= args.timeout:
                break

            if not sent_app_info and (now - start_ts) >= 0.2:
                pkt = build_app_info()
                sock.sendall(pkt)
                sent_app_info = True
                print(f"[TX] Sent MSG_APP_INFO (mywhoosh v5.7.0, {len(pkt)} B)", flush=True)

            if sent_app_info and (now - last_ping_ts) >= args.ping_interval:
                last_ping_ts = now
                sock.sendall(bytes([MSG_PING]))
                pings_sent += 1
                awaiting_ping_reply = True
                print(f"[TX] Sent 0x00 PING (#{pings_sent})", flush=True)

            r, _, _ = select.select([sock], [], [], 0.1)
            if not r:
                continue

            chunk = sock.recv(1024)
            if not chunk:
                print("[TCP] Server closed connection", flush=True)
                break
            buf.extend(chunk)

            while buf:
                msg_type = buf[0]
                if msg_type == MSG_STATUS:
                    if len(buf) < 3:
                        break
                    bat = buf[1]
                    conn = buf[2] != 0
                    del buf[:3]
                    bat_s = "unknown" if bat == 0xFF else f"{bat}%"
                    tag = "INITIAL"
                    if awaiting_ping_reply:
                        ping_replies += 1
                        awaiting_ping_reply = False
                        tag = f"PING_REPLY #{ping_replies} (Fix #1 OK)"
                    elif sent_app_info and not post_appinfo_status_ok:
                        post_appinfo_status_ok = True
                        tag = "POST_APPINFO (Fix #2 OK)"
                    print(f"[RX] MSG_STATUS [{tag}]: click_connected={conn} battery={bat_s}", flush=True)
                elif msg_type == MSG_BUTTONS:
                    if len(buf) < 3:
                        break
                    for bid, st in consume_obc_buttons(buf):
                        pressed = st != 0
                        name = OBC_NAMES.get(bid, f"0x{bid:02X}")
                        extra = ""
                        if pressed and bid == 0x01:
                            gear = min(30, gear + 1)
                            extra = f" -> GEAR {gear}/30"
                        elif pressed and bid == 0x02:
                            gear = max(1, gear - 1)
                            extra = f" -> GEAR {gear}/30"
                        buttons_rx += 1
                        print(f"[RX] MSG_BUTTONS: {'PRESS  ' if pressed else 'RELEASE'} {name}{extra}", flush=True)
                else:
                    print(f"[RX] Unknown/unframed byte 0x{msg_type:02X}, clearing buffer ({buf.hex()})", flush=True)
                    buf.clear()
    except KeyboardInterrupt:
        print("\n[EXIT] Interrupted by user", flush=True)
    finally:
        sock.close()

    print(
        f"[SUMMARY] post_appinfo_status={post_appinfo_status_ok} "
        f"pings_sent={pings_sent} ping_replies={ping_replies} button_events={buttons_rx} final_gear={gear}/30",
        flush=True,
    )
    return 0 if (post_appinfo_status_ok and (pings_sent == 0 or ping_replies > 0)) else 1


if __name__ == "__main__":
    raise SystemExit(main())
