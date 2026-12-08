/*
 * NextreeIoT — kredensial manual (tanpa setup Bluetooth, mis. ESP32-S2)
 *
 * Untuk pengembang: WiFi & kredensial ditanam di sketch.
 * Ambil kredensial di console → Device → pilih device → "Kredensial Manual",
 * lalu salin ke secrets.h (jangan di-commit ke repository publik).
 */
#include <NextreeIoT.h>
#include "secrets.h"

NextreeIoT iot;
NextreeTimer sendTimer(10000);

void setup() {
	Serial.begin(115200);
	pinMode(LED_PIN, OUTPUT);

	iot.setWiFi(WIFI_SSID, WIFI_PASSWORD);
	iot.setCredentials(NEXTREE_DEVICE_ID, NEXTREE_DEVICE_SECRET);
	iot.setFirmwareVersion("1.0.0");
	iot.setResetButton(-1);  // kredensial tetap — tidak perlu reset pabrik

	iot.onControl("relay1", [](JsonVariantConst value) { digitalWrite(LED_PIN, value.as<bool>()); });
	iot.onStateChange([](NextreeState s) { Serial.printf("Status cloud: %s\n", nextreeStateName(s)); });
	iot.begin();
}

void loop() {
	iot.loop();
	if (sendTimer.ready()) {
		iot.write("temp", temperatureRead());
		iot.flush();
	}
}
