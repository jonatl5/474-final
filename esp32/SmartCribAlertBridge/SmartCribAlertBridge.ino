/*
 * SmartCribAlertBridge.ino
 *
 * ESP32 add-on bridge for the SmartCrib Nano 33 BLE Sense cry detector.
 * The Nano owns audio, MFCC preprocessing, TFLite Micro inference, thresholding,
 * and majority voting. This ESP32 receives the final alert GPIO state, drives a
 * local buzzer, and exposes BLE alert/control characteristics.
 */

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <string>

#define NANO_ALERT_PIN 5
#define BUZZER_PIN 6
#define MUTE_BUTTON_PIN 4
#define DEBUG_LED_PIN 38

#define BLE_DEVICE_NAME "SmartCrib-ESP32"
#define SERVICE_UUID "2d1cf4d8-3a4a-4d3e-b17b-421a1d9a4743"
#define ALERT_CHARACTERISTIC_UUID "b9638f04-9d0a-4f86-9c88-2a147d9c4743"
#define CONTROL_CHARACTERISTIC_UUID "f4f7c7a5-8b13-4c20-8c2a-7b27adf4743"

constexpr unsigned long kButtonDebounceMs = 200UL;
constexpr unsigned long kBuzzerOnMs = 200UL;
constexpr unsigned long kBuzzerOffMs = 200UL;
constexpr unsigned long kHeartbeatMs = 500UL;
constexpr int kBuzzerCycles = 4;

portMUX_TYPE g_interruptMux = portMUX_INITIALIZER_UNLOCKED;

volatile bool g_nanoAlertChangedFlag = false;
volatile bool g_muteButtonFlag = false;
volatile bool g_bleWriteFlag = false;
volatile bool g_bleConnectionChangedFlag = false;
volatile bool g_bleRestartAdvertisingFlag = false;
volatile bool g_bleConnected = false;

BLECharacteristic *g_alertCharacteristic = nullptr;
BLECharacteristic *g_controlCharacteristic = nullptr;
BLE2902 *g_alertClientConfig = nullptr;

bool g_lastNanoAlertState = false;
bool g_muted = false;
unsigned long g_alertCounter = 0;
unsigned long g_lastAcceptedButtonMs = 0;

bool g_buzzerPatternActive = false;
int g_buzzerStep = 0;
unsigned long g_nextBuzzerChangeMs = 0;
bool g_debugLedState = false;
unsigned long g_nextHeartbeatMs = 0;

struct PendingFlags {
  bool nanoAlertChanged;
  bool muteButtonPressed;
  bool bleWriteReceived;
  bool bleConnectionChanged;
  bool bleRestartAdvertising;
  bool bleConnected;
};

void IRAM_ATTR nanoAlertISR(void);
void IRAM_ATTR muteButtonISR(void);
void setupBleServer(void);
void setupInterrupts(void);
PendingFlags takePendingFlags(void);
String toArduinoString(const String &value);
String toArduinoString(const std::string &value);
void handleAlertPin(bool changeFlag);
void handleMuteButton(void);
void handleBleControlWrite(void);
void handleBleConnectionChange(bool connected);
void handleNewAlert(const char *source);
void publishAlertValue(bool alertActive, bool notifyCentral);
void startBuzzerPattern(void);
void stopBuzzerPattern(void);
void updateBuzzerPattern(void);
void applyBuzzerStep(unsigned long nowMs);
void writeBuzzer(bool enabled);
void startupBuzzerTest(void);
void updateHeartbeat(void);
bool alertNotificationsEnabled(void);

class SmartCribServerCallbacks : public BLEServerCallbacks {
 public:
  void onConnect(BLEServer *pServer) override {
    (void)pServer;
    portENTER_CRITICAL(&g_interruptMux);
    g_bleConnected = true;
    g_bleConnectionChangedFlag = true;
    portEXIT_CRITICAL(&g_interruptMux);
  }

  void onDisconnect(BLEServer *pServer) override {
    (void)pServer;
    portENTER_CRITICAL(&g_interruptMux);
    g_bleConnected = false;
    g_bleConnectionChangedFlag = true;
    g_bleRestartAdvertisingFlag = true;
    portEXIT_CRITICAL(&g_interruptMux);
  }
};

class SmartCribControlCallbacks : public BLECharacteristicCallbacks {
 public:
  void onWrite(BLECharacteristic *pCharacteristic) override {
    (void)pCharacteristic;
    portENTER_CRITICAL(&g_interruptMux);
    g_bleWriteFlag = true;
    portEXIT_CRITICAL(&g_interruptMux);
  }
};

