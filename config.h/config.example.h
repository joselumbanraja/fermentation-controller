// ============================================================
//  config.example.h
//  Template konfigurasi — salin file ini menjadi config.h
//  lalu isi dengan nilai sesuai environment kamu.
//  JANGAN commit config.h ke repository.
// ============================================================

#ifndef CONFIG_H
#define CONFIG_H

// ---------- WiFi ----------
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// ---------- MQTT Broker ----------
#define MQTT_SERVER "YOUR_MQTT_BROKER_IP"
#define MQTT_PORT 1883

// ---------- Google Sheets Webhook ----------
#define GOOGLE_WEBHOOK_URL "YOUR_GOOGLE_APPS_SCRIPT_WEBHOOK_URL"

#endif // CONFIG_H