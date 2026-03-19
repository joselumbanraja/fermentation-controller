// ============================================================
//  fermentation-controller.ino
//  ESP32-based automated fermentation chamber controller
//
//  Features:
//    - pH monitoring (analog sensor)
//    - Temperature & humidity sensing (SHT20)
//    - Relay control: heater, fan, solenoid, humidifier
//    - MQTT command & telemetry (PubSubClient)
//    - RTC timekeeping (DS1302)
//    - LCD display (I2C 16x2)
//    - Google Sheets logging via HTTPS webhook
//    - Non-blocking buzzer FSM (start / finish patterns)
//
//  Dependencies (install via Library Manager):
//    - PubSubClient
//    - DFRobot_SHT20
//    - RtcDS1302 (Makuna)
//    - Adafruit_EEPROM_I2C
//    - LiquidCrystal_I2C
//    - ArduinoJson
// ============================================================

#include "config.h"          // <<< credentials — do NOT commit config.h

#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include "DFRobot_SHT20.h"
#include <ThreeWire.h>
#include <RtcDS1302.h>
#include <Adafruit_EEPROM_I2C.h>
#include <LiquidCrystal_I2C.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>

// ==================== CONFIG SENSOR ====================
#define PH_PIN 34
#define SAMPLE_COUNT 30
#define MA_COUNT 10

float voltage_pH7 = 1.4530;
float voltage_pH4 = 1.9719;
float pH7 = 7.0;
float pH4 = 4.0;
float slope = (pH7 - pH4) / (voltage_pH7 - voltage_pH4);
float offset = pH7 - slope * voltage_pH7;

float phBuffer[MA_COUNT];
int phIndex = 0;

DFRobot_SHT20 sht20(&Wire, SHT20_I2C_ADDR);

// ==================== WIFI & MQTT ====================
const char* ssid        = WIFI_SSID;
const char* password    = WIFI_PASSWORD;
const char* mqtt_server = MQTT_SERVER;
const int   mqtt_port   = MQTT_PORT;

WiFiClient espClient;
PubSubClient client(espClient);

// ==================== TOPIC ====================
#define TOPIC_CONTROL       "ferment/control"
#define TOPIC_SENSOR        "iot/phsensor"
#define TOPIC_STATUS        "ferment/status"
#define TOPIC_SOLENOID_CMD  "ferment/app_selenoid_cmd"

// ==================== RELAY ====================
#define RELAY_HEATER      19
#define RELAY_FAN          5
#define RELAY_SOLENOID    18
#define RELAY_HUMIDIFIER  23

// Relay aktif LOW (modul relay 5V): ON=LOW, OFF=HIGH
#define RELAY_ON  LOW
#define RELAY_OFF HIGH

// ==================== MANUAL OVERRIDE (SOLENOID) ====================
bool solenoid_manual_mode  = false;
bool solenoid_manual_state = false;

inline void setSolenoid(bool on) {
  digitalWrite(RELAY_SOLENOID, on ? RELAY_ON : RELAY_OFF);
}

// ==================== BUZZER ====================
#define BUZZER_PIN 25

// ==================== RTC / LCD ====================
ThreeWire myWire(14, 27, 26);
RtcDS1302<ThreeWire> Rtc(myWire);
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ==================== VARIABLE FERMENTASI ====================
float suhu = 0, kelembapan = 0, phValue = 0;
bool ferment_running = false;

float target_temp_min   = 0;
float target_temp_max   = 0;
float target_ph         = 0;
int   profile_id        = 0;
int   duration_minutes  = 0;

String profile_name        = "";
String active_profile_name = "";

unsigned long lcd_message_time      = 0;
bool          lcd_showing_start_message = false;

unsigned long ferment_start_time  = 0;
unsigned long ferment_duration_ms = 0;

// ==================== GOOGLE SHEET WEBHOOK ====================
bool logging_allowed = false;

const unsigned long LOG_INTERVAL_MS  = 60000;   // 1 menit
unsigned long       lastLogMillis    = 0;

