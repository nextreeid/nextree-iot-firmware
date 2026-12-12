/*
 * NextreeIoT — library ESP32 untuk Nextree IoT Cloud (https://iot.nextree.id)
 *
 * - Setup WiFi & pairing lewat aplikasi Nextree IoT (Bluetooth LE) atau kredensial manual.
 * - Data live ke Firebase RTDB, perintah kontrol (relay) lewat streaming SSE.
 * - Riwayat dikirim berkala ke /api/device/ingest (store & forward saat offline).
 * - Update firmware OTA dari Nextree IoT (unduh, verifikasi SHA-256/MD5, flash, restart, lapor status).
 *
 * Dependensi: ArduinoJson v7, NimBLE-Arduino 2.x (setup Bluetooth). Core: Arduino-ESP32 2.x / 3.x / 4.x.
 */
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <functional>
#include <vector>
#include "NextreeBle.h"

#ifndef NEXTREE_API_URL
#define NEXTREE_API_URL "https://api.nextree.id"
#endif

#define NEXTREE_IOT_VERSION "0.5.2"

/** Maksimal sampel riwayat yang ditahan di RAM saat offline / menunggu jadwal kirim. */
#ifndef NEXTREE_MAX_PENDING_SAMPLES
#define NEXTREE_MAX_PENDING_SAMPLES 120
#endif

enum class NextreeState : uint8_t {
	Idle,
	Provisioning,   // menunggu setup lewat aplikasi (Bluetooth)
	ConnectingWiFi,
	Pairing,
	Authenticating,
	Online,
	Offline,        // WiFi/Cloud terputus — data ditahan, mencoba ulang
	Suspended,      // device dinonaktifkan / langganan tidak aktif — mencoba ulang berkala
	Updating        // mengunduh & memasang firmware OTA (berakhir dengan restart bila berhasil)
};

const char *nextreeStateName(NextreeState s);

using NextreeControlHandler = std::function<void(JsonVariantConst value)>;
using NextreeStateHandler = std::function<void(NextreeState state)>;
/** Kembalikan `false` untuk menunda update (mis. pompa sedang menyala) — ditanya lagi 1 menit kemudian. */
using NextreeOtaRequestHandler = std::function<bool(const char *version)>;
using NextreeOtaProgressHandler = std::function<void(size_t written, size_t total)>;

/** Timer sederhana non-blocking: `if (timer.ready()) { ... }`. */
class NextreeTimer {
public:
	explicit NextreeTimer(uint32_t intervalMs) : _interval(intervalMs) {}
	bool ready() {
		uint32_t now = millis();
		if (_first || now - _last >= _interval) {
			_first = false;
			_last = now;
			return true;
		}
		return false;
	}
	void setInterval(uint32_t ms) { _interval = ms; }

private:
	uint32_t _interval;
	uint32_t _last = 0;
	bool _first = true;
};

class NextreeIoT {
public:
	NextreeIoT();

	// ------------------------------------------------------------ konfigurasi (sebelum begin)
	/** WiFi tetap. Tanpa ini, WiFi diatur lewat aplikasi (Bluetooth) dan disimpan di NVS. */
	void setWiFi(const char *ssid, const char *password);
	/** Kredensial manual dari Nextree IoT (Device → Kredensial Manual). Tanpa ini, pairing lewat aplikasi (Bluetooth). */
	void setCredentials(const char *deviceId, const char *deviceSecret);
	void setApiUrl(const char *url);
	void setFirmwareVersion(const char *version);
	/**
	 * Root CA (PEM) khusus untuk verifikasi TLS. Bila tidak diisi, sertifikat diverifikasi dengan
	 * bundle CA publik bawaan ESP-IDF (sama seperti browser) — tidak perlu apa-apa untuk server Nextree.
	 */
	void setRootCA(const char *pem);
	/**
	 * HANYA untuk pengembangan (mis. server lokal dengan sertifikat self-signed): matikan verifikasi
	 * sertifikat TLS. Jangan dipakai di produksi — device secret & token bisa disadap. Lihat README.
	 */
	void setInsecureTls(bool insecure = true);
	/** Tombol reset pabrik (tahan `holdMs`). Default GPIO0 (BOOT), 5 detik. `-1` = nonaktif. */
	void setResetButton(int pin, uint32_t holdMs = 5000);
	/** Prefix nama Bluetooth (default "Nextree" → "Nextree-A1B2"). */
	void setSetupName(const char *prefix);
	/** @deprecated Portal WiFi dihapus di 0.4.0; sama dengan `setSetupName`. */
	void setPortalName(const char *prefix) { setSetupName(prefix); }
	/** Tulis balik nilai kontrol ke `state` setelah handler dijalankan (default true). */
	void setAutoAck(bool enabled);

