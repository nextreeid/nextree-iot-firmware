/*
 * Transport BLE internal NextreeIoT — "UART" JSON per baris di atas GATT (NimBLE-Arduino 2.x).
 * Protokol & keamanan: lihat README bagian "Setup lewat Bluetooth" dan nextree-api/docs/IOT-BLE.md.
 *
 * Bergantung pada NimBLE-Arduino 2.x (dipasang otomatis bersama library). Nonaktif di chip tanpa BLE
 * (ESP32-S2) atau bila build flag `-DNEXTREE_NO_BLE` diset; saat runtime: `iot.setBle(false)`.
 */
#pragma once

#include <Arduino.h>  // sdkconfig: CONFIG_BT_ENABLED hanya di chip ber-Bluetooth (bukan ESP32-S2)

#if !defined(NEXTREE_NO_BLE) && defined(CONFIG_BT_ENABLED)
#define NEXTREE_HAS_BLE 1
#else
#define NEXTREE_HAS_BLE 0
#endif

#define NEXTREE_BLE_SERVICE_UUID "6e5a0001-8f3c-4a7b-9d2e-4e5854524545"
#define NEXTREE_BLE_RX_UUID "6e5a0002-8f3c-4a7b-9d2e-4e5854524545"  // app → device (write)
#define NEXTREE_BLE_TX_UUID "6e5a0003-8f3c-4a7b-9d2e-4e5854524545"  // device → app (notify)

class NextreeBleLink {
public:
	/** Mulai GATT server + advertising. `mac` = 6 byte MAC WiFi (dicantumkan di scan response). */
	bool begin(const String &name, const uint8_t mac[6], bool paired);
	/**
	 * Hentikan advertising, matikan stack NimBLE, dan kembalikan RAM-nya. `begin()` boleh dipanggil lagi
	 * sesudahnya. Jangan dipanggil dari callback NimBLE.
	 */
	void end();
	/** Perbarui flag "sudah dipasangkan" di data advertising. */
	void setPaired(bool paired);
	bool active() const { return _active; }
	bool connected() const;
	/** Berubah setiap ada koneksi baru (untuk mereset sesi: nonce, status auth). */
	uint32_t generation() const;
	/** Ambil satu baris lengkap yang diterima (tanpa '\n'). */
	bool readLine(String &out);
	/** Kirim satu baris (ditambah '\n'), dipecah sesuai MTU. */
	void sendLine(const String &line);

private:
	bool _active = false;
	String _name;
	uint8_t _mac[6] = {0};
	void advertise(bool paired);
};
