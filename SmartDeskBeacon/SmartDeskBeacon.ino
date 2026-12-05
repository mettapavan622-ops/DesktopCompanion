#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_timer.h>
#include <string.h>
#include "dashboard.h"

// Set to 0 only if compiling without Adafruit_GFX / Adafruit_SSD1306 installed.
#define ENABLE_OLED 1

#if ENABLE_OLED
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
const int OLED_SDA = 21;
const int OLED_SCL = 22;
Adafruit_SSD1306 display(128, 64, &Wire, -1);
#endif

// Confirmed wiring. Use ESP32 Dev Module with ESP32 core 2.0.17.
const uint8_t TOUCH_PIN = 27, RED_PIN = 25, YELLOW_PIN = 26;
const uint8_t GREEN_PIN = 14, BUZZER_PIN = 33;
const bool TOUCH_ACTIVE_HIGH = true;
const bool LED_ACTIVE_HIGH = true;
const bool BUZZER_ACTIVE_HIGH = true; // Set false if buzzer sounds while idle.
const bool PASSIVE_BUZZER = true;     // Tone mode: steady DC produced only a faint click.

// Local Access Point (always available at http://192.168.4.1)
const char *AP_NAME = "SmartDesk-Focus";
const char *AP_PASSWORD = "focus1234";

// Optional default 2.4 GHz Wi-Fi credentials (can also be set at runtime via http://192.168.4.1 or USB Serial)
const char *DEFAULT_WIFI_SSID = "";
const char *DEFAULT_WIFI_PASSWORD = "";

// Supabase cloud configuration (DesktopCompanion project)
const char *DEVICE_ID = "smartdesk-01";
const char *SUPABASE_URL = "https://tynphyctvfcguncraczo.supabase.co";
const char *SUPABASE_PUBLISHABLE_KEY = "sb_publishable_qdaeIYLgE9FSbqyg27wuwQ_g1o51_dO";
const uint32_t HEARTBEAT_INTERVAL_MS = 30000;
const uint32_t REMOTE_POLL_INTERVAL_MS = 6000;
const uint32_t WIFI_RETRY_INTERVAL_MS = 20000;
const uint32_t SERIAL_SYNC_INTERVAL_MS = 5000;

WebServer server(80);
Preferences prefs;
String staSsid, staPass;

enum Mode { IDLE, FOCUS, BREAK };
Mode mode = IDLE;
struct Session { Mode mode; uint32_t start; uint32_t end; };
const uint8_t MAX_HISTORY = 64;
Session history[MAX_HISTORY];
uint8_t historyCount = 0, historyNext = 0;

uint32_t startedAt = 0, focusSeconds = 0, breakSeconds = 0, focusCount = 0;
uint32_t focusTargetSeconds = 1500; // 25 min Pomodoro default
uint32_t breakTargetSeconds = 300;  // 5 min Break default

bool rawTouch = false, stableTouch = false, armed = false;
bool beeping = false, chimePending = false, oledReady = false, lastSyncOk = false;
bool wasStaConnected = false;
uint32_t rawChangedAt = 0, beepStartedAt = 0, chimeAt = 0;
uint32_t lastHeartbeatAt = 0, lastRemotePollAt = 0, lastOledDrawAt = 0;
uint32_t lastTapAt = 0, lastWifiRetryAt = 0, lastSerialSyncAt = 0;
uint32_t lastDrawnSecond = 0xFFFFFFFF;
Mode lastDrawnMode = IDLE;
String serialLineBuf;

uint32_t uptimeSeconds() { return esp_timer_get_time() / 1000000ULL; }

const char *modeName(Mode value) {
  return value == FOCUS ? "Focus" : value == BREAK ? "Break" : "Idle";
}

uint32_t activeTargetSeconds() {
  return mode == BREAK ? breakTargetSeconds : focusTargetSeconds;
}

