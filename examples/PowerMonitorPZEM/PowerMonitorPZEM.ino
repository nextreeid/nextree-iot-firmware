/*
 * NextreeIoT — Monitoring listrik PZEM-004T v3 + relay beban
 *
 * Template console: "Monitoring Listrik (PZEM-004T)" — voltage, current, power, energy, freq, pf, relay1.
 * Widget "Monitoring Listrik" (paket Ultimate) menghitung pemakaian & biaya dari `energy` (kWh).
 * Library tambahan: "PZEM-004T-v30" (mandulaj).
 *
 * Pengkabelan: PZEM TX → GPIO16 (RX2), PZEM RX → GPIO17 (TX2), 5V, GND.
 * Proteksi lokal: relay beban diputus bila daya > MAX_POWER_W.
 */
#include <NextreeIoT.h>
#include <PZEM004Tv30.h>

const int PZEM_RX = 16;
const int PZEM_TX = 17;
const int RELAY_PIN = 25;
const float MAX_POWER_W = 2200.0f;

PZEM004Tv30 pzem(Serial2, PZEM_RX, PZEM_TX);
NextreeIoT iot;
NextreeTimer sendTimer(5000);

void setup() {
	Serial.begin(115200);
	pinMode(RELAY_PIN, OUTPUT);
	digitalWrite(RELAY_PIN, LOW);

	iot.setFirmwareVersion("1.0.0");
	iot.onControl("relay1", [](JsonVariantConst value) { digitalWrite(RELAY_PIN, value.as<bool>() ? HIGH : LOW); });
	iot.begin();
}

void loop() {
	iot.loop();
	if (!sendTimer.ready()) return;

	float v = pzem.voltage();
	if (isnan(v)) {
		Serial.println("PZEM tidak terbaca — cek kabel / sumber AC");
		return;
	}
	float a = pzem.current();
	float w = pzem.power();
	iot.write("voltage", v);
	iot.write("current", a);
	iot.write("power", w);
	iot.write("energy", pzem.energy());
	iot.write("freq", pzem.frequency());
	iot.write("pf", pzem.pf());

	if (w > MAX_POWER_W && digitalRead(RELAY_PIN) == HIGH) {
		digitalWrite(RELAY_PIN, LOW);
		iot.write("relay1", false);  // laporkan ke cloud (alert "Daya > X W" bisa ikut memberi notifikasi)
	}
	iot.flush();
}
