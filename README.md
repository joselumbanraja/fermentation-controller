# fermentation-controller

ESP32-based automated fermentation chamber controller with real-time sensor monitoring, MQTT-driven remote control, and Google Sheets data logging.

---

## Overview

This firmware controls a fermentation chamber using an ESP32. It continuously monitors pH, temperature, and humidity, then actuates relays (heater, fan, solenoid valve, humidifier) to maintain user-defined fermentation profiles. Commands are received via MQTT; telemetry is published every 3 seconds and optionally logged to Google Sheets at a configurable interval.

---

## Hardware

| Component | Interface | Pin(s) |
|-----------|-----------|--------|
| pH sensor (analog) | ADC | GPIO 34 |
| SHT20 temp/humidity | I²C | GPIO 21 (SDA), 22 (SCL) |
| DS1302 RTC | 3-wire | GPIO 14, 27, 26 |
| LCD 16×2 (I²C) | I²C | 0x27 |
| Relay — Heater | Digital OUT | GPIO 19 |
| Relay — Fan | Digital OUT | GPIO 5 |
| Relay — Solenoid valve | Digital OUT | GPIO 18 |
| Relay — Humidifier | Digital OUT | GPIO 23 |
| Buzzer | Digital OUT | GPIO 25 |

> Relays are **active LOW** (common 5 V relay module).

---

## Software Dependencies

Install via Arduino Library Manager:

- `PubSubClient`
- `DFRobot_SHT20`
- `RtcDS1302` (Makuna)
- `Adafruit_EEPROM_I2C`
- `LiquidCrystal_I2C`
- `ArduinoJson`

Board: **ESP32 Dev Module** — Arduino ESP32 core ≥ 2.x

---

## Configuration

1. Copy `config.example.h` → `config.h` inside the sketch folder.
2. Fill in your values:

```cpp
#define WIFI_SSID           "your_wifi_ssid"
#define WIFI_PASSWORD       "your_wifi_password"
#define MQTT_SERVER         "192.168.x.x"
#define MQTT_PORT           1883
#define GOOGLE_WEBHOOK_URL  "https://script.google.com/macros/s/..."
```

3. `config.h` is listed in `.gitignore` and will **never** be committed.

---

## MQTT Topics

| Topic | Direction | Description |
|-------|-----------|-------------|
| `ferment/control` | Subscribe | Start, stop, and profile configuration |
| `ferment/app_selenoid_cmd` | Subscribe | Manual solenoid override from app |
| `iot/phsensor` | Publish | Sensor telemetry (JSON, every 3 s) |
| `ferment/status` | Publish | Fermentation lifecycle events |

### Control payload example

```json
{
  "command": "start",
  "profile_id": 1,
  "profile_name": "Tape Singkong",
  "temp_min": 28,
  "temp_max": 32,
  "target_ph": 4.5,
  "duration_minutes": 2880
}
```

Supported `command` values: `start` · `stop` · `solenoid_manual` · `solenoid_auto`

### Telemetry payload example

```json
{
  "temperature": 29.4,
  "humidity": 78.2,
  "pH": 4.87,
  "voltage": 1.72,
  "ferment_running": 1,
  "profile_id": 1,
  "solenoid_manual_mode": 0,
  "solenoid_state": 0
}
```

---

## Control Logic

**Temperature**

| Condition | Heater | Fan |
|-----------|--------|-----|
| `temp < temp_min` | ON | OFF |
| `temp > temp_max` | OFF | ON |
| In range | OFF | OFF |

**Humidity** (auto mode)

| Condition | Humidifier | Solenoid |
|-----------|-----------|----------|
| RH < 75 % | ON | OFF |
| RH > 85 % | OFF | ON |
| In range | OFF | OFF |

Solenoid can be overridden to manual mode via `solenoid_manual` command without interrupting the fermentation cycle.

---

## pH Calibration

Two-point calibration using pH 4 and pH 7 buffer solutions. Update the voltage readings in the firmware to match your sensor:

```cpp
float voltage_pH7 = 1.4530;   // measured at pH 7 buffer
float voltage_pH4 = 1.9719;   // measured at pH 4 buffer
```

Reading is stabilized with 30-sample oversampling and a 10-point moving average filter.

---

## Google Sheets Logging

Sensor data and actuator states are sent via HTTPS GET to a Google Apps Script webhook at a configurable interval (`LOG_INTERVAL_MS`, default 60 s). Logging only occurs while a fermentation cycle is active.

---

## Buzzer Patterns

| Event | Pattern |
|-------|---------|
| Fermentation start | 2 × short beep (300 ms) |
| Fermentation finish / stop | 2 × long beep (3 s) |

Implemented as a non-blocking FSM — no `delay()` used.

---

## License

MIT