uint32_t pomodoroRemainingSeconds() {
  if (mode == IDLE) return focusTargetSeconds;
  const uint32_t elapsed = uptimeSeconds() - startedAt;
  const uint32_t target = activeTargetSeconds();
  return elapsed >= target ? 0 : (target - elapsed);
}

void led(uint8_t pin, bool on) { digitalWrite(pin, on == LED_ACTIVE_HIGH ? HIGH : LOW); }

void stopBeep() {
  if (PASSIVE_BUZZER) noTone(BUZZER_PIN);
  digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? LOW : HIGH);
  beeping = false;
}

void startToneBeep(uint16_t freq, uint16_t durationMs) {
  if (PASSIVE_BUZZER) tone(BUZZER_PIN, freq, durationMs);
  else digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? HIGH : LOW);
  beepStartedAt = millis();
  beeping = true;
}

void updateLights() {
  led(RED_PIN, mode == IDLE);
  led(YELLOW_PIN, mode == BREAK);
  led(GREEN_PIN, mode == FOCUS);
}

void emitSerialSync(const char *completedMode = nullptr, int32_t completedDuration = -1,
                    uint32_t completedStart = 0, uint32_t completedEnd = 0) {
  const uint32_t now = uptimeSeconds();
  const uint32_t elapsed = mode == IDLE ? 0 : now - startedAt;
  // One atomic frame pairs the completed session with its resulting state.
  Serial.printf(
      "@SYNC:{\"mode\":\"%s\",\"uptime\":%lu,\"elapsed\":%lu,\"pomodoroRemaining\":%lu,"
      "\"focusCount\":%lu,\"focusSeconds\":%lu,\"breakSeconds\":%lu,"
      "\"focusTarget\":%lu,\"breakTarget\":%lu,\"wifi\":%s,\"cloud\":%s,\"oled\":%s",
      modeName(mode), (unsigned long)now, (unsigned long)elapsed,
      (unsigned long)pomodoroRemainingSeconds(), (unsigned long)focusCount,
      (unsigned long)focusSeconds, (unsigned long)breakSeconds,
      (unsigned long)focusTargetSeconds, (unsigned long)breakTargetSeconds,
      WiFi.status() == WL_CONNECTED ? "true" : "false",
      lastSyncOk ? "true" : "false", oledReady ? "true" : "false");
  if (completedMode != nullptr && completedDuration >= 0) {
    Serial.printf(
        ",\"completed\":{\"mode\":\"%s\",\"duration\":%ld,\"start\":%lu,\"end\":%lu}",
        completedMode, (long)completedDuration,
        (unsigned long)completedStart, (unsigned long)completedEnd);
  }
  Serial.println("}");
  lastSerialSyncAt = millis();
}

void renderOled(bool force = false) {
#if ENABLE_OLED
  if (!oledReady) return;
  const uint32_t nowMs = millis();
  const uint32_t rem = pomodoroRemainingSeconds();
  if (!force && rem == lastDrawnSecond && mode == lastDrawnMode &&
      uint32_t(nowMs - lastOledDrawAt) < 1000) {
    return;
  }
  lastDrawnSecond = rem;
  lastDrawnMode = mode;
  lastOledDrawAt = nowMs;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(mode == FOCUS ? "FOCUS" : mode == BREAK ? "BREAK" : "IDLE");

  char rightTag[20];
  snprintf(rightTag, sizeof(rightTag), "#%lu %s", (unsigned long)focusCount,
           WiFi.status() == WL_CONNECTED ? (lastSyncOk ? "SYNC" : "WIFI") : "AP");
  int16_t tagWidth = strlen(rightTag) * 6;
  display.setCursor(128 - tagWidth, 0);
  display.print(rightTag);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);

  char clockBuf[12];
  uint32_t mins = rem / 60;
  uint32_t secs = rem % 60;
  snprintf(clockBuf, sizeof(clockBuf), "%02lu:%02lu", (unsigned long)mins, (unsigned long)secs);
  display.setTextSize(3);
  int16_t clockX = (128 - (int16_t)strlen(clockBuf) * 18) / 2;
  if (clockX < 0) clockX = 0;
  display.setCursor(clockX, 16);
  display.print(clockBuf);

  display.drawRect(4, 44, 120, 6, SSD1306_WHITE);
  if (mode != IDLE && activeTargetSeconds() > 0) {
    uint32_t elapsed = uptimeSeconds() - startedAt;
    if (elapsed > activeTargetSeconds()) elapsed = activeTargetSeconds();
    uint16_t fillW = (uint16_t)((elapsed * 116UL) / activeTargetSeconds());
    if (fillW > 0) display.fillRect(6, 46, fillW, 2, SSD1306_WHITE);
  }

  display.setTextSize(1);
  display.setCursor(0, 55);
  if (mode == IDLE) {
    display.print("Tap to start focus");
  } else if (mode == FOCUS) {
    display.print("Tap->Break  Pomodoro");
  } else {
    display.print("Tap->Idle   Recharge");
  }

  display.display();
