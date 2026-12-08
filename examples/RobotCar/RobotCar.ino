/*
 * NextreeIoT — Robot Car (template "Robot Car": motor_a, motor_b, relay1)
 *
 * Mobil 2 roda dengan driver L298N + 1 relay lampu, dikemudikan dari widget Kemudi (D-pad) di dashboard:
 * tahan tombol = jalan, lepas = berhenti. Kecepatan −100…100% (negatif = mundur).
 *
 * Pengkabelan (pin bawaan template, ESP32-S3; ESP32 klasik lihat blok #else di bawah):
 *   L298N  ENA → GPIO4, IN1 → GPIO5, IN2 → GPIO6, ENB → GPIO7, IN3 → GPIO15, IN4 → GPIO16, GND → GND
 *          Motor diberi daya baterai 7–12 V lewat terminal +12V — jangan dari ESP32. Satukan GND baterai,
 *          L298N, dan ESP32. Lepas jumper ENA/ENB agar kecepatan bisa diatur (PWM).
 *   Relay  IN → GPIO1, VCC → 5V, GND → GND
 *
 * Keselamatan (perintah dari Kemudi hanya dikirim saat tombol ditekan & dilepas):
 *   - Status keluar dari Online (WiFi/cloud putus) → motor langsung berhenti, karena perintah "lepas"
 *     mungkin tidak akan sampai.
 *   - Motor jalan lebih dari MAX_RUN_MS tanpa perintah baru → berhenti. Menangani browser yang tertutup
 *     saat mobil jalan, dan nilai motor lama yang diterima ulang saat device menyala / stream tersambung
 *     ulang. Tahan lebih lama dari ini → lepas lalu tekan lagi.
 *
 * Device dari template Robot Car lama (sebelum relay1) memakai key "lampu": ganti LAMP_KEY di bawah, atau
 * lihat key datastream di Nextree IoT → Device → Datastream.
 *
 * Board 4 MB: Tools → Partition Scheme → "Minimal SPIFFS (1.9MB APP with OTA)".
 */
#include <NextreeIoT.h>

#if CONFIG_IDF_TARGET_ESP32S3
const int MOTOR_ENA = 4, MOTOR_IN1 = 5, MOTOR_IN2 = 6;     // roda kiri  (motor_a)
const int MOTOR_ENB = 7, MOTOR_IN3 = 15, MOTOR_IN4 = 16;   // roda kanan (motor_b)
const int LAMP_PIN = 1;
#else
// ESP32 klasik: GPIO6–11 = flash, GPIO1 = TX Serial — pakai pin lain.
const int MOTOR_ENA = 25, MOTOR_IN1 = 26, MOTOR_IN2 = 27;
const int MOTOR_ENB = 14, MOTOR_IN3 = 32, MOTOR_IN4 = 33;
const int LAMP_PIN = 23;
#endif

const char *LAMP_KEY = "relay1";
// Modul relay 5V umum terpicu LOW (IN = LOW → relay ON). Lampu nyala saat saklar OFF → ganti ke false.
const bool LAMP_ACTIVE_LOW = true;
// Batas jalan tanpa perintah baru (ms). 0 = tanpa batas (tidak disarankan).
const uint32_t MAX_RUN_MS = 15000;

NextreeIoT iot;

struct Motor {
	const char *key;
	int en, in1, in2;
	float pct;
};
Motor motors[2] = {
	{"motor_a", MOTOR_ENA, MOTOR_IN1, MOTOR_IN2, 0},
	{"motor_b", MOTOR_ENB, MOTOR_IN3, MOTOR_IN4, 0},
};
uint32_t lastCommandAt = 0;

/** Kecepatan −100…100% (negatif = mundur, 0 = berhenti). */
void driveMotor(Motor &m, float pct) {
	m.pct = constrain(pct, -100.0f, 100.0f);
	digitalWrite(m.in1, m.pct > 0 ? HIGH : LOW);
	digitalWrite(m.in2, m.pct < 0 ? HIGH : LOW);
	analogWrite(m.en, (int)(fabsf(m.pct) * 255 / 100));
}

bool moving() { return motors[0].pct != 0 || motors[1].pct != 0; }

/** Laporkan kecepatan motor sebenarnya ke dashboard (tampilan Kiri/Kanan di Kemudi). */
void reportMotors() {
	for (auto &m : motors) iot.write(m.key, m.pct);
	iot.flush();  // offline: hanya masuk riwayat; dilaporkan ulang saat Online (lihat onStateChange)
}

/** Hentikan kedua motor. */
void stopAll(const char *reason) {
	if (!moving()) return;
	for (auto &m : motors) driveMotor(m, 0);
	Serial.printf("Motor berhenti: %s\n", reason);
	reportMotors();
}

void setLamp(bool on) { digitalWrite(LAMP_PIN, (on != LAMP_ACTIVE_LOW) ? HIGH : LOW); }

void setup() {
	Serial.begin(115200);

	// Aman sejak menyala: motor diam, lampu mati (level "mati" ditulis sebelum pin jadi output).
	for (auto &m : motors) {
		pinMode(m.in1, OUTPUT);
		pinMode(m.in2, OUTPUT);
		pinMode(m.en, OUTPUT);
		driveMotor(m, 0);
	}
	setLamp(false);
	pinMode(LAMP_PIN, OUTPUT);

	iot.setFirmwareVersion("1.0.0");
	for (auto &m : motors) {
		Motor *mp = &m;
		iot.onControl(m.key, [mp](JsonVariantConst v) {
			driveMotor(*mp, v.as<float>());
			lastCommandAt = millis();
		});
	}
	iot.onControl(LAMP_KEY, [](JsonVariantConst v) { setLamp(v.as<bool>()); });
	iot.onStateChange([](NextreeState s) {
		Serial.printf("Status cloud: %s\n", nextreeStateName(s));
		if (s == NextreeState::Online) reportMotors();  // samakan dashboard dengan kondisi motor (mis. 0 setelah putus)
		else stopAll("tidak online");
	});
	iot.begin();
}

void loop() {
	iot.loop();
	if (MAX_RUN_MS && moving() && millis() - lastCommandAt > MAX_RUN_MS) stopAll("batas waktu jalan");
}
