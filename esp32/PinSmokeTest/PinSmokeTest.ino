/*
 * Minimal ESP32-S3 pin smoke test for the SmartCrib bridge wiring.
 *
 * Upload this before the BLE bridge if Serial output or GPIO behavior is
 * unclear. It avoids BLE completely and only tests GPIO5 input, GPIO6 buzzer,
 * and GPIO38 built-in LED on the VCC-GND Studio YD-ESP32-S3 board.
 */

#include <Arduino.h>

#define NANO_ALERT_PIN 5
#define BUZZER_PIN 6
#define DEBUG_LED_PIN 38

bool g_lastAlertState = false;
bool g_ledState = false;
unsigned long g_nextBlinkMs = 0;
unsigned long g_nextStatusMs = 0;

void beep(unsigned long ms) {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(ms);
  digitalWrite(BUZZER_PIN, LOW);
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  pinMode(NANO_ALERT_PIN, INPUT_PULLDOWN);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(DEBUG_LED_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(DEBUG_LED_PIN, LOW);

  Serial.println();
  Serial.println("ESP32-S3 SmartCrib pin smoke test running.");
  Serial.println("GPIO5=input with pulldown, GPIO6=buzzer, GPIO38=debug LED.");
  Serial.println("Touch ESP32 3.3V to GPIO5. Do not use 5V.");

  beep(150);
  delay(150);
  beep(150);

  g_lastAlertState = digitalRead(NANO_ALERT_PIN) == HIGH;
  Serial.print("Initial GPIO5 state=");
  Serial.println(g_lastAlertState ? "HIGH" : "LOW");
}

void loop() {
  const unsigned long nowMs = millis();
  if (nowMs >= g_nextBlinkMs) {
    g_nextBlinkMs = nowMs + 500;
    g_ledState = !g_ledState;
    digitalWrite(DEBUG_LED_PIN, g_ledState ? HIGH : LOW);
  }

  if (nowMs >= g_nextStatusMs) {
    g_nextStatusMs = nowMs + 1000;
    Serial.print("running, GPIO5=");
    Serial.println(digitalRead(NANO_ALERT_PIN) == HIGH ? "HIGH" : "LOW");
  }

  const bool alertState = digitalRead(NANO_ALERT_PIN) == HIGH;
  if (alertState != g_lastAlertState) {
    g_lastAlertState = alertState;
    Serial.print("GPIO5 changed to ");
    Serial.println(alertState ? "HIGH" : "LOW");
    if (alertState) {
      beep(500);
    }
  }
}
