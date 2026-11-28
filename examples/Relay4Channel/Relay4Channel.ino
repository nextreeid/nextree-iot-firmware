/*
 * NextreeIoT — Relay 4 channel (template "Relay 4 Channel": relay1..relay4)
 *
 * Status relay terakhir dari cloud diterapkan saat boot (snapshot awal stream),
 * jadi relay kembali ke kondisi yang diminta setelah listrik padam.
 */
#include <NextreeIoT.h>

// Banyak modul relay aktif LOW (IN = LOW → relay ON).
const bool ACTIVE_LOW = true;
const int RELAY_PINS[4] = {16, 17, 18, 19};

NextreeIoT iot;

void setRelay(int index, bool on) {
	digitalWrite(RELAY_PINS[index], (on != ACTIVE_LOW) ? HIGH : LOW);
}

void setup() {
	Serial.begin(115200);
	for (int i = 0; i < 4; i++) {
		pinMode(RELAY_PINS[i], OUTPUT);
		setRelay(i, false);  // aman: semua mati sampai status cloud diterima
	}

	iot.setFirmwareVersion("1.0.0");
	for (int i = 0; i < 4; i++) {
		String key = "relay" + String(i + 1);
		iot.onControl(key.c_str(), [i](JsonVariantConst value) { setRelay(i, value.as<bool>()); });
	}
	iot.begin();
}

void loop() {
	iot.loop();
}
