# SmartDesk — Desktop Companion

An ESP32 IoT focus beacon and real-time productivity dashboard backed by **Supabase** (Postgres + Realtime) and deployable on **Vercel**.

## Architecture

1. **ESP32 Firmware (`SmartDeskBeacon/SmartDeskBeacon.ino`)**
   - **Hardware pins (ESP32 Dev Module, core 2.0.17)**:
     - Touch sensor: `GPIO 27` (`INPUT_PULLDOWN`, 50 ms debounce)
     - Red LED (`Idle`): `GPIO 25`
     - Green LED (`Focus`): `GPIO 14`
     - Yellow LED (`Break`): `GPIO 26`
     - Passive buzzer: `GPIO 33` (`tone` at `2200 Hz` for `250 ms`)
   - **Offline Hotspot**: Always serves the local `PROGMEM` dashboard at `http://192.168.4.1` (`SmartDesk-Focus` / `focus1234`).
   - **Cloud Sync**: When `WIFI_SSID` and `WIFI_PASSWORD` are configured in `SmartDeskBeacon.ino`, the ESP32 connects in `WIFI_AP_STA` mode and syncs mode transitions, completed sessions, and 60-second heartbeats to Supabase via `/rest/v1/rpc/sync_device_state`.

2. **Web Dashboard (`src/` + `vite.config.js` + `vercel.json`)**
   - Built with React + Vite + `@supabase/supabase-js`.
   - Subscribes to live **Supabase Realtime** updates on `public.devices` and `public.sessions`.
   - Includes interactive mode controls (`Idle` / `Focus` / `Break`), daily focus goal tracking, recent session analytics chart, telemetry status, and CSV export.

3. **Upload Verification (`SmartDeskUploadTest/SmartDeskUploadTest.ino`)**
   - Minimal serial check (`115200` baud) to verify USB flashing.

## Local Development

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

## Deploying to Vercel

This repository is configured at the root with `package.json` (`npm run build` -> `dist`) and `vercel.json`.
Pushing to `main` triggers Vercel's Vite build automatically.
