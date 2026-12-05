#include <WiFi.h>
#include <WebServer.h>
#include <esp_timer.h>
#include "dashboard.h"

// Confirmed wiring. Use ESP32 Dev Module with ESP32 core 2.0.17.
const uint8_t TOUCH_PIN = 27, RED_PIN = 25, YELLOW_PIN = 26;
const uint8_t GREEN_PIN = 14, BUZZER_PIN = 33;
const bool TOUCH_ACTIVE_HIGH = true;
const bool LED_ACTIVE_HIGH = true;
const bool BUZZER_ACTIVE_HIGH = true; // Set false if buzzer sounds while idle.
const bool PASSIVE_BUZZER = true;    // Tone mode: steady DC produced only a faint click.
const char *AP_NAME = "SmartDesk-Focus";
const char *AP_PASSWORD = "focus1234";

WebServer server(80);
enum Mode { IDLE, FOCUS, BREAK };
Mode mode = IDLE;
struct Session { Mode mode; uint32_t start; uint32_t end; };
const uint8_t MAX_HISTORY = 64;
Session history[MAX_HISTORY];
uint8_t historyCount = 0, historyNext = 0;
uint32_t startedAt = 0, focusSeconds = 0, breakSeconds = 0, focusCount = 0;
bool rawTouch = false, stableTouch = false, armed = false, beeping = false;
uint32_t rawChangedAt = 0, beepStartedAt = 0;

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
void advanceMode() {
  const uint32_t now = uptimeSeconds();
  if (mode != IDLE) {
    history[historyNext] = {mode, startedAt, now};
    historyNext = (historyNext + 1) % MAX_HISTORY;
    if (historyCount < MAX_HISTORY) historyCount++;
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
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192,168,4,1), IPAddress(192,168,4,1), IPAddress(255,255,255,0));
  if (!WiFi.softAP(AP_NAME, AP_PASSWORD)) {
    Serial.println("Wi-Fi hotspot failed. Press EN to restart.");
  } else {
    Serial.printf("Connect to Wi-Fi: %s | password: %s\n", AP_NAME, AP_PASSWORD);
    Serial.print("Dashboard: http://"); Serial.println(WiFi.softAPIP());
  }
  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", DASHBOARD); });
  server.on("/api/status", HTTP_GET, sendStatus);
  server.on("/sessions.csv", HTTP_GET, sendCsv);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Ready: release sensor, then tap. Idle -> Focus -> Break -> Idle.");
}
void loop() {
  pollTouch();
  if (beeping && uint32_t(millis() - beepStartedAt) >= 250) stopBeep();
  server.handleClient();
  delay(1);
}