void setup() {
  Serial.begin(115200);
  while (!Serial && millis() < 3000) {
  }

  pinMode(NANO_ALERT_PIN, INPUT_PULLDOWN);
  pinMode(BUZZER_PIN, OUTPUT);
  writeBuzzer(false);
  pinMode(DEBUG_LED_PIN, OUTPUT);
  digitalWrite(DEBUG_LED_PIN, LOW);

  setupBleServer();
  setupInterrupts();

  g_lastNanoAlertState = digitalRead(NANO_ALERT_PIN) == HIGH;
  publishAlertValue(g_lastNanoAlertState, false);

  Serial.println("SmartCrib ESP32 alert bridge ready.");
  Serial.println("Nano alert input: GPIO 5, buzzer: GPIO 6, mute button: GPIO 4.");
  Serial.print("Initial Nano alert state: ");
  Serial.println(g_lastNanoAlertState ? "ACTIVE" : "inactive");

  startupBuzzerTest();
}

void loop() {
  const PendingFlags flags = takePendingFlags();

  if (flags.bleConnectionChanged) {
    handleBleConnectionChange(flags.bleConnected);
  }
  if (flags.bleRestartAdvertising) {
    BLEDevice::startAdvertising();
    Serial.println("BLE advertising restarted.");
  }
  if (flags.bleWriteReceived) {
    handleBleControlWrite();
  }
  if (flags.muteButtonPressed) {
    handleMuteButton();
  }

  handleAlertPin(flags.nanoAlertChanged);
  updateBuzzerPattern();
  updateHeartbeat();
}

void IRAM_ATTR nanoAlertISR(void) {
  portENTER_CRITICAL_ISR(&g_interruptMux);
  g_nanoAlertChangedFlag = true;
  portEXIT_CRITICAL_ISR(&g_interruptMux);
}

void IRAM_ATTR muteButtonISR(void) {
  portENTER_CRITICAL_ISR(&g_interruptMux);
  g_muteButtonFlag = true;
  portEXIT_CRITICAL_ISR(&g_interruptMux);
}

void setupBleServer(void) {
  BLEDevice::init(BLE_DEVICE_NAME);
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new SmartCribServerCallbacks());

  BLEService *service = server->createService(SERVICE_UUID);
  g_alertCharacteristic = service->createCharacteristic(
      ALERT_CHARACTERISTIC_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  g_controlCharacteristic = service->createCharacteristic(
      CONTROL_CHARACTERISTIC_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);

  g_alertClientConfig = new BLE2902();
  g_alertCharacteristic->addDescriptor(g_alertClientConfig);
  g_alertCharacteristic->setValue("READY,count=0,state=0,muted=0");

  g_controlCharacteristic->setCallbacks(new SmartCribControlCallbacks());
  g_controlCharacteristic->setValue("READY");

  service->start();

  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  advertising->setScanResponse(true);
  advertising->start();
}

void setupInterrupts(void) {
  pinMode(NANO_ALERT_PIN, INPUT_PULLDOWN);
  attachInterrupt(digitalPinToInterrupt(NANO_ALERT_PIN), nanoAlertISR, CHANGE);

  pinMode(MUTE_BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(MUTE_BUTTON_PIN), muteButtonISR, FALLING);
}

PendingFlags takePendingFlags(void) {
  PendingFlags flags;

  portENTER_CRITICAL(&g_interruptMux);
  flags.nanoAlertChanged = g_nanoAlertChangedFlag;
  flags.muteButtonPressed = g_muteButtonFlag;
  flags.bleWriteReceived = g_bleWriteFlag;
  flags.bleConnectionChanged = g_bleConnectionChangedFlag;
  flags.bleRestartAdvertising = g_bleRestartAdvertisingFlag;
  flags.bleConnected = g_bleConnected;

  g_nanoAlertChangedFlag = false;
  g_muteButtonFlag = false;
  g_bleWriteFlag = false;
  g_bleConnectionChangedFlag = false;
  g_bleRestartAdvertisingFlag = false;
  portEXIT_CRITICAL(&g_interruptMux);

  return flags;
}

String toArduinoString(const String &value) {
  return value;
}

String toArduinoString(const std::string &value) {
  return String(value.c_str());
}

void handleAlertPin(bool changeFlag) {
  const bool alertActive = digitalRead(NANO_ALERT_PIN) == HIGH;

  if (alertActive && !g_lastNanoAlertState) {
    handleNewAlert("GPIO");
  } else if (!alertActive && g_lastNanoAlertState) {
    Serial.println("Nano alert pin returned LOW.");
    publishAlertValue(false, false);
  } else if (changeFlag) {
    Serial.print("Nano alert pin change interrupt; state=");
    Serial.println(alertActive ? "HIGH" : "LOW");
  }

  g_lastNanoAlertState = alertActive;
}

void handleMuteButton(void) {
  const unsigned long nowMs = millis();
  if (nowMs - g_lastAcceptedButtonMs < kButtonDebounceMs) {
    return;
  }
  g_lastAcceptedButtonMs = nowMs;

  g_muted = !g_muted;
  if (g_muted) {
    stopBuzzerPattern();
  }

  Serial.print("Mute button accepted. Buzzer muted=");
  Serial.println(g_muted ? "1" : "0");
  publishAlertValue(g_lastNanoAlertState, false);
}