#endif
}

String jsonEscape(const String &input) {
  String out;
  out.reserve(input.length() + 4);
  for (size_t i = 0; i < input.length(); i++) {
    char c = input[i];
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out;
}

long extractJsonInt(const String &json, const char *key, long fallback) {
  String token = String("\"") + key + "\":";
  int idx = json.indexOf(token);
  if (idx < 0) return fallback;
  int start = idx + token.length();
  while (start < (int)json.length() && (json[start] == ' ' || json[start] == '"')) start++;
  if (start >= (int)json.length() || json[start] == 'n') return fallback;
  return json.substring(start).toInt();
}

String extractJsonString(const String &json, const char *key) {
  String token = String("\"") + key + "\":\"";
  int idx = json.indexOf(token);
  if (idx < 0) return "";
  int start = idx + token.length();
  int end = json.indexOf('"', start);
  if (end < 0) return "";
  return json.substring(start, end);
}

void savePomodoroTargets(long fSec, long bSec) {
  const uint32_t oldFocus = focusTargetSeconds, oldBreak = breakTargetSeconds;
  if (fSec >= 60 && fSec <= 7200) focusTargetSeconds = (uint32_t)fSec;
  if (bSec >= 30 && bSec <= 3600) breakTargetSeconds = (uint32_t)bSec;
  if (oldFocus != focusTargetSeconds || oldBreak != breakTargetSeconds) {
    prefs.begin("smartdesk", false);
    prefs.putUInt("focusSec", focusTargetSeconds);
    prefs.putUInt("breakSec", breakTargetSeconds);
    prefs.end();
  }
}

void applyConfigFromJson(const String &json) {
  savePomodoroTargets(extractJsonInt(json, "focus_target_seconds", focusTargetSeconds),
                      extractJsonInt(json, "break_target_seconds", breakTargetSeconds));
}

void connectStaWifi(bool waitBriefly) {
  if (staSsid.length() == 0) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(staSsid.c_str(), staPass.c_str());
  lastWifiRetryAt = millis();

  if (waitBriefly) {
    Serial.printf("Connecting to Wi-Fi STA: %s", staSsid.c_str());
    uint32_t waitStart = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - waitStart < 8000) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.print("STA Connected. IP: ");
      Serial.println(WiFi.localIP());
    } else {
      Serial.println("STA Wi-Fi pending; will keep retrying in background.");
    }
  }
}

void saveWifiCreds(const String &ssid, const String &pass) {
  staSsid = ssid;
  staPass = pass;
  prefs.begin("smartdesk", false);
  prefs.putString("ssid", staSsid);
  prefs.putString("pass", staPass);
  prefs.end();
  connectStaWifi(false);
}

