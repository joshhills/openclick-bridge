#pragma once
#include <pgmspace.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>OpenClick Bridge</title>
<style>
  :root{--bg:#0f1419;--card:#19212a;--line:#283442;--txt:#e6edf3;--mut:#8b98a5;--acc:#ff6b2b;--ok:#2ea043;--warn:#d29922;--bad:#f85149}
  *{box-sizing:border-box}
  body{margin:0;padding:16px;font:14px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--txt)}
  .wrap{max-width:1080px;margin:0 auto}
  h1{margin:0 0 4px;font-size:20px;display:flex;align-items:center;gap:10px;flex-wrap:wrap}
  .sub{color:var(--mut);font-size:13px;margin-bottom:14px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:12px;margin-bottom:12px}
  .card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px;min-width:0}
  .card h2{margin:0 0 10px;font-size:13px;text-transform:uppercase;letter-spacing:.04em;color:var(--mut);display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap}
  .kv{display:flex;justify-content:space-between;padding:4px 0;border-bottom:1px solid rgba(255,255,255,.04);gap:8px}
  .kv:last-child{border-bottom:0}
  .pill{display:inline-block;padding:2px 8px;border-radius:999px;font-size:11px;font-weight:600;white-space:nowrap}
  .ok{background:rgba(46,160,67,.2);color:#56d364}
  .warn{background:rgba(210,153,34,.2);color:#e3b341}
  .bad{background:rgba(248,81,73,.2);color:#ff7b72}
  .mut{background:rgba(139,152,165,.18);color:#8b98a5}
  .row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:8px}
  button,select,input[type="file"],input[type="text"],input[type="password"],input[type="number"]{background:#24303d;color:var(--txt);border:1px solid #38485a;border-radius:7px;padding:6px 10px;font:inherit;cursor:pointer;max-width:100%}
  input[type="text"],input[type="password"],input[type="number"]{cursor:text}
  button:hover{border-color:var(--acc)}
  button.primary{background:var(--acc);border-color:var(--acc);color:#fff;font-weight:600}
  button.ghost{background:#151c24;border-color:#2e3a48}
  button.sm{padding:4px 9px;font-size:12px}
  .tbl-wrap{width:100%;overflow-x:auto;-webkit-overflow-scrolling:touch}
  table{width:100%;border-collapse:collapse;font-size:12.5px}
  th,td{text-align:left;padding:5px 6px;border-bottom:1px solid var(--line);white-space:nowrap}
  th{color:var(--mut);font-weight:600}
  code{background:#11171d;padding:2px 5px;border-radius:4px;font-size:11.5px;white-space:nowrap}
  .ctrl-wrap{display:flex;flex-direction:column;align-items:center;gap:8px}
  .ctrl-svg{width:100%;max-width:660px;height:auto;display:block;user-select:none}
  .cbtn{cursor:pointer;transition:transform .06s ease,filter .08s ease,stroke .08s ease}
  .cbtn:hover{filter:brightness(1.25)}
  .cbtn.lit,.cbtn.lit path,.cbtn.lit rect,.cbtn.lit circle{stroke:#fff!important;stroke-width:2.5!important;filter:drop-shadow(0 0 8px #38bdf8) brightness(1.45)}
  .pled{fill:#333c47;transition:fill .2s ease,filter .2s ease}
  .pled.on{fill:#3fd46c;filter:drop-shadow(0 0 6px #2ea043)}
  .pbar{width:100%;height:8px;background:#11171d;border-radius:999px;overflow:hidden;border:1px solid var(--line);margin-top:8px;display:none}
  .pbar>div{height:100%;width:0%;background:var(--ok);transition:width .15s linear}
</style>
</head>
<body>
<div class="wrap">
  <h1>OpenClick Bridge <span id="fwBadge" class="pill mut">...</span> <span id="badge" class="pill warn">...</span> <a id="updBadge" class="pill ok" style="display:none;text-decoration:none" href="#otaCard"></a></h1>
  <div class="sub" id="sub">Loading telemetry...</div>
  <div id="apBanner" style="display:none;margin-bottom:12px;padding:10px 12px;border-radius:8px;background:rgba(210,153,34,.16);border:1px solid rgba(210,153,34,.45);color:#e3b341;font-size:13px">Setup Mode (OpenClick-Setup / 192.168.4.1): Enter your 2.4 GHz Wi-Fi credentials below and click Save Wi-Fi &amp; Reboot. <a href="#wifiCard" onclick="document.getElementById('wifiSsidInp').focus()" style="color:#fff;font-weight:700;margin-left:6px">Jump to Wi-Fi Setup &darr;</a></div>

  <div class="grid">
    <div class="card">
      <h2>Left Puck (0x0B) <span id="lBadge" class="pill mut">-</span></h2>
      <div class="kv"><span>Puck ID / MAC</span><span id="lMac">-</span></div>
      <div class="kv"><span>Serial</span><span id="lSer">-</span></div>
      <div class="kv"><span>Firmware / Hardware</span><strong id="lFw">-</strong></div>
      <div class="kv"><span>Battery / Uptime</span><strong id="lBat">-</strong></div>
      <div class="kv"><span>KeepAlives / Chal / Resets</span><span id="lStats">-</span></div>
      <div class="row">
        <button class="sm" onclick="post('/api/ble_reconnect?slot=0')">Reconnect</button>
        <button class="sm" onclick="post('/api/ble_reset?slot=0')">Reset (0x18)</button>
        <button class="sm ghost" onclick="post('/api/ble_sleep?mode=slot_sleep&slot=0')">Disconnect / Sleep 3.5m</button>
      </div>
    </div>

    <div class="card">
      <h2>Right Puck (0x0A) <span id="rBadge" class="pill mut">-</span></h2>
      <div class="kv"><span>Puck ID / MAC</span><span id="rMac">-</span></div>
      <div class="kv"><span>Serial</span><span id="rSer">-</span></div>
      <div class="kv"><span>Firmware / Hardware</span><strong id="rFw">-</strong></div>
      <div class="kv"><span>Battery / Uptime</span><strong id="rBat">-</strong></div>
      <div class="kv"><span>KeepAlives / Chal / Resets</span><span id="rStats">-</span></div>
      <div class="row">
        <button class="sm" onclick="post('/api/ble_reconnect?slot=1')">Reconnect</button>
        <button class="sm ghost" onclick="post('/api/ble_sleep?mode=slot_sleep&slot=1')">Disconnect / Sleep 3.5m</button>
      </div>
    </div>

    <div class="card">
      <h2>Wi-Fi, Power &amp; Output</h2>
      <div class="kv"><span>SSID / IP</span><span id="wifiInfo">-</span></div>
      <div class="kv"><span>mDNS Host</span><span id="mdnsInfo">-</span></div>
      <div class="kv"><span>BLE Scan / Deduped</span><span id="scanInfo">-</span></div>
      <div class="kv"><span>OBC Packets / Apps</span><strong id="obcSent">0 / 0</strong></div>
      <div class="kv"><span>BLE HID Keyboard</span><strong id="hidInfo">Disabled</strong></div>
      <div id="obcClients" style="margin-top:6px;font-size:12px;color:var(--mut)">No app connected</div>
      <div id="sleepBanner" style="display:none;margin-top:6px;padding:6px 8px;border-radius:6px;background:rgba(210,153,34,.14);color:#e3b341;font-size:12px"></div>
      <div class="row">
        <span style="font-size:12px;color:var(--mut)">Output Mode:</span>
        <select id="outModeSel" style="flex:1;min-width:190px">
          <option value="0">OpenBikeControl (Wi-Fi)</option>
          <option value="1">Bluetooth Keyboard (BLE HID)</option>
          <option value="2">Both (OBC + BLE HID)</option>
        </select>
      </div>
      <div class="row">
        <span style="font-size:12px;color:var(--mut)">BLE Pucks:</span>
        <select id="modeSel" style="flex:1;min-width:190px">
          <option value="0">Dual Concurrent (0x0B + 0x0A, per-puck)</option>
          <option value="1">Left Only (0x0B &mdash; relays both pucks)</option>
          <option value="2">Right Only (0x0A &mdash; right buttons only)</option>
        </select>
      </div>
      <div class="row">
        <label><input type="checkbox" id="kaChk"> 25s Keep-Alive</label>
        <label title="Opt-in workaround for D-Lock-expired Left puck: reboots Left every 28s (~4.5s gap) before ~35s mute"><input type="checkbox" id="leftRstChk"> Periodic Left Reset (0x18, opt-in)</label>
        <label><input type="checkbox" id="ledChk"> Board LED</label>
        <label><input type="checkbox" id="rideSlpChk"> Ride-Linked Sleep (60s)</label>
      </div>
      <div class="row">
        <span style="font-size:12px;color:var(--mut)">LED HW:</span>
        <select id="ledPresetSel" onchange="applyLedPreset()">
          <option value="21,0">Waveshare S3-Zero (21, RGB)</option>
          <option value="48,1">ESP32-S3-DevKitC (48, GRB)</option>
          <option value="38,1">Generic S3 Board (38, GRB)</option>
          <option value="-1,0">No RGB LED (-1)</option>
          <option value="custom">Custom...</option>
        </select>
        <input type="number" id="ledPinInp" min="-1" max="48" style="width:68px" title="WS2812 GPIO (-1 = Disabled)">
        <select id="ledOrdSel">
          <option value="0">RGB</option>
          <option value="1">GRB</option>
          <option value="2">BGR</option>
          <option value="3">BRG</option>
          <option value="4">RBG</option>
          <option value="5">GBR</option>
        </select>
      </div>
      <div class="row">
        <span style="font-size:12px;color:var(--mut)">Idle Auto-Sleep:</span>
        <select id="idleSlpSel">
          <option value="0">Off</option>
          <option value="5">5 min</option>
          <option value="10">10 min</option>
          <option value="15">15 min</option>
          <option value="30">30 min</option>
        </select>
        <button class="primary sm" onclick="saveBleCfg()">Apply Config</button>
      </div>
      <div id="cfgMsg" style="font-size:12px;color:var(--mut);margin-top:4px"></div>
      <div class="row">
        <button class="sm" onclick="post('/api/ble_sleep?mode=cooldown')">Sleep Pucks (3.5m)</button>
        <button class="sm ghost" onclick="post('/api/ble_sleep?mode=pause')">Pause BLE</button>
        <button class="sm" onclick="post('/api/ble_sleep?mode=resume')">Resume BLE</button>
      </div>
    </div>
  </div>

  <div class="card" style="margin-bottom:12px">
    <h2>Live Controller View <span id="liveReadout" style="text-transform:none;font-weight:500;color:#8b98a5">Idle &mdash; press physical buttons or click to test</span></h2>
    <div class="ctrl-wrap">
      <svg class="ctrl-svg" viewBox="0 0 640 232" xmlns="http://www.w3.org/2000/svg">
        <!-- Handlebar & Stem silhouette -->
        <rect x="12" y="74" width="616" height="64" rx="28" fill="#121820" stroke="#24303e" stroke-width="2"/>
        <line x1="28" y1="86" x2="612" y2="86" stroke="#1c2633" stroke-width="2" stroke-linecap="round"/>
        <path d="M270 68 Q320 58 370 68 L360 220 Q320 228 280 220 Z" fill="#161f29" stroke="#2a3848" stroke-width="2"/>
        <circle cx="320" cy="106" r="16" fill="#10151c" stroke="#2d3b4c" stroke-width="1.8"/>

        <!-- LEFT PUCK (0x0B) -->
        <g id="puckL">
          <rect x="92" y="42" width="24" height="16" rx="4" transform="rotate(-40 104 50)" fill="#2a333e" stroke="#10151c"/>
          <rect x="214" y="42" width="24" height="16" rx="4" transform="rotate(40 226 50)" fill="#2a333e" stroke="#10151c"/>
          <rect x="92" y="156" width="24" height="16" rx="4" transform="rotate(40 104 164)" fill="#2a333e" stroke="#10151c"/>
          <rect x="214" y="156" width="24" height="16" rx="4" transform="rotate(-40 226 164)" fill="#2a333e" stroke="#10151c"/>
          <path d="M165 24 C214 24 246 58 246 106 C246 142 224 170 198 178 L194 202 C192 215 180 220 165 220 C150 220 138 215 136 202 L132 178 C106 170 84 142 84 106 C84 58 116 24 165 24 Z" fill="#1e242c" stroke="#394452" stroke-width="2.5"/>
          <rect id="lLed" class="pled" x="155" y="34" width="20" height="5" rx="2.5"><title>BLE Connected to Bridge</title></rect>
          <rect x="123" y="64" width="84" height="84" rx="16" transform="rotate(45 165 106)" fill="#151a21" stroke="#2e3844" stroke-width="2"/>
          <g class="cbtn" data-bit="1" onclick="clickSvg(1)">
            <path d="M143 60 L165 44 L187 60 L176 80 L154 80 Z" fill="#232b35" stroke="#34404e" stroke-width="1.2"/>
            <path d="M158 68 L165 59 L172 68" fill="none" stroke="#e6edf3" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>
          </g>
          <g class="cbtn" data-bit="0" onclick="clickSvg(0)">
            <path d="M119 84 L103 106 L119 128 L139 117 L139 95 Z" fill="#232b35" stroke="#34404e" stroke-width="1.2"/>
            <path d="M126 99 L117 106 L126 113" fill="none" stroke="#e6edf3" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>
          </g>
          <g class="cbtn" data-bit="2" onclick="clickSvg(2)">
            <path d="M211 84 L227 106 L211 128 L191 117 L191 95 Z" fill="#232b35" stroke="#34404e" stroke-width="1.2"/>
            <path d="M204 99 L213 106 L204 113" fill="none" stroke="#e6edf3" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>
          </g>
          <g class="cbtn" data-bit="3" onclick="clickSvg(3)">
            <path d="M143 152 L165 168 L187 152 L176 132 L154 132 Z" fill="#232b35" stroke="#34404e" stroke-width="1.2"/>
            <path d="M158 144 L165 153 L172 144" fill="none" stroke="#e6edf3" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>
          </g>
          <g class="cbtn" data-bit="8" onclick="clickSvg(8)">
            <rect x="142" y="182" width="46" height="30" rx="10" fill="#262f3a" stroke="#3b4757" stroke-width="1.4"/>
            <line x1="157" y1="197" x2="173" y2="197" stroke="#e6edf3" stroke-width="2.8" stroke-linecap="round"/>
          </g>
        </g>

        <!-- RIGHT PUCK (0x0A) -->
        <g id="puckR">
          <rect x="402" y="42" width="24" height="16" rx="4" transform="rotate(-40 414 50)" fill="#2a333e" stroke="#10151c"/>
          <rect x="524" y="42" width="24" height="16" rx="4" transform="rotate(40 536 50)" fill="#2a333e" stroke="#10151c"/>
          <rect x="402" y="156" width="24" height="16" rx="4" transform="rotate(40 414 164)" fill="#2a333e" stroke="#10151c"/>
          <rect x="524" y="156" width="24" height="16" rx="4" transform="rotate(-40 536 164)" fill="#2a333e" stroke="#10151c"/>
          <path d="M475 24 C524 24 556 58 556 106 C556 142 534 170 508 178 L504 202 C502 215 490 220 475 220 C460 220 448 215 446 202 L442 178 C416 170 394 142 394 106 C394 58 426 24 475 24 Z" fill="#1e242c" stroke="#394452" stroke-width="2.5"/>
          <rect id="rLed" class="pled" x="465" y="34" width="20" height="5" rx="2.5"><title>BLE Connected to Bridge</title></rect>
          <rect x="433" y="64" width="84" height="84" rx="16" transform="rotate(45 475 106)" fill="#151a21" stroke="#2e3844" stroke-width="2"/>
          <g class="cbtn" data-bit="6" onclick="clickSvg(6)">
            <circle cx="475" cy="70" r="15" fill="#18b6e0" stroke="#0c6e8a" stroke-width="1.5"/>
            <text x="475" y="75" text-anchor="middle" fill="#fff" font-size="14" font-weight="700" font-family="sans-serif">Y</text>
          </g>
          <g class="cbtn" data-bit="7" onclick="clickSvg(7)">
            <circle cx="439" cy="106" r="15" fill="#ea6624" stroke="#9c3f10" stroke-width="1.5"/>
            <text x="439" y="111" text-anchor="middle" fill="#fff" font-size="14" font-weight="700" font-family="sans-serif">Z</text>
          </g>
          <g class="cbtn" data-bit="4" onclick="clickSvg(4)">
            <circle cx="511" cy="106" r="15" fill="#32c462" stroke="#1b7d3b" stroke-width="1.5"/>
            <text x="511" y="111" text-anchor="middle" fill="#fff" font-size="14" font-weight="700" font-family="sans-serif">A</text>
          </g>
          <g class="cbtn" data-bit="5" onclick="clickSvg(5)">
            <circle cx="475" cy="142" r="15" fill="#cf3a9b" stroke="#851c60" stroke-width="1.5"/>
            <text x="475" y="147" text-anchor="middle" fill="#fff" font-size="14" font-weight="700" font-family="sans-serif">B</text>
          </g>
          <g class="cbtn" data-bit="12" onclick="clickSvg(12)">
            <rect x="452" y="182" width="46" height="30" rx="10" fill="#262f3a" stroke="#3b4757" stroke-width="1.4"/>
            <line x1="467" y1="197" x2="483" y2="197" stroke="#e6edf3" stroke-width="2.8" stroke-linecap="round"/>
            <line x1="475" y1="189" x2="475" y2="205" stroke="#e6edf3" stroke-width="2.8" stroke-linecap="round"/>
          </g>
        </g>
      </svg>
    </div>
  </div>

  <div class="card" style="margin-bottom:12px">
    <h2>Desk Virtual Test (Sends Real OBC Frames)</h2>
    <div class="row" style="margin-top:0">
      <button class="sm" onclick="testBtn(1)">Shift Up (+)</button>
      <button class="sm" onclick="testBtn(2)">Shift Down (-)</button>
      <button class="sm" onclick="testBtn(24)">Steer Left</button>
      <button class="sm" onclick="testBtn(25)">Steer Right</button>
      <button class="sm" onclick="testBtn(16)">Up</button>
      <button class="sm" onclick="testBtn(17)">Down</button>
      <button class="sm" onclick="testBtn(20)">Select</button>
      <button class="sm" onclick="testBtn(21)">Back</button>
      <button class="sm" onclick="testBtn(64)">Camera</button>
      <button class="sm" onclick="testBtn(22)">Menu</button>
    </div>
  </div>

  <div class="grid">
    <div class="card">
      <h2>Button Mapping (Persisted in NVS)
        <span>
          <button class="sm ghost" onclick="applyPreset('mywhoosh_obc')">MyWhoosh (OBC)</button>
          <button class="sm ghost" onclick="applyPreset('zwift_kb')">Zwift Keyboard</button>
          <button class="sm ghost" onclick="applyPreset('rouvy_kb')">Rouvy</button>
          <button class="sm ghost" onclick="applyPreset('media')">Media / Spotify</button>
          <button class="sm ghost" onclick="applyPreset('swap_shift')">Swap +/-</button>
          <button class="sm ghost" onclick="applyPreset('right_emergency')">Right Emergency</button>
        </span>
      </h2>
      <div class="tbl-wrap">
        <table>
          <thead><tr><th>Click Button</th><th>OBC Action</th><th>BLE HID Key</th></tr></thead>
          <tbody id="mapBody"></tbody>
        </table>
      </div>
      <div class="row">
        <button class="primary sm" onclick="saveMap()">Save Mapping</button>
        <button class="sm ghost" onclick="applyPreset('mywhoosh_obc')">Reset Defaults</button>
      </div>
    </div>

    <div class="card">
      <h2>Live Event History (Newest First)</h2>
      <div class="tbl-wrap">
        <table>
          <thead><tr><th>#</th><th>Time</th><th>Src</th><th>Button</th><th>Action</th><th>Edge</th></tr></thead>
          <tbody id="evBody"></tbody>
        </table>
      </div>
    </div>
  </div>

  <div class="grid" id="bottomGrid">
    <div class="card" id="wifiCard">
      <h2>Wi-Fi Configuration <span id="wifiSaved" style="text-transform:none;font-weight:500">-</span></h2>
      <div class="row" style="margin-top:0">
        <input type="text" id="wifiSsidInp" style="flex:1;min-width:160px" maxlength="32" placeholder="2.4 GHz Wi-Fi SSID">
        <input type="password" id="wifiPassInp" style="flex:1;min-width:160px" maxlength="63" placeholder="Wi-Fi Password (blank if open)">
      </div>
      <div class="row">
        <button class="primary sm" onclick="saveWifi()">Save Wi-Fi &amp; Reboot</button>
        <button class="sm ghost" onclick="clearWifi()">Forget Wi-Fi</button>
        <span id="wifiMsg" style="font-size:12px;color:var(--mut)"></span>
      </div>
    </div>

    <div class="card" id="zwiftCard">
      <h2>Zwift Left-Puck Auto-Unlock (Optional) <span id="zwiftMeta" style="text-transform:none;font-weight:500">-</span></h2>
      <div style="font-size:12px;color:var(--mut);margin-bottom:8px">
        Optional: sign in with a free Zwift account so the bridge signs <code>0xFF 03</code> Left-puck D-Lock challenges directly over TLS. Only an OAuth refresh token is stored in NVS (password is never saved).
      </div>
      <div class="row" style="margin-top:0">
        <input type="email" id="zwEmailInp" style="flex:1;min-width:160px" placeholder="Zwift Email">
        <input type="password" id="zwPassInp" style="flex:1;min-width:160px" placeholder="Zwift Password">
      </div>
      <div class="row">
        <button class="primary sm" onclick="zwiftLogin()">Sign In &amp; Unlock Left</button>
        <button class="sm ghost" onclick="zwiftLogout()">Sign Out / Clear Token</button>
        <span id="zwiftMsg" style="font-size:12px;color:var(--mut)"></span>
      </div>
    </div>

    <div class="card" id="otaCard">
      <h2>Firmware &amp; Browser OTA Update <span id="otaMeta" style="text-transform:none;font-weight:500">-</span></h2>
      <div class="row" style="margin-top:0">
        <span style="font-size:12px;color:var(--mut)">GitHub Repo:</span>
        <input type="text" id="ghRepoInp" style="width:230px" placeholder="owner/repo">
        <button class="sm ghost" onclick="saveGhRepo()">Save Repo</button>
        <button class="sm" onclick="checkUpdates()">Check for Updates</button>
      </div>
      <div id="updBox" style="display:none;margin-top:8px;padding:8px 10px;border-radius:7px;background:#131a22;border:1px solid var(--line);font-size:12.5px"></div>
      <div class="row">
        <input type="file" id="otaFile" accept=".bin">
        <button class="primary sm" onclick="uploadOta()">Upload &amp; Flash OTA</button>
        <span id="otaMsg" style="font-size:12px;color:var(--mut)"></span>
      </div>
      <div class="pbar" id="otaBar"><div id="otaFill"></div></div>
    </div>
  </div>
  <div style="margin-top:12px;text-align:center;font-size:12px;color:var(--mut)">
    OpenClick Bridge &mdash; Independent open-source firmware (MIT). Not affiliated with or endorsed by Zwift, Inc. or MyWhoosh.
  </div>
</div>
<script>
const OBC_OPTS = [
  [0,"NONE"],[1,"SHIFT_UP"],[2,"SHIFT_DOWN"],[16,"UP"],[17,"DOWN"],
  [18,"LEFT"],[19,"RIGHT"],[20,"SELECT"],[21,"BACK"],[22,"MENU"],
  [23,"HOME"],[24,"STEER_LEFT"],[25,"STEER_RIGHT"],[64,"CAMERA"],[68,"HUD"]
];
const HID_OPTS = [
  [0,"NONE"],[1,"+ (Shift+=)"],[2,"="],[3,"-"],[4,". (Period)"],[5,", (Comma)"],
  [6,"I"],[7,"K"],[8,"UP"],[9,"DOWN"],[10,"LEFT"],[11,"RIGHT"],
  [12,"SPACE"],[13,"ENTER"],[14,"ESC"],[15,"TAB"],[16,"C"],[17,"M"],
  [18,"H"],[19,"1"],[20,"3"],[21,"G"],[22,"F10"],[23,"KP +"],[24,"KP -"],
  [25,"VOL_UP"],[26,"VOL_DOWN"],[27,"MUTE"],[28,"PLAY_PAUSE"],
  [29,"NEXT_TRACK"],[30,"PREV_TRACK"],[31,"TV_MENU"]
];
const BITS = [
  [12,"SHIFT_R (+)"],[8,"SHIFT_L (-)"],[0,"LEFT"],[2,"RIGHT"],
  [1,"UP"],[3,"DOWN"],[4,"A"],[5,"B"],[6,"Y"],[7,"Z"]
];
let cfgInitialized = false;
let liveMap = {};
let liveHidMap = {};
let lastSeenSeq = -1;
let lastLiveSeq = 0;
let statusInFlight = false;
const flashUntil = new Array(16).fill(0);
let curFwVer = 'v1.2.0';
const OBC_NAME_MAP = Object.fromEntries(OBC_OPTS);
const HID_NAME_MAP = Object.fromEntries(HID_OPTS);
const OBC_SPEC_NAMES = {
  0x01:'SHIFT_UP', 0x02:'SHIFT_DOWN', 0x03:'GEAR_SET',
  0x10:'UP', 0x11:'DOWN', 0x12:'LEFT', 0x13:'RIGHT',
  0x14:'SELECT', 0x15:'BACK', 0x16:'MENU', 0x17:'HOME',
  0x18:'STEER_LEFT', 0x19:'STEER_RIGHT',
  0x20:'ERG_UP', 0x21:'ERG_DOWN', 0x22:'ERG_TOGGLE',
  0x23:'PAUSE', 0x24:'SKIP_INTERVAL', 0x25:'WORKOUT_INTENSITY_UP', 0x26:'WORKOUT_INTENSITY_DOWN',
  0x30:'EMOTE_1', 0x31:'EMOTE_2', 0x32:'EMOTE_3', 0x33:'EMOTE_4', 0x34:'EMOTE_5', 0x35:'EMOTE_6',
  0x36:'LAP', 0x37:'UTURN', 0x38:'POWERUP', 0x39:'BELL',
  0x40:'CAMERA', 0x41:'CAMERA_1', 0x42:'CAMERA_2', 0x43:'CAMERA_3', 0x44:'HUD'
};
function fmtObcBtn(id){
  const hex = '0x' + Number(id).toString(16).toUpperCase().padStart(2,'0');
  return OBC_SPEC_NAMES[id] ? `${hex} (${OBC_SPEC_NAMES[id]})` : hex;
}

function escHtml(s){
  return String(s == null ? '' : s)
    .replace(/&/g,'&amp;')
    .replace(/</g,'&lt;')
    .replace(/>/g,'&gt;')
    .replace(/"/g,'&quot;');
}

function cmpSemver(a, b){
  const pa = String(a||'').replace(/^v/i,'').split('.').map(n=>parseInt(n,10)||0);
  const pb = String(b||'').replace(/^v/i,'').split('.').map(n=>parseInt(n,10)||0);
  for(let i=0;i<3;i++){
    if((pa[i]||0) !== (pb[i]||0)) return (pa[i]||0) - (pb[i]||0);
  }
  return 0;
}

function saveGhRepo(){
  const val = document.getElementById('ghRepoInp').value.trim();
  cfgInitialized = false;
  post('/api/config?gh_repo=' + encodeURIComponent(val));
}

async function checkUpdates(){
  const repo = document.getElementById('ghRepoInp').value.trim() || 'joshhills/openclick-bridge';
  const box = document.getElementById('updBox');
  const ub = document.getElementById('updBadge');
  box.style.display = 'block';
  box.textContent = `Checking github.com/${repo}/releases/latest ...`;
  try{
    const r = await fetch(`https://api.github.com/repos/${repo}/releases/latest`, {
      headers: {'Accept':'application/vnd.github+json'}
    });
    if(r.status === 404){
      ub.style.display = 'none';
      box.textContent = `No published releases found yet on github.com/${repo}.`;
      return;
    }
    if(!r.ok){
      box.textContent = `GitHub API returned HTTP ${r.status}.`;
      return;
    }
    const rel = await r.json();
    const tag = rel.tag_name || 'unknown';
    const isNewer = cmpSemver(tag, curFwVer) > 0;
    box.replaceChildren();
    const hdr = document.createElement('div');
    hdr.style.fontWeight = '600';
    if(isNewer){
      ub.textContent = `Update ${tag}`;
      ub.style.display = 'inline-block';
      hdr.style.color = '#56d364';
      hdr.textContent = `New release available: ${tag} (current: ${curFwVer})`;
    }else{
      ub.style.display = 'none';
      hdr.style.color = '#e6edf3';
      hdr.textContent = `Up to date (${curFwVer}; latest release: ${tag})`;
    }
    box.appendChild(hdr);
    if(rel.body){
      const notes = document.createElement('pre');
      notes.style.cssText = 'margin:6px 0;white-space:pre-wrap;font:12px/1.4 monospace;color:#8b98a5;max-height:120px;overflow:auto';
      notes.textContent = rel.body.slice(0, 600);
      box.appendChild(notes);
    }
    const assets = Array.isArray(rel.assets) ? rel.assets : [];
    const binAsset = assets.find(a => a && typeof a.name === 'string' && a.name.endsWith('.bin') && !a.name.includes('merged'));
    const linkRow = document.createElement('div');
    linkRow.style.marginTop = '6px';
    const a = document.createElement('a');
    a.href = (binAsset && binAsset.browser_download_url) ? binAsset.browser_download_url : (rel.html_url || `https://github.com/${repo}/releases`);
    a.target = '_blank';
    a.rel = 'noopener noreferrer';
    a.style.color = '#38bdf8';
    a.textContent = binAsset ? `Download ${binAsset.name} (then select below to flash via /update)` : `View ${tag} on GitHub`;
    linkRow.appendChild(a);
    box.appendChild(linkRow);
  }catch(err){
    box.textContent = 'Update check failed (offline or CORS blocked).';
  }
}

function clickSvg(bit){
  flashUntil[bit] = Date.now() + 240;
  const el = document.querySelector(`.cbtn[data-bit="${bit}"]`);
  if(el){ el.classList.add('lit'); }
  post('/api/test_btn?bit=' + bit);
}

async function pollLive(){
  try{
    const r = await fetch(`/api/live?since=${lastLiveSeq}`, {cache:'no-store'});
    const d = await r.json();
    const now = Date.now();
    if(d.seq < lastLiveSeq) lastLiveSeq = 0;
    const pulse = (lastLiveSeq === 0) ? (d.lit || 0) : (d.pulse || 0);
    const held = d.held || 0;
    document.getElementById('lLed').classList.toggle('on', !!d.l);
    document.getElementById('rLed').classList.toggle('on', !!d.r);
    const active = [];
    for(const [bit,label] of BITS){
      if(((pulse >> bit) & 1) === 1 || ((held >> bit) & 1) === 1){
        flashUntil[bit] = now + 240;
      }
      const isLit = ((held >> bit) & 1) === 1 || now < flashUntil[bit];
      const el = document.querySelector(`.cbtn[data-bit="${bit}"]`);
      if(el) el.classList.toggle('lit', isLit);
      if(isLit){
        const obcAct = OBC_NAME_MAP[liveMap[String(bit)]] || 'NONE';
        const hidAct = HID_NAME_MAP[liveHidMap[String(bit)]] || 'NONE';
        active.push(`${label} -> ${obcAct} / ${hidAct}`);
      }
    }
    const ro = document.getElementById('liveReadout');
    ro.textContent = active.length ? active.join(' | ') : 'Idle — press physical buttons or click to test';
    ro.style.color = active.length ? '#38bdf8' : '#8b98a5';
    lastLiveSeq = d.seq || 0;
    if(lastSeenSeq !== -1 && d.seq !== lastSeenSeq){
      refresh();
    }
    lastSeenSeq = d.seq;
  }catch(err){}
  finally{ setTimeout(pollLive, document.hidden ? 500 : 75); }
}

function buildMapTable(curMap, curHid){
  const tb = document.getElementById('mapBody');
  if(!tb.children.length){
    const obcOpts = OBC_OPTS.map(([v,n])=>`<option value="${v}">${n}</option>`).join('');
    const hidOpts = HID_OPTS.map(([v,n])=>`<option value="${v}">${n}</option>`).join('');
    for(const [bit,label] of BITS){
      const tr = document.createElement('tr');
      tr.innerHTML = `<td><code>${label}</code></td><td><select id="m_${bit}">${obcOpts}</select></td><td><select id="h_${bit}">${hidOpts}</select></td>`;
      tb.appendChild(tr);
    }
  }
  if(!cfgInitialized){
    for(const [bit] of BITS){
      const el = document.getElementById('m_'+bit);
      if(el && curMap[String(bit)] !== undefined) el.value = String(curMap[String(bit)]);
      const hel = document.getElementById('h_'+bit);
      if(hel && curHid && curHid[String(bit)] !== undefined) hel.value = String(curHid[String(bit)]);
    }
  }
}

function setSlotCard(prefix, p){
  const b = document.getElementById(prefix+'Badge');
  b.textContent = p.sleep_in_s > 0 ? `SLEEP (${p.sleep_in_s}s)` : p.state;
  b.className = 'pill ' + (p.state === 'CONNECTED' ? 'ok' : (p.state === 'DISABLED' ? 'mut' : 'warn'));
  document.getElementById(prefix+'Mac').textContent = `${p.puck_id} / ${p.mac}`;
  document.getElementById(prefix+'Ser').textContent = p.serial;
  document.getElementById(prefix+'Fw').textContent =
    (p.fw_rev && p.fw_rev !== '-') ? `FW ${p.fw_rev} / HW ${p.hw_rev}` : '-';
  const batEl = document.getElementById(prefix+'Bat');
  const batS = p.battery >= 0 ? `${p.battery}%` : '-';
  const upS = p.state === 'CONNECTED' ? `${p.uptime_s}s` : '-';
  if(p.battery >= 0 && p.battery <= 15){
    batEl.innerHTML = `<span style="color:#ff7b72">${batS} LOW!</span> / ${upS}`;
  }else if(p.battery >= 0 && p.battery <= 20){
    batEl.innerHTML = `<span style="color:#e3b341">${batS} LOW</span> / ${upS}`;
  }else{
    batEl.textContent = `${batS} / ${upS}`;
  }
  document.getElementById(prefix+'Stats').textContent = `${p.keepalives} / ${p.challenges} / ${p.resets||0}`;
}

async function post(url){
  await fetch(url,{method:'POST'});
  refresh();
}
function applyLedPreset(){
  const v = document.getElementById('ledPresetSel').value;
  if(v === 'custom') return;
  const [pin, ord] = v.split(',');
  document.getElementById('ledPinInp').value = pin;
  document.getElementById('ledOrdSel').value = ord;
}
function testBtn(obcId){ post('/api/test_btn?obc='+obcId); }
async function saveBleCfg(){
  const om = document.getElementById('outModeSel').value;
  const m = document.getElementById('modeSel').value;
  const k = document.getElementById('kaChk').checked ? 1 : 0;
  const lr = document.getElementById('leftRstChk').checked ? 1 : 0;
  const l = document.getElementById('ledChk').checked ? 1 : 0;
  const lp = document.getElementById('ledPinInp').value;
  const lo = document.getElementById('ledOrdSel').value;
  const r = document.getElementById('rideSlpChk').checked ? 1 : 0;
  const i = document.getElementById('idleSlpSel').value;
  const msg = document.getElementById('cfgMsg');
  cfgInitialized = false;
  const resp = await fetch(`/api/config?out_mode=${om}&mode=${m}&ka=${k}&left_rst=${lr}&led=${l}&led_pin=${lp}&led_order=${lo}&ride_sleep=${r}&idle_sleep=${i}`, {method:'POST'});
  const data = await resp.json().catch(()=>({}));
  if(data.rebooting){
    msg.textContent = 'Output mode changed — rebooting ESP32... reloading in 6s';
    setTimeout(()=>location.reload(), 6000);
  }else{
    msg.textContent = 'Saved.';
    setTimeout(()=>{ if(msg.textContent==='Saved.') msg.textContent=''; }, 2500);
    refresh();
  }
}
function saveMap(){
  const qs = BITS.map(([bit])=>`map_${bit}=${document.getElementById('m_'+bit).value}&hid_${bit}=${document.getElementById('h_'+bit).value}`).join('&');
  cfgInitialized = false;
  post('/api/config?'+qs);
}
function applyPreset(name){
  cfgInitialized = false;
  post('/api/config?preset='+name);
}

async function saveWifi(){
  const ssid = document.getElementById('wifiSsidInp').value.trim();
  const pass = document.getElementById('wifiPassInp').value;
  const msg = document.getElementById('wifiMsg');
  if(!ssid){ msg.textContent = 'Enter a Wi-Fi SSID.'; return; }
  msg.textContent = 'Saving to NVS & rebooting...';
  try{
    const body = 'ssid=' + encodeURIComponent(ssid) + '&pass=' + encodeURIComponent(pass);
    const r = await fetch('/api/wifi', {
      method: 'POST',
      headers: {'Content-Type':'application/x-www-form-urlencoded'},
      body
    });
    const res = await r.json();
    if(r.ok && res.ok){
      msg.textContent = 'Saved! Rebooting onto your Wi-Fi (http://openclick-bridge.local/)...';
    }else{
      msg.textContent = res.error || 'Save failed.';
    }
  }catch(err){
    msg.textContent = 'Save error.';
  }
}

async function clearWifi(){
  if(!confirm('Forget saved NVS Wi-Fi credentials and reboot into OpenClick-Setup AP (192.168.4.1)?')) return;
  const msg = document.getElementById('wifiMsg');
  msg.textContent = 'Clearing credentials & rebooting into OpenClick-Setup AP...';
  try{
    await fetch('/api/wifi', {
      method: 'POST',
      headers: {'Content-Type':'application/x-www-form-urlencoded'},
      body: 'clear=1'
    });
  }catch(err){}
}

async function zwiftLogin(){
  const email = document.getElementById('zwEmailInp').value.trim();
  const pass = document.getElementById('zwPassInp').value;
  const msg = document.getElementById('zwiftMsg');
  if(!email || !pass){ msg.textContent = 'Enter email and password first.'; return; }
  msg.textContent = 'Signing in to Zwift over TLS (may take a few seconds)...';
  try{
    const body = 'email=' + encodeURIComponent(email) + '&password=' + encodeURIComponent(pass);
    const r = await fetch('/api/zwift_login', {
      method: 'POST',
      headers: {'Content-Type':'application/x-www-form-urlencoded'},
      body
    });
    const res = await r.json().catch(()=>({}));
    if(r.ok && res.ok){
      document.getElementById('zwPassInp').value = '';
      msg.textContent = res.reset_left
        ? 'Signed in! Rebooted Left (0x18) to unlock...'
        : 'Signed in! Next Left connect will auto-unlock.';
    }else{
      msg.textContent = res.error || 'Sign-in failed.';
    }
  }catch(err){
    msg.textContent = 'Sign-in network error.';
  }
}

async function zwiftLogout(){
  const msg = document.getElementById('zwiftMsg');
  try{
    const r = await fetch('/api/zwift_logout', {method:'POST'});
    if(r.ok) msg.textContent = 'Cleared ESP32 token from NVS. Note: an already-unlocked Left puck stays unlocked for several hours until its hardware timer expires.';
  }catch(err){
    msg.textContent = 'Sign-out error.';
  }
}

function uploadOta(){
  const inp = document.getElementById('otaFile');
  if(!inp.files.length){ alert('Select a compiled .bin firmware file first.'); return; }
  const msg = document.getElementById('otaMsg');
  const bar = document.getElementById('otaBar');
  const fill = document.getElementById('otaFill');
  bar.style.display = 'block';
  fill.style.width = '0%';
  msg.textContent = 'Uploading & flashing...';

  const fd = new FormData();
  fd.append('firmware', inp.files[0]);
  const xhr = new XMLHttpRequest();
  xhr.open('POST', '/update', true);
  xhr.upload.onprogress = e => {
    if(e.lengthComputable){
      const pct = Math.round((e.loaded / e.total) * 100);
      fill.style.width = pct + '%';
      msg.textContent = `Flashing: ${pct}%`;
    }
  };
  xhr.onload = () => {
    if(xhr.status === 200){
      msg.textContent = 'OTA complete! Rebooting ESP32... reloading in 7s';
      setTimeout(()=>location.reload(), 7000);
    }else{
      msg.textContent = 'OTA failed: ' + xhr.responseText;
    }
  };
  xhr.onerror = () => { msg.textContent = 'OTA upload error'; };
  xhr.send(fd);
}

async function refresh(){
  if(statusInFlight) return;
  statusInFlight = true;
  try{
    const r = await fetch('/api/status', {cache:'no-store'});
    const d = await r.json();
    const badge = document.getElementById('badge');
    if(d.wifi.ap_mode){
      badge.className='pill warn'; badge.textContent=`SETUP AP (${d.wifi.ip})`;
    }else if(d.ble.paused){
      badge.className='pill mut';
      badge.textContent = d.ble.resume_in_s > 0 ? `SLEEPING (${d.ble.resume_in_s}s)` : 'BLE PAUSED';
    }else if(d.ble.connected_count > 0 && ((d.obc.enabled && d.obc.clients.length > 0) || (d.hid && d.hid.connected))){
      badge.className='pill ok'; badge.textContent=`BRIDGED (${d.ble.connected_count} PUCK${d.ble.connected_count>1?'S':''})`;
    }else if(d.ble.connected_count > 0){
      badge.className='pill warn'; badge.textContent=`${d.ble.connected_count} PUCK${d.ble.connected_count>1?'S':''} CONNECTED`;
    }else{
      badge.className='pill bad'; badge.textContent='SCANNING BLE';
    }
    curFwVer = d.fw_version || 'v1.2.0';
    document.getElementById('fwBadge').textContent = curFwVer;
    const zm = document.getElementById('zwiftMeta');
    if(d.zwift){
      const z = d.zwift;
      if(z.auth_dead){
        zm.textContent = 'Session expired — sign in again';
        zm.style.color = '#f85149';
      }else if(z.solving){
        zm.textContent = 'Signing challenge...';
        zm.style.color = '#d29922';
      }else if(z.signed_in && z.solves_ok > 0){
        zm.textContent = `Unlocked (${z.last_reply_len} B reply, ${z.last_solve_age_s}s ago)`;
        zm.style.color = '#3fb950';
      }else if(z.signed_in && z.last_error){
        zm.textContent = `Signed in — ${z.last_error}`;
        zm.style.color = '#d29922';
      }else if(z.signed_in){
        zm.textContent = z.ntp_synced ? 'Signed in — waiting for challenge' : 'Signed in — syncing clock...';
        zm.style.color = '#3fb950';
      }else{
        zm.textContent = 'Not signed in (optional)';
        zm.style.color = '';
      }
    }
    const apBan = document.getElementById('apBanner');
    apBan.style.display = d.wifi.ap_mode ? 'block' : 'none';
    const wifiCard = document.getElementById('wifiCard');
    const bottomGrid = document.getElementById('bottomGrid');
    if(d.wifi.ap_mode && wifiCard.previousElementSibling !== apBan){
      apBan.after(wifiCard);
      wifiCard.style.marginBottom = '12px';
    }else if(!d.wifi.ap_mode && wifiCard.parentElement !== bottomGrid){
      bottomGrid.prepend(wifiCard);
      wifiCard.style.marginBottom = '';
    }
    document.getElementById('wifiSaved').textContent =
      d.wifi.has_creds ? `Saved: ${d.wifi.configured_ssid}` : 'No saved Wi-Fi';
    document.getElementById('sub').textContent =
      `Device: ${d.device_id} | Slot: ${d.ota_part} | Uptime: ${Math.floor(d.uptime_ms/1000)}s | Idle: ${d.ble.idle_s}s | RSSI: ${d.wifi.rssi} dBm`;
    document.getElementById('otaMeta').textContent =
      `${d.fw_version} | Active slot: ${d.ota_part} | Free heap: ${Math.round(d.free_heap/1024)} KB`;

    setSlotCard('l', d.ble.left);
    setSlotCard('r', d.ble.right);

    const sb = document.getElementById('sleepBanner');
    if(d.ble.paused){
      sb.style.display = 'block';
      sb.textContent = d.ble.resume_in_s > 0
        ? `Sleep cooldown (${d.ble.pause_reason}): scanning resumes in ${d.ble.resume_in_s}s (or when MyWhoosh connects)`
        : `BLE paused (${d.ble.pause_reason}): click Resume BLE to reconnect`;
    }else{
      sb.style.display = 'none';
    }

    document.getElementById('wifiInfo').textContent = `${d.wifi.ssid} (${d.wifi.ip})`;
    document.getElementById('mdnsInfo').textContent = d.obc.enabled ? `${d.wifi.mdns}:36867` : `${d.wifi.mdns}:80 (OBC off)`;
    document.getElementById('scanInfo').textContent = `${d.ble.scan_mode} / ${d.ble.deduped}`;
    document.getElementById('obcSent').textContent = d.obc.enabled ? `${d.obc.packets_sent} / ${d.obc.clients.length}` : 'Disabled';
    document.getElementById('hidInfo').textContent = (d.hid && d.hid.enabled)
      ? (d.hid.connected ? `Connected (${d.hid.peer}, ${d.hid.packets_sent} tx)` : `${d.hid.advertising ? 'Advertising' : 'Idle'} "${d.hid.name}" (${d.hid.packets_sent} tx)`)
      : 'Disabled';
    document.getElementById('obcClients').innerHTML = !d.obc.enabled
      ? 'OpenBikeControl server off (Bluetooth HID mode active).'
      : (d.obc.clients.length
          ? d.obc.clients.map(c=>{
              const hdr = `<code>${escHtml(c.app_id)} v${escHtml(c.version)}</code> from ${escHtml(c.ip)} (pings: ${escHtml(c.pings)})`;
              const btns = Array.isArray(c.supported_btns) ? c.supported_btns : [];
              const sup = !c.has_app_info
                ? 'AppInfo pending...'
                : (btns.length
                    ? `Supported (${escHtml(c.supported_total ?? btns.length)}): ${btns.map(b=>escHtml(fmtObcBtn(b))).join(', ')}`
                    : 'Supported: none advertised');
              return `<div>${hdr}<div style="font-size:11.5px;color:var(--mut);margin-top:2px">${sup}</div></div>`;
            }).join('')
          : 'Waiting for OpenBikeControl app on port 36867...');

    buildMapTable(d.map, d.hid_map);
    liveMap = d.map;
    liveHidMap = d.hid_map || {};
    lastSeenSeq = d.events.length ? d.events[0].seq : 0;
    if(!cfgInitialized){
      document.getElementById('outModeSel').value = String(d.output_mode_id || 0);
      document.getElementById('modeSel').value = String(d.ble.mode_id);
      document.getElementById('kaChk').checked = !!d.ble.ka_enabled;
      document.getElementById('leftRstChk').checked = !!d.ble.left_auto_reset;
      document.getElementById('ledChk').checked = !!d.led_enabled;
      document.getElementById('ledPinInp').value = String(d.led_pin !== undefined ? d.led_pin : 21);
      document.getElementById('ledOrdSel').value = String(d.led_order !== undefined ? d.led_order : 0);
      const lpKey = `${d.led_pin},${d.led_order}`;
      const lpSel = document.getElementById('ledPresetSel');
      lpSel.value = ['21,0','48,1','38,1','-1,0'].includes(lpKey) ? lpKey : 'custom';
      document.getElementById('rideSlpChk').checked = !!d.ble.ride_sleep;
      document.getElementById('idleSlpSel').value = String(d.ble.idle_sleep_min);
      if(d.gh_repo) document.getElementById('ghRepoInp').value = d.gh_repo;
      if(d.wifi.configured_ssid) document.getElementById('wifiSsidInp').value = d.wifi.configured_ssid;
      cfgInitialized = true;
    }

    const evBody = document.getElementById('evBody');
    evBody.innerHTML = d.events.map(e =>
      `<tr><td>${escHtml(e.seq)}</td><td>${(e.ts_ms/1000).toFixed(1)}s</td><td><code>${escHtml(e.src)}</code></td>`+
      `<td>${escHtml(e.btn)}</td><td><code>${escHtml(e.act)}</code></td><td>${e.pressed?'PRESS':'RELEASE'}</td></tr>`
    ).join('');
  }catch(err){}
  finally{ statusInFlight = false; }
}
refresh();
setInterval(refresh, 1500);
pollLive();
</script>
</body>
</html>)HTML";