void handleBleControlWrite(void) {
  if (g_controlCharacteristic == nullptr) {
    return;
  }

  String command = toArduinoString(g_controlCharacteristic->getValue());
  command.trim();
  command.toUpperCase();

  bool refreshAlertValue = true;
  if (command == "MUTE") {
    g_muted = true;
    stopBuzzerPattern();
    g_controlCharacteristic->setValue("OK:MUTE");
    Serial.println("BLE command: MUTE");
  } else if (command == "UNMUTE") {
    g_muted = false;
    g_controlCharacteristic->setValue("OK:UNMUTE");
    Serial.println("BLE command: UNMUTE");
  } else if (command == "ACK") {
    stopBuzzerPattern();
    g_controlCharacteristic->setValue("OK:ACK");
    Serial.println("BLE command: ACK");
  } else if (command == "TEST") {
    g_controlCharacteristic->setValue("OK:TEST");
    Serial.println("BLE command: TEST");
    handleNewAlert("TEST");
    refreshAlertValue = false;
  } else if (command.length() > 0) {
    g_controlCharacteristic->setValue("ERR:UNKNOWN_COMMAND");
    Serial.print("Unknown BLE command: ");
    Serial.println(command);
  }

  if (refreshAlertValue) {
    publishAlertValue(g_lastNanoAlertState, false);
  }
}

void handleBleConnectionChange(bool connected) {
  Serial.print("BLE central ");
  Serial.println(connected ? "connected." : "disconnected.");
}

void handleNewAlert(const char *source) {
  ++g_alertCounter;

  Serial.print("Cry alert ");
  Serial.print(g_alertCounter);
  Serial.print(" from ");
  Serial.print(source);
  Serial.print(". muted=");
  Serial.println(g_muted ? "1" : "0");

  if (!g_muted) {
    startBuzzerPattern();
  }

  publishAlertValue(true, true);
}

void publishAlertValue(bool alertActive, bool notifyCentral) {
  if (g_alertCharacteristic == nullptr) {
    return;
  }

  String payload = alertActive ? "CRY_ALERT" : "CRY_CLEAR";
  payload += ",count=";
  payload += String(g_alertCounter);
  payload += ",state=";
  payload += (alertActive ? "1" : "0");
  payload += ",muted=";
  payload += (g_muted ? "1" : "0");

  g_alertCharacteristic->setValue(payload.c_str());

  if (notifyCentral && g_bleConnected) {
    g_alertCharacteristic->notify();
    Serial.print("BLE notification sent");
    if (!alertNotificationsEnabled()) {
      Serial.print(" (central may not be subscribed)");
    }
    Serial.print(": ");
    Serial.println(payload);
  } else if (notifyCentral) {
    Serial.print("BLE not connected; alert value updated only: ");
    Serial.println(payload);
  }
}

void startBuzzerPattern(void) {
  g_buzzerPatternActive = true;
  g_buzzerStep = 0;
  applyBuzzerStep(millis());
}

void stopBuzzerPattern(void) {
  g_buzzerPatternActive = false;
  g_buzzerStep = 0;
  g_nextBuzzerChangeMs = 0;
  writeBuzzer(false);
}

void updateBuzzerPattern(void) {
  if (!g_buzzerPatternActive) {
    return;
  }
  if (g_muted) {
    stopBuzzerPattern();
    return;
  }

  const unsigned long nowMs = millis();
  if (nowMs < g_nextBuzzerChangeMs) {
    return;
  }

  ++g_buzzerStep;
  if (g_buzzerStep >= kBuzzerCycles * 2) {
    stopBuzzerPattern();
    return;
  }

  applyBuzzerStep(nowMs);
}

void applyBuzzerStep(unsigned long nowMs) {
  const bool buzzerOn = (g_buzzerStep % 2) == 0;
  writeBuzzer(buzzerOn);
  g_nextBuzzerChangeMs = nowMs + (buzzerOn ? kBuzzerOnMs : kBuzzerOffMs);
}

void writeBuzzer(bool enabled) {
  digitalWrite(BUZZER_PIN, enabled ? HIGH : LOW);
}

void startupBuzzerTest(void) {
  writeBuzzer(true);
  delay(120);
  writeBuzzer(false);
}

void updateHeartbeat(void) {
  const unsigned long nowMs = millis();
  if (nowMs < g_nextHeartbeatMs) {
    return;
  }

  g_nextHeartbeatMs = nowMs + kHeartbeatMs;
  g_debugLedState = !g_debugLedState;
  digitalWrite(DEBUG_LED_PIN, g_debugLedState ? HIGH : LOW);
}

bool alertNotificationsEnabled(void) {
  return g_alertClientConfig != nullptr && g_alertClientConfig->getNotifications();
}