void syncToSupabase(const char *completedMode, int32_t completedDuration,
                    uint32_t completedStart, uint32_t completedEnd, bool clearPending) {
  if (WiFi.status() != WL_CONNECTED || strlen(SUPABASE_URL) == 0 ||
      strlen(SUPABASE_PUBLISHABLE_KEY) == 0) {
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(5000);

  HTTPClient http;
  http.setReuse(false);
  String endpoint = String(SUPABASE_URL) + "/rest/v1/rpc/sync_device_state";
  if (!http.begin(client, endpoint)) {
    lastSyncOk = false;
    return;
  }

  http.setTimeout(5000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("apikey", SUPABASE_PUBLISHABLE_KEY);

  String payload = "{";
  payload += "\"p_device_id\":\"" + String(DEVICE_ID) + "\",";
  payload += "\"p_mode\":\"" + String(modeName(mode)) + "\",";
  payload += "\"p_uptime_seconds\":" + String(uptimeSeconds()) + ",";
  payload += "\"p_focus_count\":" + String(focusCount) + ",";
  payload += "\"p_focus_seconds\":" + String(focusSeconds) + ",";
  payload += "\"p_break_seconds\":" + String(breakSeconds) + ",";
  payload += "\"p_wifi_ssid\":\"" + jsonEscape(WiFi.SSID()) + "\",";
  payload += "\"p_local_ip\":\"" + WiFi.localIP().toString() + "\",";
  payload += "\"p_source\":\"esp32\",";
  payload += String("\"p_clear_pending\":") + (clearPending ? "true" : "false");
  if (completedMode != nullptr && completedDuration >= 0) {
    payload += ",\"p_completed_mode\":\"" + String(completedMode) + "\"";
    payload += ",\"p_completed_duration\":" + String(completedDuration);
    payload += ",\"p_completed_uptime_start\":" + String(completedStart);
    payload += ",\"p_completed_uptime_end\":" + String(completedEnd);
  }
  payload += "}";

  int httpCode = http.POST(payload);
  if (httpCode > 0 && httpCode < 300) {
    lastSyncOk = true;
    applyConfigFromJson(http.getString());
    Serial.printf("Supabase sync OK (%d)\n", httpCode);
  } else {
    lastSyncOk = false;
    Serial.printf("Supabase sync failed (%d): %s\n", httpCode,
                  (httpCode > 0 ? http.getString() : http.errorToString(httpCode)).c_str());
  }
  http.end();
  lastHeartbeatAt = millis();
  lastRemotePollAt = millis();
  renderOled(true);
}

void setMode(Mode nextMode, bool autoCompleted, bool syncCloud, const char *sourceLabel) {
  if (nextMode == mode) return;
  const uint32_t now = uptimeSeconds();
  const char *completedMode = nullptr;
  int32_t completedDuration = -1;
  uint32_t completedStart = startedAt;
  uint32_t completedEnd = now;

  if (mode != IDLE) {
    history[historyNext] = {mode, startedAt, now};
    historyNext = (historyNext + 1) % MAX_HISTORY;
    if (historyCount < MAX_HISTORY) historyCount++;
    completedMode = modeName(mode);
    completedDuration = int32_t(now - startedAt);
    if (mode == FOCUS) { focusSeconds += now - startedAt; focusCount++; }
    else breakSeconds += now - startedAt;
  }

  mode = nextMode;
  startedAt = now;
  updateLights();

  if (autoCompleted) {
    startToneBeep(2600, 180);
    chimePending = true;
    chimeAt = millis() + 220;
  } else {
    startToneBeep(2200, 220);
  }

  renderOled(true);
  emitSerialSync(completedMode, completedDuration, completedStart, completedEnd);
  Serial.printf("Status (%s): %s | uptime: %lu s | focus sessions: %lu\n",
                sourceLabel, modeName(mode), (unsigned long)now, (unsigned long)focusCount);

  if (syncCloud) {
    syncToSupabase(completedMode, completedDuration, completedStart, completedEnd, strcmp(sourceLabel, "remote") == 0);
  }
}

void advanceMode(bool autoCompleted = false) {
  Mode next = mode == IDLE ? FOCUS : mode == FOCUS ? BREAK : IDLE;
  setMode(next, autoCompleted, true, autoCompleted ? "pomodoro" : "touch");
}

void pollSupabaseCommands() {
  if (WiFi.status() != WL_CONNECTED || strlen(SUPABASE_URL) == 0 ||
      strlen(SUPABASE_PUBLISHABLE_KEY) == 0) {
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(4000);
  HTTPClient http;
  http.setReuse(false);
  String url = String(SUPABASE_URL) + "/rest/v1/devices?id=eq." + String(DEVICE_ID) +
               "&select=pending_mode,focus_target_seconds,break_target_seconds";
  if (!http.begin(client, url)) return;

  http.setTimeout(4000);
  http.addHeader("apikey", SUPABASE_PUBLISHABLE_KEY);

  int code = http.GET();
  if (code == 200) {
    lastSyncOk = true;
    String body = http.getString();
    applyConfigFromJson(body);
    String pending = extractJsonString(body, "pending_mode");
    if (pending.length() > 0) {
      Mode target = pending == "Focus" ? FOCUS : pending == "Break" ? BREAK : IDLE;
      if (target != mode) {
        http.end();
        setMode(target, false, true, "remote");
        return;
      } else {
        http.end();
        syncToSupabase(nullptr, -1, 0, 0, true);
        return;
      }
    }
    renderOled();
  } else {
    lastSyncOk = false;
  }
  http.end();
}

void handleSerialInput() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (serialLineBuf.length() < 160) serialLineBuf += c;
      continue;
    }
    String cmd = serialLineBuf;
    serialLineBuf = "";
    cmd.trim();
    if (cmd.startsWith("@MODE:")) {
      String target = cmd.substring(6);
      target.trim();
      if (target == "Focus") setMode(FOCUS, false, true, "usb-serial");
      else if (target == "Break") setMode(BREAK, false, true, "usb-serial");
      else if (target == "Idle") setMode(IDLE, false, true, "usb-serial");
    } else if (cmd.startsWith("@CONFIG:")) {
      String args = cmd.substring(8);
      int comma = args.indexOf(',');
      if (comma > 0) {
        long fSec = args.substring(0, comma).toInt();
        long bSec = args.substring(comma + 1).toInt();
        savePomodoroTargets(fSec, bSec);
        renderOled(true);
        emitSerialSync();
      }
    } else if (cmd.startsWith("@WIFI:")) {
      String creds = cmd.substring(6);
      int sep = creds.indexOf('|');
      if (sep > 0) {
        saveWifiCreds(creds.substring(0, sep), creds.substring(sep + 1));
        syncToSupabase(nullptr, -1, 0, 0, false);
        emitSerialSync();
      }
    } else if (cmd == "@PING") {
      emitSerialSync();
    }
  }
}

