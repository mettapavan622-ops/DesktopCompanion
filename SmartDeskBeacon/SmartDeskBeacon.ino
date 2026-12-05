#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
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
const uint8_t OLED_ADDR = 0x3C;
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

// Optional Wi-Fi Station credentials for Supabase cloud sync.
// Fill in your 2.4 GHz Wi-Fi SSID & password before flashing to sync live with Vercel.
const char *WIFI_SSID = "";
const char *WIFI_PASSWORD = "";

// Supabase cloud configuration (DesktopCompanion project)
const char *DEVICE_ID = "smartdesk-01";
const char *SUPABASE_URL = "https://tynphyctvfcguncraczo.supabase.co";
const char *SUPABASE_PUBLISHABLE_KEY = "sb_publishable_qdaeIYLgE9FSbqyg27wuwQ_g1o51_dO";
const uint32_t HEARTBEAT_INTERVAL_MS = 60000;
const uint32_t REMOTE_POLL_INTERVAL_MS = 8000;

WebServer server(80);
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
uint32_t rawChangedAt = 0, beepStartedAt = 0, chimeAt = 0;
uint32_t lastHeartbeatAt = 0, lastRemotePollAt = 0, lastOledDrawAt = 0, lastTapAt = 0;
uint32_t lastDrawnSecond = 0xFFFFFFFF;
Mode lastDrawnMode = IDLE;

