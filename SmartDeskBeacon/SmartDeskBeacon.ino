#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_timer.h>
#include <string.h>
#include "dashboard.h"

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
// Set your 2.4 GHz Wi-Fi SSID & password before flashing to sync live with the Vercel dashboard.
const char *WIFI_SSID = "";
const char *WIFI_PASSWORD = "";

// Supabase cloud configuration (DesktopCompanion project)
const char *DEVICE_ID = "smartdesk-01";
const char *SUPABASE_URL = "https://tynphyctvfcguncraczo.supabase.co";
const char *SUPABASE_PUBLISHABLE_KEY = "sb_publishable_qdaeIYLgE9FSbqyg27wuwQ_g1o51_dO";
const uint32_t HEARTBEAT_INTERVAL_MS = 60000;

WebServer server(80);
enum Mode { IDLE, FOCUS, BREAK };
Mode mode = IDLE;
struct Session { Mode mode; uint32_t start; uint32_t end; };
const uint8_t MAX_HISTORY = 64;
Session history[MAX_HISTORY];
uint8_t historyCount = 0, historyNext = 0;
uint32_t startedAt = 0, focusSeconds = 0, breakSeconds = 0, focusCount = 0;
bool rawTouch = false, stableTouch = false, armed = false, beeping = false;
uint32_t rawChangedAt = 0, beepStartedAt = 0, lastHeartbeatAt = 0;

uint32_t uptimeSeconds() { return esp_timer_get_time() / 1000000ULL; }
const char *modeName(Mode value) {
  return value == FOCUS ? "Focus" : value == BREAK ? "Break" : "Idle";
}
void led(uint8_t pin, bool on) { digitalWrite(pin, on == LED_ACTIVE_HIGH ? HIGH : LOW); }
void stopBeep() {
  if (PASSIVE_BUZZER) noTone(BUZZER_PIN);
  digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? LOW : HIGH);
  beeping = false;
}
void updateLights() {
  led(RED_PIN, mode == IDLE);
  led(YELLOW_PIN, mode == BREAK);
  led(GREEN_PIN, mode == FOCUS);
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

void syncToSupabase(const char *completedMode, int32_t completedDuration,
                    uint32_t completedStart, uint32_t completedEnd) {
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
    Serial.println("Supabase sync: HTTP begin failed");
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
  payload += "\"p_source\":\"esp32\"";
  if (completedMode != nullptr && completedDuration >= 0) {
    payload += ",\"p_completed_mode\":\"" + String(completedMode) + "\"";
    payload += ",\"p_completed_duration\":" + String(completedDuration);
    payload += ",\"p_completed_uptime_start\":" + String(completedStart);
    payload += ",\"p_completed_uptime_end\":" + String(completedEnd);
  }
  payload += "}";

  int httpCode = http.POST(payload);
  if (httpCode > 0 && httpCode < 300) {
    Serial.printf("Supabase sync OK (%d)\n", httpCode);
  } else {
    Serial.printf("Supabase sync failed (%d): %s\n", httpCode,
                  http.errorToString(httpCode).c_str());
  }
  http.end();
  lastHeartbeatAt = millis();
}

void advanceMode() {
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
  mode = mode == IDLE ? FOCUS : mode == FOCUS ? BREAK : IDLE;
  startedAt = now;
  updateLights();
  if (PASSIVE_BUZZER) tone(BUZZER_PIN, 2200, 250);
  else digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_HIGH ? HIGH : LOW);
  beepStartedAt = millis();
  beeping = true;
  Serial.printf("Status: %s | uptime: %lu s | completed focus sessions: %lu\n",
                modeName(mode), (unsigned long)now, (unsigned long)focusCount);

  syncToSupabase(completedMode, completedDuration, completedStart, completedEnd);
}

void pollTouch() {
  const uint32_t now = millis();
  const bool touched = digitalRead(TOUCH_PIN) == (TOUCH_ACTIVE_HIGH ? HIGH : LOW);
  if (touched != rawTouch) { rawTouch = touched; rawChangedAt = now; }
  // Ignore startup calibration and require a release before accepting a tap.
  if (now < 1500 || uint32_t(now - rawChangedAt) < 50) return;
  if (!rawTouch) armed = true;
  if (stableTouch != rawTouch) {
    stableTouch = rawTouch;
    if (stableTouch && armed) { armed = false; advanceMode(); }
  }
}

void sendCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void sendStatus() {
  const uint32_t now = uptimeSeconds();
  String json;
  json.reserve(7000);
  json = "{\"mode\":\""; json += modeName(mode);
  json += "\",\"uptime\":"; json += now;
  json += ",\"elapsed\":"; json += mode == IDLE ? 0 : now - startedAt;
  json += ",\"focusCount\":"; json += focusCount;
  json += ",\"focusSeconds\":"; json += focusSeconds;
  json += ",\"breakSeconds\":"; json += breakSeconds;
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
      syncToSupabase(nullptr, -1, 0, 0);
    } else {
      Serial.println("STA Wi-Fi timeout; continuing in local AP mode.");
    }
  }

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", DASHBOARD); });
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/api/status", HTTP_OPTIONS, []() { sendCorsHeaders(); server.send(204); });
  server.on("/sessions.csv", HTTP_GET, sendCsv);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Ready: release sensor, then tap. Idle -> Focus -> Break -> Idle.");
}

void loop() {
  pollTouch();
  if (beeping && uint32_t(millis() - beepStartedAt) >= 250) stopBeep();
  if (WiFi.status() == WL_CONNECTED &&
      uint32_t(millis() - lastHeartbeatAt) >= HEARTBEAT_INTERVAL_MS) {
    syncToSupabase(nullptr, -1, 0, 0);
  }
  server.handleClient();
  delay(1);
}