	/** Terima update firmware OTA dari Nextree IoT (default true). */
	void setOta(bool enabled);
	/**
	 * Setup WiFi & kode pairing lewat aplikasi mobile Nextree IoT (Bluetooth LE, default true).
	 * Device yang sudah dipasangkan hanya bisa diubah pemiliknya (bukti dari server). Tidak tersedia di
	 * ESP32-S2. Matikan untuk menghemat ±40 KB RAM.
	 */
	void setBle(bool enabled);
	/**
	 * Default (false): Bluetooth hanya menyala saat dibutuhkan, agar RAM & radio dipakai WiFi:
	 *   - selama belum ada WiFi / belum dipasangkan (menunggu setup),
	 *   - 3 menit pertama setelah device menyala (ganti WiFi: cabut-colok device lalu buka aplikasi),
	 *   - bila tidak online lebih dari 2 menit (mis. router diganti).
	 * Di luar itu Bluetooth dimatikan (tidak saat aplikasi sedang tersambung).
	 * `true` = Bluetooth selalu menyala (perilaku ≤ 0.4).
	 */
	void setBleAlwaysOn(bool enabled);
	/** Bluetooth setup aktif (advertising / terhubung ke aplikasi). */
	bool bleActive() const { return _ble.active(); }

	void onControl(const char *key, NextreeControlHandler handler);
	void onStateChange(NextreeStateHandler handler);
	/** Dipanggil sebelum update OTA dimulai; kembalikan `false` untuk menunda. */
	void onOtaRequest(NextreeOtaRequestHandler handler);
	/** Progres unduhan OTA (dipanggil tiap ±1%). */
	void onOtaProgress(NextreeOtaProgressHandler handler);

	// ------------------------------------------------------------------- siklus hidup
	/**
	 * Hubungkan WiFi, pairing/autentikasi, mulai streaming. Belum ada WiFi / kode pairing → menunggu setup
	 * lewat aplikasi Nextree IoT (Bluetooth, blocking sampai disimpan). WiFi tersimpan tapi gagal terhubung
	 * → kembali `false`, `loop()` terus mencoba; WiFi baru bisa diatur lewat aplikasi kapan saja.
	 */
	bool begin();
	/** Panggil sesering mungkin di `loop()` — hindari `delay()` panjang. */
	void loop();

	// ------------------------------------------------------------------------ data
	void write(const char *key, float value);
	void write(const char *key, double value) { write(key, (float)value); }
	void write(const char *key, int value);
	void write(const char *key, long value) { write(key, (int)value); }
	void write(const char *key, unsigned int value) { write(key, (int)value); }
	void write(const char *key, bool value);
	void write(const char *key, const char *value);
	void write(const char *key, const String &value) { write(key, value.c_str()); }
	/** Kirim semua nilai yang ditulis sejak flush terakhir (1 update RTDB + 1 sampel riwayat). */
	bool flush();

	// ---------------------------------------------------------------------- status
	NextreeState state() const { return _state; }
	bool connected() const { return _state == NextreeState::Online; }
	const String &deviceId() const { return _deviceId; }
	uint32_t ingestIntervalSec() const { return _ingestIntervalSec; }
	size_t pendingSamples() const { return _samples.size(); }
	/** Versi firmware OTA yang menunggu dipasang ("" bila tidak ada). */
	const String &pendingOtaVersion() const { return _ota.version; }

	/** Tanyakan ke server apakah ada update OTA (otomatis saat login & saat dikirim dari Nextree IoT). */
	void checkOta() { _otaCheck = true; }

	/** Hapus WiFi & kredensial dari NVS lalu restart (kembali ke mode pairing). */
	void factoryReset();

private:
	struct ControlHandler {
		String key;
		NextreeControlHandler fn;
	};
	struct OtaOffer {
		String id, version, md5, sha256, url;
		size_t size = 0;
	};

	// konfigurasi
	String _apiUrl = NEXTREE_API_URL;
	String _fw = "0.0.0";
	String _wifiSsid, _wifiPass;
	bool _wifiFixed = false;
	String _deviceId, _deviceSecret;
	bool _credsFixed = false;
	const char *_rootCA = nullptr;
	bool _insecureTls = false;
	int _resetPin = 0;
	uint32_t _resetHoldMs = 5000;
	String _setupPrefix = "Nextree";
	bool _autoAck = true;
	std::vector<ControlHandler> _handlers;
	NextreeStateHandler _stateHandler;
	bool _otaEnabled = true;
	bool _bleEnabled = true;
	bool _bleAlwaysOn = false;
	NextreeOtaRequestHandler _otaRequestHandler;
	NextreeOtaProgressHandler _otaProgressHandler;