const unsigned long LOOP_INTERVAL_MS = 3000;
unsigned long       lastLoopMillis   = 0;

// ==================== BUZZER STATE MACHINE ====================
const unsigned long START_SHORT_ON    = 300UL;
const unsigned long START_SHORT_OFF   = 200UL;
const int           START_BEEP_COUNT  = 2;
const unsigned long FINISH_LONG_ON    = 3000UL;
const unsigned long FINISH_LONG_OFF   = 200UL;
const int           FINISH_LONG_COUNT = 2;

enum BuzzerMainState { BUZZ_IDLE, BUZZ_START_PATTERN, BUZZ_FINISH_PATTERN };
BuzzerMainState buzzerState = BUZZ_IDLE;

unsigned long buzzerStateStartMillis = 0;
int           buzzPulseIndex         = 0;
bool          buzzerOn               = false;
unsigned long buzzerToggleMillis     = 0;

void buzzerWrite(bool on) {
  digitalWrite(BUZZER_PIN, on ? HIGH : LOW);
  buzzerOn = on;
}

void triggerStartBuzzer() {
  buzzerState              = BUZZ_START_PATTERN;
  buzzerStateStartMillis   = millis();
  buzzerOn                 = false;
  buzzPulseIndex           = 0;
  buzzerToggleMillis       = 0;
}

void triggerFinishPattern() {
  buzzerState              = BUZZ_FINISH_PATTERN;
  buzzerStateStartMillis   = millis();
  buzzerOn                 = false;
  buzzPulseIndex           = 0;
  buzzerToggleMillis       = 0;
}

void buzzerUpdate() {
  unsigned long now = millis();
  switch (buzzerState) {
    case BUZZ_IDLE: break;

    case BUZZ_START_PATTERN:
      if (buzzPulseIndex >= START_BEEP_COUNT * 2) {
        buzzerState = BUZZ_IDLE; buzzPulseIndex = 0; buzzerWrite(false); break;
      }
      if (buzzPulseIndex % 2 == 0) {
        if (!buzzerOn) { buzzerWrite(true); buzzerToggleMillis = now; }
        if (now - buzzerToggleMillis >= START_SHORT_ON) {
          buzzerWrite(false); buzzerToggleMillis = now; buzzPulseIndex++;
        }
      } else {
        if (!buzzerOn) { if (now - buzzerToggleMillis >= START_SHORT_OFF) buzzPulseIndex++; }
        else { buzzerWrite(false); buzzerToggleMillis = now; }
      }
      break;

    case BUZZ_FINISH_PATTERN:
      if (buzzPulseIndex >= FINISH_LONG_COUNT * 2) {
        buzzerState = BUZZ_IDLE; buzzPulseIndex = 0; buzzerWrite(false); break;
      }
      if (buzzPulseIndex % 2 == 0) {
        if (!buzzerOn) { buzzerWrite(true); buzzerToggleMillis = now; }
        if (now - buzzerToggleMillis >= FINISH_LONG_ON) {
          buzzerWrite(false); buzzerToggleMillis = now; buzzPulseIndex++;
        }
      } else {
        if (!buzzerOn) { if (now - buzzerToggleMillis >= FINISH_LONG_OFF) buzzPulseIndex++; }
        else { buzzerWrite(false); buzzerToggleMillis = now; }
      }
      break;
  }
}

// ==================== JSON PARSE HELPER ====================
bool parseJsonPayload(DynamicJsonDocument &doc, String &msgInOut) {
  doc.clear();
  String m = msgInOut;
  m.trim();
  DeserializationError err = deserializeJson(doc, m);
  if (!err) { msgInOut = m; return true; }

  if (m.length() >= 2 && m[0] == '"' && m[m.length()-1] == '"') {
    String inner = m.substring(1, m.length()-1);
    inner.replace("\\\"", "\"");
    inner.replace("\\\\", "\\");
    inner.trim();
    doc.clear();
    err = deserializeJson(doc, inner);
    if (!err) { msgInOut = inner; return true; }
  }

  Serial.print("deserializeJson error: ");
  Serial.println(err.c_str());
  return false;
}

