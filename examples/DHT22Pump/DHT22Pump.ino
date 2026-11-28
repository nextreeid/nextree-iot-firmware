/*
 * NextreeIoT — DHT22 + kelembapan tanah + pompa
 *
 * Template console: "Kelembapan Tanah + Pompa" (soil, pump), tambahkan datastream temp & hum
 * (atau pakai template "Suhu & Kelembapan" dan tambah soil/pump).
 * Library tambahan: "DHT sensor library" (Adafruit).
 *
 * Contoh otomasi lokal: pompa juga mati otomatis bila tanah sudah basah (failsafe di device),
 * selain dikontrol dari dashboard / jadwal / aksi alert di cloud.
 */
#include <NextreeIoT.h>
#include <DHT.h>

const int DHT_PIN = 4;
const int SOIL_PIN = 34;   // ADC
const int PUMP_PIN = 26;
const int SOIL_DRY = 3000; // nilai ADC tanah kering — kalibrasi!
const int SOIL_WET = 1200; // nilai ADC tanah basah

DHT dht(DHT_PIN, DHT22);
NextreeIoT iot;
NextreeTimer sendTimer(10000);
bool pumpOn = false;

void setPump(bool on) {
	pumpOn = on;
	digitalWrite(PUMP_PIN, on ? HIGH : LOW);
}

void setup() {
	Serial.begin(115200);
	pinMode(PUMP_PIN, OUTPUT);
	setPump(false);
	dht.begin();

	iot.setFirmwareVersion("1.0.0");
	iot.onControl("pump", [](JsonVariantConst value) { setPump(value.as<bool>()); });
	iot.begin();
}

void loop() {
	iot.loop();
	if (!sendTimer.ready()) return;

	float t = dht.readTemperature();
	float h = dht.readHumidity();
	int raw = analogRead(SOIL_PIN);
	int soil = constrain(map(raw, SOIL_DRY, SOIL_WET, 0, 100), 0, 100);

	if (!isnan(t)) iot.write("temp", t);
	if (!isnan(h)) iot.write("hum", h);
	iot.write("soil", soil);

	// Failsafe lokal: tanah ≥ 90% → matikan pompa dan laporkan.
	if (pumpOn && soil >= 90) {
		setPump(false);
		iot.write("pump", false);
	}
	iot.flush();
}