void pollTouch() {
  const uint32_t now = millis();
  if (now < 1500) {
    return;
  }

  const bool touched = digitalRead(TOUCH_PIN) == (TOUCH_ACTIVE_HIGH ? HIGH : LOW);
  if (touched != rawTouch) { rawTouch = touched; rawChangedAt = now; }
  if (uint32_t(now - rawChangedAt) < 50) return;
  if (!rawTouch) {
    armed = true;
  }
  if (stableTouch != rawTouch) {
    stableTouch = rawTouch;
    if (stableTouch && armed && uint32_t(now - lastTapAt) >= 250) {
      armed = false;
      lastTapAt = now;
      advanceMode(false);
    }
  }
}

void sendCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void sendStatus() {
  const uint32_t now = uptimeSeconds();
  String json;
  json.reserve(7500);
  json = "{\"mode\":\""; json += modeName(mode);
  json += "\",\"uptime\":"; json += now;
  json += ",\"elapsed\":"; json += mode == IDLE ? 0 : now - startedAt;
  json += ",\"pomodoroRemaining\":"; json += pomodoroRemainingSeconds();
  json += ",\"focusTargetSeconds\":"; json += focusTargetSeconds;
  json += ",\"breakTargetSeconds\":"; json += breakTargetSeconds;
  json += ",\"focusCount\":"; json += focusCount;
  json += ",\"focusSeconds\":"; json += focusSeconds;
  json += ",\"breakSeconds\":"; json += breakSeconds;
  json += ",\"wifiConnected\":"; json += (WiFi.status() == WL_CONNECTED ? "true" : "false");
  json += ",\"wifiSsid\":\""; json += jsonEscape(staSsid);
  json += "\",\"localIp\":\""; json += (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "192.168.4.1");
  json += "\",\"supabaseSynced\":"; json += (lastSyncOk ? "true" : "false");
  json += ",\"history\":[";
  for (uint8_t i = 0; i < historyCount; i++) {
    const Session &s = history[(historyNext + MAX_HISTORY - 1 - i) % MAX_HISTORY];
    if (i) json += ',';
    json += "{\"mode\":\""; json += modeName(s.mode);
    json += "\",\"start\":"; json += s.start;
    json += ",\"end\":"; json += s.end;
    json += ",\"duration\":"; json += s.end - s.start;
    json += '}';
  }
  json += "]}";
  sendCorsHeaders();
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void handleModeChange() {
  String target = server.hasArg("target") ? server.arg("target") : "";
  if (target == "Idle") setMode(IDLE, false, true, "local-web");
  else if (target == "Focus") setMode(FOCUS, false, true, "local-web");
  else if (target == "Break") setMode(BREAK, false, true, "local-web");
  else advanceMode(false);
  sendStatus();
}

void handleWifiSave() {
  String ssid = server.hasArg("ssid") ? server.arg("ssid") : "";
  String pass = server.hasArg("pass") ? server.arg("pass") : "";
  ssid.trim();
  if (ssid.length() == 0) {
    sendCorsHeaders();
    server.send(400, "application/json", "{\"error\":\"SSID required\"}");
    return;
  }
  saveWifiCreds(ssid, pass);
  if (WiFi.status() == WL_CONNECTED) {
    syncToSupabase(nullptr, -1, 0, 0, false);
  }
  sendStatus();
}

void sendCsv() {
  String csv = "mode,start_seconds_since_boot,end_seconds_since_boot,duration_seconds\r\n";
  for (uint8_t i = 0; i < historyCount; i++) {
    const Session &s = history[(historyNext + MAX_HISTORY - historyCount + i) % MAX_HISTORY];
    csv += modeName(s.mode); csv += ','; csv += s.start;
    csv += ','; csv += s.end; csv += ','; csv += s.end - s.start; csv += "\r\n";
  }
  sendCorsHeaders();
  server.sendHeader("Content-Disposition", "attachment; filename=smart-desk-sessions.csv");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/csv", csv);
}

void setup() {
  Serial.begin(115200);
  pinMode(TOUCH_PIN, INPUT_PULLDOWN);

  pinMode(RED_PIN, OUTPUT); pinMode(YELLOW_PIN, OUTPUT); pinMode(GREEN_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? LOW : HIGH);
  pinMode(BUZZER_PIN, OUTPUT);
  updateLights();

#if ENABLE_OLED
  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setTimeOut(50);
  // begin() allocates a framebuffer; an I2C ACK is needed to detect hardware.
  uint8_t foundAddress = 0;
  for (uint8_t address = 0x3C; address <= 0x3D; address++) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() == 0) { foundAddress = address; break; }
  }
  if (foundAddress && display.begin(SSD1306_SWITCHCAPVCC, foundAddress)) {
    oledReady = true;
    display.setTextWrap(false);
    Serial.printf("OLED SSD1306 detected at 0x%02X (SDA 21, SCL 22).\n", foundAddress);
  } else {
    Serial.println("OLED missing: check 3V3/GND, SDA21/SCL22 and SSD1306 model. Continuing without OLED.");
  }
