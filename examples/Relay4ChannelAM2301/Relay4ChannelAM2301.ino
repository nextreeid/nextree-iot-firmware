/*
 * NextreeIoT — Relay 4 channel + sensor suhu & kelembapan AM2301A (DHT21)
 *
 * Rangkaian di Nextree IoT (key otomatis dari editor rangkaian):
 *   - 4× "Relay 1 channel" (atau modul relay 4 channel) → datastream relay1, relay2, relay3, relay4
 *   - 1× "DHT22" → datastream dht1_temp (°C) & dht1_hum (%). AM2301A memakai protokol yang sama dengan
 *     DHT22; di sketch tipenya DHT21.
 *   Bila key di Device → Datastream berbeda (mis. diganti "lampu"), samakan RELAY_KEYS / TEMP_KEY / HUM_KEY.
 *
 * Library tambahan (Library Manager): "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".
 * Board 4 MB: Tools → Partition Scheme → "Minimal SPIFFS (1.9MB APP with OTA)".
 *
 * Pengkabelan (ESP32-S3; ESP32 klasik lihat blok #else):
 *   Modul relay 4CH  IN1 → GPIO5, IN2 → GPIO6, IN3 → GPIO7, IN4 → GPIO15, VCC → 5V, GND → GND
 *   AM2301A          merah → 3V3, hitam → GND, kuning (data) → GPIO4
 *                    + resistor pull-up 4,7–10 kΩ dari data ke 3V3 bila belum ada di modul.
 *                    Beri daya 3V3 (bukan 5V): pin ESP32 tidak tahan 5V di jalur data.
 *
 * Perilaku:
 *   - Semua relay mati saat boot, lalu kembali ke status terakhir dari dashboard (snapshot cloud) —
 *     jadi relay pulih setelah listrik padam.
 *   - Sensor dibaca tiap SEND_INTERVAL_MS (AM2301A paling cepat tiap 2 detik). Pembacaan gagal tidak
 *     dikirim (dashboard tetap menampilkan nilai terakhir) dan dicatat di Serial.
 */
#include <NextreeIoT.h>
#include <DHT.h>

#if CONFIG_IDF_TARGET_ESP32S3
const int RELAY_PINS[4] = {5, 6, 7, 15};
const int SENSOR_PIN = 4;
#else
// ESP32 klasik: GPIO6–11 = flash, GPIO16/17 = PSRAM di modul WROVER — pakai pin lain.
const int RELAY_PINS[4] = {25, 26, 27, 32};
const int SENSOR_PIN = 4;
#endif

const char *RELAY_KEYS[4] = {"relay1", "relay2", "relay3", "relay4"};
const char *TEMP_KEY = "dht1_temp";
const char *HUM_KEY = "dht1_hum";

// Modul relay 5V umum terpicu LOW (IN = LOW → relay ON). Relay malah nyala saat saklar OFF → ganti ke false.
const bool RELAY_ACTIVE_LOW = true;
const uint32_t SEND_INTERVAL_MS = 10000;

DHT sensor(SENSOR_PIN, DHT21);  // AM2301 / AM2301A
NextreeIoT iot;
NextreeTimer sendTimer(SEND_INTERVAL_MS);

void setRelay(int index, bool on) {
	digitalWrite(RELAY_PINS[index], (on != RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

void readSensor() {
	float t = sensor.readTemperature();
	float h = sensor.readHumidity();
	if (isnan(t) || isnan(h)) {
		Serial.println("AM2301A gagal dibaca — periksa kabel data, pull-up, dan daya 3V3");
		return;
	}
	iot.write(TEMP_KEY, t);
	iot.write(HUM_KEY, h);
	iot.flush();
}

void setup() {
	Serial.begin(115200);

	// Level "mati" ditulis sebelum pin jadi output agar relay tidak sempat klik saat boot.
	for (int i = 0; i < 4; i++) {
		setRelay(i, false);
		pinMode(RELAY_PINS[i], OUTPUT);
	}
	sensor.begin();

	iot.setFirmwareVersion("1.0.0");
	for (int i = 0; i < 4; i++) {
		iot.onControl(RELAY_KEYS[i], [i](JsonVariantConst value) { setRelay(i, value.as<bool>()); });
	}
	iot.onStateChange([](NextreeState s) { Serial.printf("Status cloud: %s\n", nextreeStateName(s)); });
	iot.begin();
}

void loop() {
	iot.loop();
	if (sendTimer.ready()) readSensor();
}