// ==================== MQTT CALLBACK ====================
void mqtt_callback(char* topic, byte* payload, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  Serial.printf("\n📥 MQTT (%s): %s\n", topic, msg.c_str());

  DynamicJsonDocument doc(1024);
  if (!parseJsonPayload(doc, msg)) return;

  String topicStr = String(topic);
  if (topicStr != TOPIC_CONTROL && topicStr != TOPIC_SOLENOID_CMD) return;

  if (doc.containsKey("temp_min"))         target_temp_min   = doc["temp_min"];
  if (doc.containsKey("temp_max"))         target_temp_max   = doc["temp_max"];
  if (doc.containsKey("target_ph"))        target_ph         = doc["target_ph"];
  if (doc.containsKey("duration_minutes")) duration_minutes  = doc["duration_minutes"];
  if (doc.containsKey("profile_id"))       profile_id        = doc["profile_id"];
  if (doc.containsKey("profile_name"))     profile_name      = String((const char*)doc["profile_name"]);

  if (!doc.containsKey("command")) return;
  String cmd = String((const char*)doc["command"]);

  // ----- Solenoid manual override -----
  if (cmd == "solenoid_manual") {
    int st = doc["state"] | 0;
    solenoid_manual_mode  = true;
    solenoid_manual_state = (st == 1);
    setSolenoid(solenoid_manual_state);
    digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF);
    Serial.printf("✅ Solenoid MANUAL = %d\n", solenoid_manual_state ? 1 : 0);
    return;
  }

  if (cmd == "solenoid_auto") {
    solenoid_manual_mode = false;
    Serial.println("✅ Solenoid kembali AUTO");
    return;
  }

  // ----- Start -----
  if (cmd == "start") {
    solenoid_manual_mode    = false;
    active_profile_name     = profile_name;
    ferment_running         = true;
    ferment_start_time      = millis();
    ferment_duration_ms     = (unsigned long)duration_minutes * 60000UL;
    logging_allowed         = true;
    lastLogMillis           = 0;

    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("Fermentasi mulai");
    lcd.setCursor(0, 1); lcd.print("Rasa: " + active_profile_name);
    lcd_showing_start_message = true;
    lcd_message_time          = millis();

    triggerStartBuzzer();
  }

  // ----- Stop -----
  if (cmd == "stop") {
    ferment_running     = false;
    logging_allowed     = false;
    active_profile_name = "";
    solenoid_manual_mode = false;

    digitalWrite(RELAY_HEATER,     RELAY_OFF);
    digitalWrite(RELAY_FAN,        RELAY_OFF);
    digitalWrite(RELAY_SOLENOID,   RELAY_OFF);
    digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF);
    buzzerWrite(false);
    triggerFinishPattern();

    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("Fermentasi STOP");
    lcd.setCursor(0, 1); lcd.print("pH akhir:" + String(phValue, 2));
  }
}

// ==================== WIFI ====================
void setup_wifi() {
  Serial.println("Connecting WiFi...");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) { delay(1000); Serial.print("."); }
  Serial.println("\nWiFi Connected! IP: " + WiFi.localIP().toString());
}

// ==================== URL ENCODE ====================
String urlEncode(String str) {
  String encoded = "";
  for (int i = 0; i < (int)str.length(); i++) {
    char c = str.charAt(i);
    if (isalnum((unsigned char)c) || c=='-' || c=='_' || c=='.' || c=='~') {
      encoded += c;
    } else if (c == ' ') {
      encoded += '+';
    } else {
      byte b = (byte)c;
      char code0 = ((b >> 4) & 0x0F); code0 = (code0 > 9) ? code0-10+'A' : code0+'0';
      char code1 = (b & 0x0F);        code1 = (code1 > 9) ? code1-10+'A' : code1+'0';
      encoded += '%'; encoded += code0; encoded += code1;
    }
  }
  return encoded;
}

