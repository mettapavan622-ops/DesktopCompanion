# SmartDesk — Desktop Companion

An ESP32 IoT focus beacon with an **OLED Pomodoro timer**, traffic-light LEDs, buzzer feedback, built-in local dashboard (`192.168.4.1`), and **two-way Supabase cloud sync** for the **Vercel** web dashboard.

## System Flow

```
Touch sensor (GPIO 27)
    │ Detect a tap (50 ms debounce; release required between taps)
    ▼
ESP32: decide the next status (Idle → Focus → Break → Idle)
    ├── Traffic light LEDs: Red (25), Green (14), Yellow (26)
    ├── Passive buzzer (GPIO 33): tap ack + Pomodoro completion chime
    ├── OLED 128×64 (SDA 21, SCL 22): live MM:SS Pomodoro countdown & progress bar
    ├── Session logger: records start, end, duration (local RAM + Supabase Postgres)
    └── Wi-Fi AP + built-in web server (192.168.4.1) & Supabase HTTPS sync
                  │
                  ▼
        Laptop / Vercel browser dashboard
        Status • Pomodoro Timer • OLED Mirror • Session History • CSV Export
```

## Hardware Wiring (ESP32 Dev Module, core 2.0.17)

| Component | GPIO Pin | Notes |
| --- | --- | --- |
| Capacitive Touch Sensor | `GPIO 27` | `INPUT_PULLDOWN`, active high |
| Red LED (`Idle`) | `GPIO 25` | Active high |
| Yellow LED (`Break`) | `GPIO 26` | Active high |
| Green LED (`Focus`) | `GPIO 14` | Active high |
| Passive Buzzer | `GPIO 33` | `tone()` at `2200 Hz` (tap) / `2600–3200 Hz` (chime) |
| OLED Display (SSD1306 128×64) | `SDA 21`, `SCL 22` | I2C address `0x3C` |

### Required Arduino Libraries
Install in Arduino IDE (**Sketch → Include Library → Manage Libraries**):
- `Adafruit SSD1306`
- `Adafruit GFX Library`
- `Adafruit BusIO` (dependency)

> Set `#define ENABLE_OLED 0` in `SmartDeskBeacon/SmartDeskBeacon.ino` if you need to compile temporarily without an OLED screen.

### Enabling Sync Between ESP32 & Dashboard (Two Options)

1. **Wi-Fi Cloud Sync (Wireless)**
   - Connect to the ESP32 hotspot `SmartDesk-Focus` (`focus1234`), open `http://192.168.4.1`, and enter your **2.4 GHz Wi-Fi SSID & Password** in **Cloud Sync Wi-Fi** (saved in ESP32 NVS flash across reboots) — or set `DEFAULT_WIFI_SSID` / `DEFAULT_WIFI_PASSWORD` in `SmartDeskBeacon/SmartDeskBeacon.ino`.
   - When connected, the ESP32 syncs every tap, Pomodoro auto-completion, and 30s heartbeat to Supabase (`/rest/v1/rpc/sync_device_state`) and polls remote dashboard commands every 6s.

2. **USB Web Serial Bridge (Zero-Wi-Fi Fallback)**
   - Plug the ESP32 into your laptop via USB (with Arduino IDE Serial Monitor closed).
   - On the Vercel dashboard (Chrome or Edge), click **Connect USB ESP32** and select the ESP32 COM port to sync taps, Pomodoro timers, and mode switches in real time over USB.

## Web Dashboard (Local & Vercel)

```bash
npm install
npm run dev
```

Optional `.env` overrides (see `.env.example`):

```env
VITE_SUPABASE_URL=https://tynphyctvfcguncraczo.supabase.co
VITE_SUPABASE_PUBLISHABLE_KEY=sb_publishable_qdaeIYLgE9FSbqyg27wuwQ_g1o51_dO
VITE_DEVICE_ID=smartdesk-01
```

Pushing to `main` automatically builds (`npm run build` → `dist`) on Vercel via `vercel.json`.

## Sync fixes and verification

The ESP32 is the source of truth for mode, completed sessions, and Pomodoro expiry.
Dashboard buttons request a mode; they do not fabricate a completed session or advance
the timer independently. USB frames now include the completed session in the same
`@SYNC:` JSON message as the resulting state. USB displays update directly from device
elapsed time; reconnecting does not restart a running countdown.

Use one cloud writer: when the ESP32 has station Wi-Fi, it sends cloud updates itself.
When it has no station Wi-Fi, a connected USB dashboard bridges updates to Supabase.
Keep only one USB bridge open. Internet connectivity is still required for cloud
history. Failed cloud writes are reported; this version has no durable offline replay.
Clearing cloud history does not reset the hardware's since-boot counters.

The hosted HTTPS dashboard cannot reliably fetch the local HTTP address directly.
Use its USB connection button in desktop Chrome/Edge, or configure internet Wi-Fi
through the local dashboard. Keep Arduino Serial Monitor closed when connecting USB.

The OLED is SSD1306 128×64 on SDA21/SCL22, powered according to its module rating.
The firmware probes both 0x3C and 0x3D, shows mode, countdown, progress and connection
state, and continues if the display is missing. Duration settings survive reboot.

After uploading the current firmware and redeploying the web app:

1. Connect USB from the hosted dashboard and confirm `USB live · OLED detected`.
2. Set focus/break to 1 minute each for testing.
3. Start focus: OLED and dashboard should count down together.
4. Let focus finish: verify exactly one focus session and one transition to break.
5. Disconnect/reconnect USB during a session; the timer should resume the device time.
6. For wireless use, save 2.4 GHz internet Wi-Fi on the local dashboard and check
   Serial Monitor for `Supabase sync OK`; the cloud record must have a last-seen time.

Run `node --test tests/deviceSync.test.js` and `npm run build` for web checks.