	// sesi cloud
	NextreeState _state = NextreeState::Idle;
	String _apiKey, _dbUrl, _dbHost;
	String _idToken, _refreshToken;
	uint32_t _tokenExpiresAt = 0;   // millis
	uint32_t _configFetchedAt = 0;  // millis
	uint32_t _heartbeatSec = 30;
	uint32_t _ingestIntervalSec = 60;
	uint32_t _configVersion = 0;
	String _pathState, _pathControl, _pathStatus;

	// data
	JsonDocument _pending;
	std::vector<String> _samples;   // JSON {"ts":..,"data":{..}}
	uint32_t _lastIngest = 0;
	uint32_t _ingestBackoffUntil = 0;
	uint32_t _lastHeartbeat = 0;
	uint32_t _lastRetry = 0;
	uint32_t _retryDelay = 5000;
	uint32_t _resetPressedAt = 0;

	// streaming kontrol (SSE)
	WiFiClientSecure _stream;
	bool _streamOpen = false;
	bool _streamChunked = false;
	long _chunkRemaining = 0;
	String _line, _event;
	uint32_t _streamLastData = 0;
	JsonDocument _controlCache;

	// OTA
	OtaOffer _ota;
	bool _otaCheck = false;
	bool _otaConfirmed = false;   // laporan "success" setelah restart OTA sudah terkirim
	uint32_t _otaRetryFrom = 0, _otaRetryWait = 0;      // jeda sebelum mencoba update lagi
	uint32_t _otaConfirmFrom = 0, _otaConfirmWait = 0;  // jeda sebelum mengulang laporan "success"

	Preferences _prefs;

	// ketahanan koneksi
	uint32_t _wifiDownSince = 0;  // millis (0 = terhubung)
	bool _timeConfigured = false;
	uint8_t _authRejects = 0;     // 401 berturut-turut sebelum kredensial dihapus

	// setup Bluetooth
	NextreeBleLink _ble;
	uint32_t _bleGen = 0;
	String _bleNonce;
	bool _bleAuthed = false;
	uint8_t _bleAuthFails = 0;
	bool _bleBusy = false;
	uint32_t _notOnlineSince = 0;  // millis saat terakhir keluar dari Online (0 = sedang online)

	void setState(NextreeState s);
	void loadPrefs();
	bool connectWiFi(uint32_t timeoutMs);
	bool tryWiFi(const String &ssid, const String &pass, uint32_t timeoutMs, String &error);
	void onWiFiUp();
	String setupName();
	void waitForSetup(const String &message);
	bool pair(const String &code);
	int pairRequest(const String &code, String &error);
	bool authenticate();
	bool signInWithCustomToken(const String &customToken);
	bool refreshIdToken();
	bool ensureToken();
	void handleAuthFailure(int status, const String &body);

	void secure(WiFiClientSecure &client);
	int request(const String &url, const char *method, const String &body, String &response, const char *contentType = "application/json", const char *authorization = nullptr);
	String rtdbUrl(const String &path, bool silent);
	bool rtdbPatch(const String &path, const String &json);

	bool openStream();
	void closeStream();
	void pollStream();
	void handleStreamLine(const String &line);
	void handleStreamEvent(const String &event, const String &data);
	bool applyControl(const String &key, JsonVariantConst value, bool force);

	void sendHeartbeat(bool online);
	void pushSample(const String &dataJson);
	void sendIngest();
	uint64_t epochMs() const;
	void checkResetButton();
	String deviceAuth() const;

	void parseOtaOffer(JsonVariantConst offer);
	bool fetchOtaOffer();
	void runOta();
	bool downloadAndFlash(const OtaOffer &offer, String &error, bool &permanent);
	bool reportOta(const String &firmwareId, const char *status, const String &message);
	void confirmOtaBoot();

	void bleStart();
	void bleStop(const char *reason);
	/** Nyalakan / matikan Bluetooth sesuai aturan di `setBleAlwaysOn`. Dipanggil dari `loop()`. */
	void bleUpdate(uint32_t now);
	void bleService();
	void bleHandle(const String &line);
	void bleSend(JsonDocument &doc);
	void bleError(const char *op, const char *code, const String &message);
	void bleHello();
	void bleAuth(const String &proof);
	void bleScan();
	void bleSave(JsonObjectConst cmd);
};