#endif

  prefs.begin("smartdesk", true);
  staSsid = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  staPass = prefs.getString("pass", DEFAULT_WIFI_PASSWORD);
  focusTargetSeconds = constrain(prefs.getUInt("focusSec", 1500), 60U, 7200U);
  breakTargetSeconds = constrain(prefs.getUInt("breakSec", 300), 30U, 3600U);
  prefs.end();

  if (staSsid.length() == 0 && strlen(DEFAULT_WIFI_SSID) > 0) {
    staSsid = DEFAULT_WIFI_SSID;
    staPass = DEFAULT_WIFI_PASSWORD;
  }

  WiFi.mode(staSsid.length() > 0 ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAPConfig(IPAddress(192,168,4,1), IPAddress(192,168,4,1), IPAddress(255,255,255,0));
  if (!WiFi.softAP(AP_NAME, AP_PASSWORD)) {
    Serial.println("Wi-Fi hotspot failed. Press EN to restart.");
  } else {
    Serial.printf("Connect to Wi-Fi: %s | password: %s\n", AP_NAME, AP_PASSWORD);
    Serial.print("Local Dashboard: http://"); Serial.println(WiFi.softAPIP());
  }

  if (staSsid.length() > 0) {
    connectStaWifi(true);
    if (WiFi.status() == WL_CONNECTED) {
      wasStaConnected = true;
      syncToSupabase(nullptr, -1, 0, 0, false);
    }
  } else {
    Serial.println("No STA Wi-Fi saved. Configure at http://192.168.4.1 or connect USB in Vercel dashboard.");
  }

  renderOled(true);
  emitSerialSync();

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", DASHBOARD); });
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/api/status", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/mode", HTTP_POST, handleModeChange);
  server.on("/api/mode", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/wifi", HTTP_POST, handleWifiSave);
  server.on("/api/wifi", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/sessions.csv", HTTP_GET, sendCsv);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Ready: release sensor, then tap. Idle -> Focus -> Break -> Idle.");
}

