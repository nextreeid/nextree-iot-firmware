/*
 * NextreeIoT — Modul relay 4 channel + DHT22 (sama dengan sketch dari generator Nextree IoT)
 *
 * Papan: ESP32-S3 DevKitC-1 (Arduino IDE: "ESP32S3 Dev Module", PlatformIO: esp32-s3-devkitc-1)
 * Arduino IDE (flash 4 MB): Tools → Partition Scheme → "Minimal SPIFFS (1.9MB APP with OTA)" —
 * firmware dengan Bluetooth tidak muat di partisi default.
 *
 * Library yang dibutuhkan:
 *   - NextreeIoT
 *   - ArduinoJson
 *   - NimBLE-Arduino
 *   - DHT sensor library
 *   - Adafruit Unified Sensor
 *
 * Pengkabelan:
 *   Relay 1 (Relay 4 channel): IN1 → GPIO4, IN2 → GPIO5, IN3 → GPIO6, IN4 → GPIO7, VCC → 5V, GND → GND
 *     catatan: Datastream: <key>_1 … <key>_4. Default aktif LOW (modul 4 channel umumnya low-level trigger).
 *     PERHATIAN: Pilih modul relay yang terpicu logika 3.3V (optocoupler / low-level trigger).
 *   DHT22 1 (DHT22): DATA → GPIO8, VCC → 3V3, GND → GND
 *     + resistor pull-up 4,7–10 kΩ dari DATA ke 3V3 bila belum ada di modul.
 *
 * Datastream (samakan dengan Device → Datastream di Nextree IoT):
 *   relay1_1 — kontrol
 *   relay1_2 — kontrol
 *   relay1_3 — kontrol
 *   relay1_4 — kontrol
 *   dht1_temp — sensor (°C)
 *   dht1_hum — sensor (%)
 *
 * Pairing: nyalakan device, buka aplikasi Nextree IoT di HP → pilih device → Atur lewat Bluetooth
 * → pilih "Nextree-XXXX" → isi WiFi → Simpan.
 * Ganti WiFi setelah online (NextreeIoT ≥ 0.5): Bluetooth hanya menyala 3 menit setelah device
 * dinyalakan dan saat device tidak online — cabut-colok device, lalu atur dari aplikasi.
 */
#include <Arduino.h>
#include <NextreeIoT.h>
#include <DHT.h>

// ---- Pin
const int RELAY1_IN1 = 4;
const int RELAY1_IN2 = 5;
const int RELAY1_IN3 = 6;
const int RELAY1_IN4 = 7;
const int DHT1_DATA = 8;

// ---- Objek
NextreeIoT iot;
NextreeTimer sendTimer(10000);
// Relay 1: true = modul relay low-level trigger (relay nyala saat pin LOW).
// Kalau relay malah nyala saat saklar OFF, ganti ke false.
const bool RELAY1_ACTIVE_LOW = true;
DHT dht1(DHT1_DATA, DHT22);

void sendSensors() {
	// DHT22 1
	{
		float t = dht1.readTemperature();
		float h = dht1.readHumidity();
		if (!isnan(t)) iot.write("dht1_temp", t);
		if (!isnan(h)) iot.write("dht1_hum", h);
	}
}

void setup() {
	Serial.begin(115200);

	// Relay 1 — set level "mati" sebelum pinMode agar relay tidak sempat menyala saat boot.
	digitalWrite(RELAY1_IN1, RELAY1_ACTIVE_LOW ? HIGH : LOW);
	pinMode(RELAY1_IN1, OUTPUT);
	digitalWrite(RELAY1_IN2, RELAY1_ACTIVE_LOW ? HIGH : LOW);
	pinMode(RELAY1_IN2, OUTPUT);
	digitalWrite(RELAY1_IN3, RELAY1_ACTIVE_LOW ? HIGH : LOW);
	pinMode(RELAY1_IN3, OUTPUT);
	digitalWrite(RELAY1_IN4, RELAY1_ACTIVE_LOW ? HIGH : LOW);
	pinMode(RELAY1_IN4, OUTPUT);
	// DHT22 1
	dht1.begin();

	iot.setFirmwareVersion("1.0.0");
	iot.onStateChange([](NextreeState s) { Serial.printf("Status cloud: %s\n", nextreeStateName(s)); });
	iot.onControl("relay1_1", [](JsonVariantConst v) { digitalWrite(RELAY1_IN1, v.as<bool>() != RELAY1_ACTIVE_LOW ? HIGH : LOW); });
	iot.onControl("relay1_2", [](JsonVariantConst v) { digitalWrite(RELAY1_IN2, v.as<bool>() != RELAY1_ACTIVE_LOW ? HIGH : LOW); });
	iot.onControl("relay1_3", [](JsonVariantConst v) { digitalWrite(RELAY1_IN3, v.as<bool>() != RELAY1_ACTIVE_LOW ? HIGH : LOW); });
	iot.onControl("relay1_4", [](JsonVariantConst v) { digitalWrite(RELAY1_IN4, v.as<bool>() != RELAY1_ACTIVE_LOW ? HIGH : LOW); });
	iot.begin();
}

void loop() {
	iot.loop();
	if (sendTimer.ready()) {
		sendSensors();
		iot.flush();
	}
}
