// Module 1: verify USB upload and serial communication. No wiring needed.
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("Smart Desk: board ready!");
}

void loop() {
  Serial.println("ESP32 is running");
  delay(1000);
}
