/*
 * NextreeIoT — QuickStart (tanpa sensor eksternal)
 *
 * Cocok dengan template "Demo: Suhu + Relay" di console:
 *   temp (sensor, °C) · hum (sensor, %) · relay1 (kontrol, boolean)
 *
 * 1. Di console.nextree.id → Device → Tambah Device → template "Demo: Suhu + Relay".
 * 2. Upload sketch ini (Partition Scheme: Minimal SPIFFS untuk flash 4 MB).
 * 3. Buka aplikasi Nextree IoT di HP → pilih device → Atur lewat Bluetooth → "Nextree-XXXX" →
 *    isi WiFi → Simpan. Selesai.
 *
 * Suhu memakai sensor internal chip (perkiraan), kelembapan disimulasikan.
 */
#include <NextreeIoT.h>

#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

const int RELAY_PIN = LED_BUILTIN;  // ganti ke pin modul relay Anda

NextreeIoT iot;
NextreeTimer sendTimer(5000);

void setup() {
	Serial.begin(115200);
	pinMode(RELAY_PIN, OUTPUT);

	iot.setFirmwareVersion("1.0.0");
	iot.onControl("relay1", [](JsonVariantConst value) {
		digitalWrite(RELAY_PIN, value.as<bool>() ? HIGH : LOW);
	});
	iot.begin();
}

void loop() {
	iot.loop();

	if (sendTimer.ready()) {
		iot.write("temp", temperatureRead());
		iot.write("hum", 55.0f + (float)random(-50, 50) / 10.0f);
		iot.flush();
	}
}