// ==================== GOOGLE SHEET LOG ====================
void logToGoogleSheet() {
  if (!logging_allowed || WiFi.status() != WL_CONNECTED) return;

  unsigned long now = millis();
  if (now - lastLogMillis < LOG_INTERVAL_MS) return;
  lastLogMillis = now;

  int heater_state = (digitalRead(RELAY_HEATER)     == RELAY_ON) ? 1 : 0;
  int fan_state    = (digitalRead(RELAY_FAN)         == RELAY_ON) ? 1 : 0;
  int sol_state    = (digitalRead(RELAY_SOLENOID)    == RELAY_ON) ? 1 : 0;
  int hum_state    = (digitalRead(RELAY_HUMIDIFIER)  == RELAY_ON) ? 1 : 0;
  int buz_state    = (digitalRead(BUZZER_PIN) == HIGH) ? 1 : 0;

  String url = String(GOOGLE_WEBHOOK_URL) +
               "?ph="         + String(phValue, 2) +
               "&temp="       + String(suhu, 1) +
               "&hum="        + String(kelembapan, 1) +
               "&heater="     + String(heater_state) +
               "&fan="        + String(fan_state) +
               "&solenoid="   + String(sol_state) +
               "&humidifier=" + String(hum_state) +
               "&buzzer="     + String(buz_state) +
               "&profile="    + urlEncode(active_profile_name);

  Serial.println("Logging to sheet -> " + url);

  HTTPClient https;
  https.begin(url);
  int httpCode = https.GET();
  if (httpCode > 0) Serial.println("Sheet response: " + https.getString());
  else              Serial.println("Sheet error: " + String(httpCode));
  https.end();
}

// ==================== MQTT RECONNECT ====================
void reconnect() {
  while (!client.connected()) {
    Serial.println("MQTT connect...");
    if (client.connect("ESP32_Ferment")) {
      client.subscribe(TOPIC_CONTROL);
      client.subscribe(TOPIC_SOLENOID_CMD);
      Serial.println("✅ MQTT connected & subscribed");
    } else {
      Serial.printf("MQTT failed rc=%d, retry in 3s\n", client.state());
      delay(3000);
    }
  }
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);

  sht20.initSHT20();
  sht20.checkSHT20();

  analogReadResolution(12);
  for (int i = 0; i < MA_COUNT; i++) phBuffer[i] = 7.0;

  pinMode(RELAY_HEATER,     OUTPUT); digitalWrite(RELAY_HEATER,     RELAY_OFF);
  pinMode(RELAY_FAN,        OUTPUT); digitalWrite(RELAY_FAN,        RELAY_OFF);
  pinMode(RELAY_SOLENOID,   OUTPUT); digitalWrite(RELAY_SOLENOID,   RELAY_OFF);
  pinMode(RELAY_HUMIDIFIER, OUTPUT); digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF);
  pinMode(BUZZER_PIN,       OUTPUT); digitalWrite(BUZZER_PIN, LOW);

  lcd.init(); lcd.backlight(); lcd.clear();
  lcd.setCursor(0, 0); lcd.print("System Ready");

  setup_wifi();
  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(mqtt_callback);
  client.setBufferSize(1024);

  buzzerState = BUZZ_IDLE;
  buzzerWrite(false);
  lastLoopMillis = millis();
}

