# SmartDesk — Desktop Companion

An ESP32 IoT focus beacon with an **OLED Pomodoro timer**, traffic-light LEDs, buzzer feedback, built-in local dashboard (`192.168.4.1`), and **two-way Supabase cloud sync** for the **Vercel** web dashboard.

## System Flow

```
Touch sensor (GPIO 27)
    │ Detect a tap (with hardware interrupt + 50 ms debounce)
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

> Set `#define ENABLE_OLED 0` in `SmartDeskBeacon/SmartDeskBeacon.ino` if you need to compile temporarily without an OLED screen.

### Enabling Cloud Sync on the ESP32
In `SmartDeskBeacon/SmartDeskBeacon.ino`, fill in your 2.4 GHz Wi-Fi credentials:
```cpp
const char *WIFI_SSID = "your-wifi-ssid";
const char *WIFI_PASSWORD = "your-wifi-password";
```
When connected, the ESP32 syncs every tap, Pomodoro auto-completion, and 60s heartbeat to Supabase (`/rest/v1/rpc/sync_device_state`) and picks up remote mode or Pomodoro timer changes from the Vercel dashboard within ~8 seconds, while keeping `http://192.168.4.1` (`SmartDesk-Focus` / `focus1234`) active.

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