void loop() {
  handleSerialInput();
  pollTouch();

  if (chimePending && int32_t(millis() - chimeAt) >= 0) {
    chimePending = false;
    startToneBeep(3200, 260);
  }
  if (beeping && uint32_t(millis() - beepStartedAt) >= 260) {
    stopBeep();
  }

  if (mode != IDLE && pomodoroRemainingSeconds() == 0) {
    advanceMode(true);
  }

  renderOled();

  const uint32_t nowMs = millis();
  if (uint32_t(nowMs - lastSerialSyncAt) >= SERIAL_SYNC_INTERVAL_MS) {
    emitSerialSync();
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!wasStaConnected) {
      wasStaConnected = true;
      Serial.print("STA Connected. IP: ");
      Serial.println(WiFi.localIP());
      syncToSupabase(nullptr, -1, 0, 0, false);
    } else if (uint32_t(nowMs - lastHeartbeatAt) >= HEARTBEAT_INTERVAL_MS) {
      syncToSupabase(nullptr, -1, 0, 0, false);
    } else if (uint32_t(nowMs - lastRemotePollAt) >= REMOTE_POLL_INTERVAL_MS) {
      lastRemotePollAt = nowMs;
      pollSupabaseCommands();
    }
  } else {
    wasStaConnected = false;
    if (staSsid.length() > 0 && uint32_t(nowMs - lastWifiRetryAt) >= WIFI_RETRY_INTERVAL_MS) {
      connectStaWifi(false);
    }
  }

  server.handleClient();
  delay(1);
}