// ==================== LOOP ====================
void loop() {
  if (!client.connected()) reconnect();
  client.loop();
  buzzerUpdate();

  if (lcd_showing_start_message && millis() - lcd_message_time > 3000) {
    lcd_showing_start_message = false;
    lcd.clear();
  }

  unsigned long now = millis();
  if (now - lastLoopMillis < LOOP_INTERVAL_MS) return;
  lastLoopMillis = now;

  // ----- pH sensor (oversampling + moving average) -----
  long sumADC = 0;
  for (int i = 0; i < SAMPLE_COUNT; i++) sumADC += analogRead(PH_PIN);
  int   adc     = sumADC / SAMPLE_COUNT;
  float voltage = (adc * 3.3f) / 4095.0f;
  float phCalc  = slope * voltage + offset;

  phBuffer[phIndex] = phCalc;
  phIndex = (phIndex + 1) % MA_COUNT;

  float phAvg = 0;
  for (int i = 0; i < MA_COUNT; i++) phAvg += phBuffer[i];
  phValue = phAvg / MA_COUNT;

  // ----- SHT20 -----
  suhu       = sht20.readTemperature();
  kelembapan = sht20.readHumidity();

  // ----- Auto stop -----
  if (ferment_running && ferment_duration_ms > 0 &&
      millis() - ferment_start_time >= ferment_duration_ms) {

    ferment_running      = false;
    logging_allowed      = false;
    solenoid_manual_mode = false;

    digitalWrite(RELAY_HEATER,     RELAY_OFF);
    digitalWrite(RELAY_FAN,        RELAY_OFF);
    digitalWrite(RELAY_SOLENOID,   RELAY_OFF);
    digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF);

    triggerFinishPattern();

    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("Selesai! pH:"); lcd.print(phValue, 2);
    lcd.setCursor(0, 1); lcd.print("Rasa: " + active_profile_name);

    DynamicJsonDocument endDoc(128);
    endDoc["status"]     = "finished";
    endDoc["profile_id"] = profile_id;
    String endPayload;
    serializeJson(endDoc, endPayload);
    client.publish(TOPIC_STATUS, endPayload.c_str());

    active_profile_name = "";
  }

  // ----- Kontrol otomatis -----
  if (ferment_running) {
    float minT = (target_temp_min == 0 && target_temp_max == 0) ? 22.0f : target_temp_min;
    float maxT = (target_temp_min == 0 && target_temp_max == 0) ? 28.0f : target_temp_max;

    if      (suhu < minT) { digitalWrite(RELAY_HEATER, RELAY_ON);  digitalWrite(RELAY_FAN, RELAY_OFF); }
    else if (suhu > maxT) { digitalWrite(RELAY_HEATER, RELAY_OFF); digitalWrite(RELAY_FAN, RELAY_ON);  }
    else                  { digitalWrite(RELAY_HEATER, RELAY_OFF); digitalWrite(RELAY_FAN, RELAY_OFF); }

    if (!solenoid_manual_mode) {
      if      (kelembapan < 75.0f) { digitalWrite(RELAY_HUMIDIFIER, RELAY_ON);  setSolenoid(false); }
      else if (kelembapan > 85.0f) { digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF); setSolenoid(true);  }
      else                         { digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF); setSolenoid(false); }
    } else {
      setSolenoid(solenoid_manual_state);
      digitalWrite(RELAY_HUMIDIFIER, RELAY_OFF);
    }
  }

  // ----- LCD update -----
  if (ferment_running && !lcd_showing_start_message) {
    unsigned long elapsed = millis() - ferment_start_time;
    int sec = (elapsed / 1000) % 60;
    int min = (elapsed / 60000);

    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("T:"); lcd.print(suhu, 1); lcd.print("C H:"); lcd.print(kelembapan, 0); lcd.print("%");
    lcd.setCursor(0, 1);
    lcd.print("pH:"); lcd.print(phValue, 2); lcd.print(" ");
    lcd.print(min); lcd.print(":"); if (sec < 10) lcd.print("0"); lcd.print(sec);
  }

  // ----- Log & publish -----
  logToGoogleSheet();

  DynamicJsonDocument sensorData(256);
  sensorData["temperature"]         = suhu;
  sensorData["humidity"]            = kelembapan;
  sensorData["pH"]                  = phValue;
  sensorData["voltage"]             = voltage;
  sensorData["ferment_running"]     = ferment_running ? 1 : 0;
  sensorData["profile_id"]          = profile_id;
  sensorData["solenoid_manual_mode"] = solenoid_manual_mode ? 1 : 0;
  sensorData["solenoid_state"]      = (digitalRead(RELAY_SOLENOID) == RELAY_ON) ? 1 : 0;

  String payloadOut;
  serializeJson(sensorData, payloadOut);
  client.publish(TOPIC_SENSOR, payloadOut.c_str());
  Serial.println(payloadOut);

  buzzerUpdate();
}