volatile bool touchIsrTriggered = false;
void IRAM_ATTR onTouchISR() {
  touchIsrTriggered = true;
}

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

  // Header row: Mode on left, session counter + link tag on right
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

  // Center large Pomodoro MM:SS timer
  char clockBuf[12];
  uint32_t mins = rem / 60;
  uint32_t secs = rem % 60;
  snprintf(clockBuf, sizeof(clockBuf), "%02lu:%02lu", (unsigned long)mins, (unsigned long)secs);
  display.setTextSize(3);
  int16_t clockX = (128 - (int16_t)strlen(clockBuf) * 18) / 2;
  if (clockX < 0) clockX = 0;
  display.setCursor(clockX, 16);
  display.print(clockBuf);

  // Progress bar (y=44..50)
  display.drawRect(4, 44, 120, 6, SSD1306_WHITE);
  if (mode != IDLE && activeTargetSeconds() > 0) {
    uint32_t elapsed = uptimeSeconds() - startedAt;
    if (elapsed > activeTargetSeconds()) elapsed = activeTargetSeconds();
    uint16_t fillW = (uint16_t)((elapsed * 116UL) / activeTargetSeconds());
    if (fillW > 0) display.fillRect(6, 46, fillW, 2, SSD1306_WHITE);
  }

  // Footer status line
  display.setTextSize(1);
  display.setCursor(0, 55);
  if (mode == IDLE) {
    display.print("Tap->Focus  192.168.4.1");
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

void applyConfigFromJson(const String &json) {
  long fSec = extractJsonInt(json, "focus_target_seconds", focusTargetSeconds);
  long bSec = extractJsonInt(json, "break_target_seconds", breakTargetSeconds);
  if (fSec >= 60 && fSec <= 7200) focusTargetSeconds = (uint32_t)fSec;
  if (bSec >= 30 && bSec <= 3600) breakTargetSeconds = (uint32_t)bSec;
}

void syncToSupabase(const char *completedMode, int32_t completedDuration,
                    uint32_t completedStart, uint32_t completedEnd, bool clearPending) {
  if (WiFi.status() != WL_CONNECTED || strlen(SUPABASE_URL) == 0 ||
      strlen(SUPABASE_PUBLISHABLE_KEY) == 0) {
    return;
  }

  WiFiClientSecure client;
  // TLS without pinned CA keeps firmware self-contained on ESP32 core 2.0.17.
  client.setInsecure();

  HTTPClient http;
  String endpoint = String(SUPABASE_URL) + "/rest/v1/rpc/sync_device_state";
  if (!http.begin(client, endpoint)) {
    lastSyncOk = false;
    return;
  }

  http.setTimeout(4000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("apikey", SUPABASE_PUBLISHABLE_KEY);
  http.addHeader("Authorization", String("Bearer ") + SUPABASE_PUBLISHABLE_KEY);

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
                  http.errorToString(httpCode).c_str());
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
  Serial.printf("Status (%s): %s | uptime: %lu s | focus sessions: %lu\n",
                sourceLabel, modeName(mode), (unsigned long)now, (unsigned long)focusCount);

  if (syncCloud) {
    syncToSupabase(completedMode, completedDuration, completedStart, completedEnd, true);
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
  HTTPClient http;
  String url = String(SUPABASE_URL) + "/rest/v1/devices?id=eq." + String(DEVICE_ID) +
               "&select=pending_mode,focus_target_seconds,break_target_seconds";
  if (!http.begin(client, url)) return;

  http.setTimeout(3000);
  http.addHeader("apikey", SUPABASE_PUBLISHABLE_KEY);
  http.addHeader("Authorization", String("Bearer ") + SUPABASE_PUBLISHABLE_KEY);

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

void pollTouch() {
  const uint32_t now = millis();
  if (now < 1500) {
    touchIsrTriggered = false;
    return;
  }

  // Catch fast taps that arrived during an HTTPS request via hardware interrupt.
  if (touchIsrTriggered && armed && uint32_t(now - lastTapAt) >= 250) {
    touchIsrTriggered = false;
    armed = false;
    lastTapAt = now;
    advanceMode(false);
    return;
  }

  const bool touched = digitalRead(TOUCH_PIN) == (TOUCH_ACTIVE_HIGH ? HIGH : LOW);
  if (touched != rawTouch) { rawTouch = touched; rawChangedAt = now; }
  if (uint32_t(now - rawChangedAt) < 50) return;
  if (!rawTouch) {
    armed = true;
    touchIsrTriggered = false;
  }
  if (stableTouch != rawTouch) {
    stableTouch = rawTouch;
    if (stableTouch && armed && uint32_t(now - lastTapAt) >= 250) {
      armed = false;
      touchIsrTriggered = false;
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
  json += ",\"supabaseSynced\":"; json += (lastSyncOk ? "true" : "false");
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
  attachInterrupt(digitalPinToInterrupt(TOUCH_PIN), onTouchISR,
                  TOUCH_ACTIVE_HIGH ? RISING : FALLING);
  pinMode(RED_PIN, OUTPUT); pinMode(YELLOW_PIN, OUTPUT); pinMode(GREEN_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? LOW : HIGH);
  pinMode(BUZZER_PIN, OUTPUT);
  updateLights();

#if ENABLE_OLED
  Wire.begin(OLED_SDA, OLED_SCL);
  if (display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    oledReady = true;
    Serial.println("OLED SSD1306 initialized on I2C 0x3C (SDA 21, SCL 22).");
  } else {
    Serial.println("OLED not detected at 0x3C; continuing without OLED.");
  }
#endif

  const bool hasStaCreds = strlen(WIFI_SSID) > 0;
  WiFi.mode(hasStaCreds ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAPConfig(IPAddress(192,168,4,1), IPAddress(192,168,4,1), IPAddress(255,255,255,0));
  if (!WiFi.softAP(AP_NAME, AP_PASSWORD)) {
    Serial.println("Wi-Fi hotspot failed. Press EN to restart.");
  } else {
    Serial.printf("Connect to Wi-Fi: %s | password: %s\n", AP_NAME, AP_PASSWORD);
    Serial.print("Local Dashboard: http://"); Serial.println(WiFi.softAPIP());
  }

  if (hasStaCreds) {
    Serial.printf("Connecting to Wi-Fi STA: %s", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    uint32_t waitStart = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - waitStart < 8000) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.print("STA Connected. IP: ");
      Serial.println(WiFi.localIP());
      syncToSupabase(nullptr, -1, 0, 0, false);
    } else {
      Serial.println("STA Wi-Fi timeout; continuing in local AP mode.");
    }
  }

  renderOled(true);

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", DASHBOARD); });
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/api/status", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/api/mode", HTTP_POST, handleModeChange);
  server.on("/api/mode", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/sessions.csv", HTTP_GET, sendCsv);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Ready: release sensor, then tap. Idle -> Focus -> Break -> Idle.");
}

void loop() {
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

  if (WiFi.status() == WL_CONNECTED) {
    const uint32_t nowMs = millis();
    if (uint32_t(nowMs - lastHeartbeatAt) >= HEARTBEAT_INTERVAL_MS) {
      syncToSupabase(nullptr, -1, 0, 0, false);
    } else if (uint32_t(nowMs - lastRemotePollAt) >= REMOTE_POLL_INTERVAL_MS) {
      lastRemotePollAt = nowMs;
      pollSupabaseCommands();
    }
  }

  server.handleClient();
  delay(1);
}
