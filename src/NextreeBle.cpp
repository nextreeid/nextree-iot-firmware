#include "NextreeBle.h"

#if NEXTREE_HAS_BLE

#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <deque>

namespace {

constexpr size_t MAX_LINE = 1024;   // baris lebih panjang dibuang (perlindungan memori)
constexpr size_t MAX_QUEUE = 8;

NimBLEServer *server = nullptr;
NimBLECharacteristic *tx = nullptr;
SemaphoreHandle_t lock = nullptr;
std::string rxBuffer;
std::deque<std::string> lines;
volatile uint32_t gen = 0;
volatile uint16_t connHandle = 0xFFFF;
volatile bool running = false;  // false sejak end() dimulai — callback tidak boleh menyalakan advertising lagi

class ServerCallbacks : public NimBLEServerCallbacks {
	void onConnect(NimBLEServer *, NimBLEConnInfo &info) override {
		xSemaphoreTake(lock, portMAX_DELAY);
		rxBuffer.clear();
		lines.clear();
		connHandle = info.getConnHandle();
		gen = gen + 1;
		xSemaphoreGive(lock);
	}
	void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int) override {
		xSemaphoreTake(lock, portMAX_DELAY);
		rxBuffer.clear();
		lines.clear();
		connHandle = 0xFFFF;
		gen = gen + 1;
		xSemaphoreGive(lock);
		if (running) NimBLEDevice::startAdvertising();
	}
};

class RxCallbacks : public NimBLECharacteristicCallbacks {
	void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override {
		NimBLEAttValue v = c->getValue();
		xSemaphoreTake(lock, portMAX_DELAY);
		for (size_t i = 0; i < v.length(); i++) {
			char ch = (char)v.data()[i];
			if (ch == '\n') {
				if (!rxBuffer.empty() && lines.size() < MAX_QUEUE) lines.push_back(rxBuffer);
				rxBuffer.clear();
			} else if (ch != '\r') {
				if (rxBuffer.size() < MAX_LINE) rxBuffer.push_back(ch);
				else rxBuffer.clear();  // terlalu panjang — buang
			}
		}
		xSemaphoreGive(lock);
	}
};

// Statis: BLE bisa dinyalakan-dimatikan berkali-kali (begin/end) tanpa alokasi callback baru.
// NimBLE tidak menghapus callback karakteristik saat deinit, jadi `new` di sini akan bocor tiap siklus.
ServerCallbacks serverCallbacks;
RxCallbacks rxCallbacks;

/** Kosongkan antrean & tandai tidak terhubung (sesi lama tidak terbawa ke start berikutnya). */
void resetSession() {
	xSemaphoreTake(lock, portMAX_DELAY);
	rxBuffer.clear();
	rxBuffer.shrink_to_fit();
	lines.clear();
	connHandle = 0xFFFF;
	gen = gen + 1;
	xSemaphoreGive(lock);
}

}  // namespace

bool NextreeBleLink::begin(const String &name, const uint8_t mac[6], bool paired) {
	if (_active) return true;
	_name = name;
	memcpy(_mac, mac, 6);
	if (!lock) lock = xSemaphoreCreateMutex();  // sekali seumur program
	if (!lock) return false;
	resetSession();

	if (!NimBLEDevice::init(name.c_str())) return false;
	NimBLEDevice::setMTU(247);
	server = NimBLEDevice::createServer();
	server->setCallbacks(&serverCallbacks, false);
	NimBLEService *svc = server->createService(NEXTREE_BLE_SERVICE_UUID);
	NimBLECharacteristic *rx =
	    svc->createCharacteristic(NEXTREE_BLE_RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
	rx->setCallbacks(&rxCallbacks);
	tx = svc->createCharacteristic(NEXTREE_BLE_TX_UUID, NIMBLE_PROPERTY::NOTIFY);
	advertise(paired);
	running = true;
	_active = true;
	return true;
}

void NextreeBleLink::end() {
	if (!_active) return;
	running = false;
	_active = false;  // dulu, agar sendLine/readLine/connected berhenti memakai objek yang akan dihapus
	NimBLEDevice::getAdvertising()->stop();
	NimBLEDevice::deinit(true);  // menghapus server, service, karakteristik, advertising
	server = nullptr;
	tx = nullptr;
	resetSession();
}

void NextreeBleLink::advertise(bool paired) {
	NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
	adv->stop();
	NimBLEAdvertisementData data;
	data.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
	data.addServiceUUID(NEXTREE_BLE_SERVICE_UUID);
	adv->setAdvertisementData(data);

	// Scan response: nama + manufacturer data [0xFF 0xFF, versi 1, flag (bit0 = sudah dipasangkan), MAC WiFi 6 byte].
	NimBLEAdvertisementData scan;
	scan.setName(_name.c_str());
	uint8_t mfr[10] = {0xFF, 0xFF, 1, (uint8_t)(paired ? 1 : 0)};
	memcpy(mfr + 4, _mac, 6);
	scan.setManufacturerData(mfr, sizeof(mfr));
	adv->setScanResponseData(scan);
	adv->enableScanResponse(true);
	adv->start();
}

void NextreeBleLink::setPaired(bool paired) {
	if (!_active) return;
	if (connected()) return;  // advertising berhenti selama terhubung; diperbarui di koneksi berikutnya
	advertise(paired);
}

bool NextreeBleLink::connected() const { return _active && connHandle != 0xFFFF; }

uint32_t NextreeBleLink::generation() const { return gen; }

bool NextreeBleLink::readLine(String &out) {
	if (!_active) return false;
	xSemaphoreTake(lock, portMAX_DELAY);
	bool ok = !lines.empty();
	if (ok) {
		out = String(lines.front().c_str());
		lines.pop_front();
	}
	xSemaphoreGive(lock);
	return ok;
}

void NextreeBleLink::sendLine(const String &line) {
	if (!connected() || !tx) return;
	uint16_t handle = connHandle;
	size_t mtu = server->getPeerMTU(handle);
	size_t chunk = mtu > 23 ? mtu - 3 : 20;
	String payload = line + "\n";
	const uint8_t *p = (const uint8_t *)payload.c_str();
	size_t left = payload.length();
	while (left && connected()) {
		size_t n = left < chunk ? left : chunk;
		// Antrean notifikasi NimBLE terbatas — ulangi sebentar bila penuh.
		bool sent = false;
		for (int tries = 0; tries < 20 && !sent; tries++) {
			sent = tx->notify(p, n, handle);
			if (!sent) delay(10);
		}
		if (!sent) return;
		p += n;
		left -= n;
		delay(5);
	}
}

#else  // tanpa BLE: semua no-op

bool NextreeBleLink::begin(const String &, const uint8_t[6], bool) { return false; }
void NextreeBleLink::end() {}
void NextreeBleLink::setPaired(bool) {}
void NextreeBleLink::advertise(bool) {}
bool NextreeBleLink::connected() const { return false; }
uint32_t NextreeBleLink::generation() const { return 0; }
bool NextreeBleLink::readLine(String &) { return false; }
void NextreeBleLink::sendLine(const String &) {}

#endif
