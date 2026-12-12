#include "NextreeIoT.h"

#include <HTTPClient.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_mac.h>
#include <mbedtls/md.h>
#include <sys/time.h>
#include <string.h>
#include <vector>

#define NX_LOG(fmt, ...) Serial.printf("[Nextree] " fmt "\n", ##__VA_ARGS__)

static const char *PREFS_NS = "nextree";
static const uint32_t CONFIG_REFRESH_MS = 6UL * 3600UL * 1000UL;  // ambil ulang konfigurasi tiap 6 jam
static const uint32_t STREAM_IDLE_MS = 90UL * 1000UL;              // RTDB kirim keep-alive ±30 dtk
// Menunggu setup lewat Bluetooth: restart berkala (bila tidak ada aplikasi yang tersambung) agar
// stack Bluetooth/WiFi kembali bersih.
static const uint32_t SETUP_RESTART_MS = 15UL * 60UL * 1000UL;
// Secret ditolak (401) sebanyak ini berturut-turut baru dihapus (hindari reset karena gangguan sesaat).
static const uint8_t AUTH_REJECT_LIMIT = 3;
static const size_t MAX_LINE = 4096;
static const uint8_t OTA_MAX_TRIES = 5;                            // termasuk percobaan yang terputus restart
static const uint32_t OTA_DEFER_MS = 60UL * 1000UL;                // onOtaRequest() menolak → tanya lagi
// Bluetooth (lihat setBleAlwaysOn): menyala sejak boot selama ini, lalu hanya bila tidak online selama
// BLE_OFFLINE_MS berturut-turut.
static const uint32_t BLE_BOOT_WINDOW_MS = 3UL * 60UL * 1000UL;
static const uint32_t BLE_OFFLINE_MS = 2UL * 60UL * 1000UL;

const char *nextreeStateName(NextreeState s) {
	switch (s) {
		case NextreeState::Idle: return "idle";
		case NextreeState::Provisioning: return "setup";
		case NextreeState::ConnectingWiFi: return "wifi";
		case NextreeState::Pairing: return "pairing";
		case NextreeState::Authenticating: return "auth";
		case NextreeState::Online: return "online";
		case NextreeState::Offline: return "offline";
		case NextreeState::Suspended: return "suspended";
		case NextreeState::Updating: return "updating";
	}
	return "?";
}

NextreeIoT::NextreeIoT() {}

// ===================================================================== konfigurasi

void NextreeIoT::setWiFi(const char *ssid, const char *password) {
	_wifiSsid = ssid ? ssid : "";
	_wifiPass = password ? password : "";
	_wifiFixed = _wifiSsid.length() > 0;
}

void NextreeIoT::setCredentials(const char *deviceId, const char *deviceSecret) {
	_deviceId = deviceId ? deviceId : "";
	_deviceSecret = deviceSecret ? deviceSecret : "";
	_credsFixed = _deviceId.length() > 0 && _deviceSecret.length() > 0;
}

void NextreeIoT::setApiUrl(const char *url) {
	_apiUrl = url;
	while (_apiUrl.endsWith("/")) _apiUrl.remove(_apiUrl.length() - 1);
}

void NextreeIoT::setFirmwareVersion(const char *version) { _fw = version; }
void NextreeIoT::setRootCA(const char *pem) { _rootCA = pem; }
void NextreeIoT::setInsecureTls(bool insecure) { _insecureTls = insecure; }
void NextreeIoT::setResetButton(int pin, uint32_t holdMs) {
	_resetPin = pin;
	_resetHoldMs = holdMs;
}
void NextreeIoT::setSetupName(const char *prefix) { _setupPrefix = prefix; }
void NextreeIoT::setAutoAck(bool enabled) { _autoAck = enabled; }
void NextreeIoT::setOta(bool enabled) { _otaEnabled = enabled; }
void NextreeIoT::setBle(bool enabled) { _bleEnabled = enabled; }
void NextreeIoT::setBleAlwaysOn(bool enabled) { _bleAlwaysOn = enabled; }
void NextreeIoT::onOtaRequest(NextreeOtaRequestHandler handler) { _otaRequestHandler = handler; }
void NextreeIoT::onOtaProgress(NextreeOtaProgressHandler handler) { _otaProgressHandler = handler; }

void NextreeIoT::onControl(const char *key, NextreeControlHandler handler) {
	_handlers.push_back({String(key), handler});
}

void NextreeIoT::onStateChange(NextreeStateHandler handler) { _stateHandler = handler; }

void NextreeIoT::setState(NextreeState s) {
	if (_state == s) return;
	_state = s;
	if (s == NextreeState::Online) _notOnlineSince = 0;
	else if (!_notOnlineSince) _notOnlineSince = millis() | 1;
	NX_LOG("status: %s", nextreeStateName(s));
	if (_stateHandler) _stateHandler(s);
}

void NextreeIoT::loadPrefs() {
	_prefs.begin(PREFS_NS, true);
	if (!_wifiFixed) {
		_wifiSsid = _prefs.getString("ssid", "");
		_wifiPass = _prefs.getString("pass", "");
	}
	if (!_credsFixed) {
		_deviceId = _prefs.getString("id", "");
		_deviceSecret = _prefs.getString("secret", "");
	}
	_prefs.end();
}

// ===================================================================== siklus hidup

bool NextreeIoT::begin() {
	NX_LOG("NextreeIoT %s, firmware %s", NEXTREE_IOT_VERSION, _fw.c_str());
	if (_resetPin >= 0) pinMode(_resetPin, INPUT_PULLUP);
	loadPrefs();

	_prefs.begin(PREFS_NS, true);
	String code = _prefs.getString("code", "");
	String lastError = _prefs.getString("err", "");
	_prefs.end();

	bleStart();

	// Belum punya WiFi atau belum punya kredensial & kode pairing → tunggu setup lewat aplikasi
	// (Bluetooth). Device restart setelah disimpan.
	if (_wifiSsid.isEmpty() || (_deviceSecret.isEmpty() && code.isEmpty())) waitForSetup(lastError);

	if (!connectWiFi(20000)) {
		// Router bisa saja belum siap (mis. listrik baru menyala): loop() terus mencoba dan WiFi tersimpan
		// tidak dihapus. WiFi baru bisa diatur lewat aplikasi: Bluetooth menyala di 3 menit pertama dan
		// bila tidak online lebih dari 2 menit (lihat bleUpdate).
		NX_LOG("WiFi \"%s\" belum terhubung — mencoba terus di loop()", _wifiSsid.c_str());
		_wifiDownSince = millis() | 1;
		setState(NextreeState::Offline);
		return false;
	}

	if (_deviceSecret.isEmpty() && !pair(code)) {
		setState(NextreeState::Offline);
		return false;
	}
	if (!authenticate()) return false;
	openStream();
	sendHeartbeat(true);
	setState(NextreeState::Online);
	return true;
}

void NextreeIoT::loop() {
	checkResetButton();
	uint32_t now = millis();

	bleService();
	bleUpdate(now);

	if (WiFi.status() != WL_CONNECTED) {
		if (_state == NextreeState::Online) {
			closeStream();
			setState(NextreeState::Offline);
		}
		if (!_wifiDownSince) _wifiDownSince = now | 1;
		if (now - _lastRetry > _retryDelay) {
			_lastRetry = now;
			NX_LOG("WiFi terputus, menghubungkan ulang...");
			if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
			if (WiFi.SSID() == _wifiSsid) WiFi.reconnect();
			else WiFi.begin(_wifiSsid.c_str(), _wifiPass.c_str());
		}
		return;
	}
	if (_wifiDownSince) {
		_wifiDownSince = 0;
		onWiFiUp();
	}

	if (_state == NextreeState::Offline || _state == NextreeState::Suspended) {
		if (now - _lastRetry < _retryDelay) return;
		_lastRetry = now;
		if (_deviceSecret.isEmpty()) {
			// Pairing tertunda (WiFi belum siap saat menyala / server tak terjangkau).
			_prefs.begin(PREFS_NS, true);
			String code = _prefs.getString("code", "");
			_prefs.end();
			if (code.isEmpty()) waitForSetup("Masukkan kode pairing lewat aplikasi Nextree IoT.");
			if (!pair(code)) {
				_retryDelay = min<uint32_t>(_retryDelay * 2, 300000);
				return;
			}
		}
		if (authenticate()) {
			_retryDelay = 5000;
			openStream();
			sendHeartbeat(true);
			setState(NextreeState::Online);
		} else {
			_retryDelay = min<uint32_t>(_retryDelay * 2, 300000);
		}
		return;
	}
	if (_state != NextreeState::Online) return;

	if (!ensureToken()) {
		closeStream();
		setState(NextreeState::Offline);
		return;
	}
	// Ambil ulang konfigurasi (interval ingest, datastream) secara berkala.
	if (now - _configFetchedAt > CONFIG_REFRESH_MS) authenticate();

	if (!_streamOpen && now - _lastRetry > _retryDelay) {
		_lastRetry = now;
		_retryDelay = openStream() ? 5000 : min<uint32_t>(_retryDelay * 2, 60000);
	}
	pollStream();

	if (!_otaConfirmed && now - _otaConfirmFrom >= _otaConfirmWait) confirmOtaBoot();
	if (_otaEnabled) {
		if (_otaCheck) {
			_otaCheck = false;
			fetchOtaOffer();
		}
		if (_ota.id.length() && millis() - _otaRetryFrom >= _otaRetryWait) runOta();
		if (_state != NextreeState::Online) return;
	}

	if (now - _lastHeartbeat > _heartbeatSec * 1000UL) sendHeartbeat(true);
	// Backoff memakai selisih bertanda (aman saat millis() melimpah ±49 hari) dan dikosongkan begitu
	// lewat — nilai lama yang dibiarkan bisa terbaca "masa depan" lagi setelah ±24,8 hari.
	if (_ingestBackoffUntil && (int32_t)(now - _ingestBackoffUntil) >= 0) _ingestBackoffUntil = 0;
	if (!_samples.empty() && now - _lastIngest > _ingestIntervalSec * 1000UL && !_ingestBackoffUntil) sendIngest();
}

// ============================================================================ WiFi

bool NextreeIoT::connectWiFi(uint32_t timeoutMs) {
	setState(NextreeState::ConnectingWiFi);
	WiFi.mode(WIFI_STA);
	WiFi.setAutoReconnect(true);
	WiFi.begin(_wifiSsid.c_str(), _wifiPass.c_str());
	NX_LOG("menghubungkan ke WiFi \"%s\"...", _wifiSsid.c_str());
	uint32_t start = millis();
	while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
		checkResetButton();
		bleService();
		delay(50);
	}
	if (WiFi.status() != WL_CONNECTED) return false;
	onWiFiUp();
	return true;
}

void NextreeIoT::onWiFiUp() {
	NX_LOG("WiFi terhubung, IP %s, RSSI %d dBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
	if (!_timeConfigured) {
		configTime(0, 0, "pool.ntp.org", "time.google.com");
		_timeConfigured = true;
	}
}

namespace {
/** Alasan putus WiFi terakhir (event STA_DISCONNECTED) untuk pesan error yang jelas di aplikasi. */
volatile uint8_t lastDisconnectReason = 0;
volatile uint8_t disconnectCount = 0;
bool reasonHooked = false;

bool isAuthReason(uint8_t r) {
	// AUTH_EXPIRE, 4WAY_HANDSHAKE_TIMEOUT, AUTH_FAIL, ASSOC_FAIL, HANDSHAKE_TIMEOUT
	return r == 2 || r == 15 || r == 202 || r == 203 || r == 204;
}
bool isNoApReason(uint8_t r) { return r == 201 || r == 210 || r == 211 || r == 212; }
}  // namespace

/** Uji WiFi baru tanpa menyimpan. Mengisi `error` dengan alasan yang bisa dipahami pengguna. */
bool NextreeIoT::tryWiFi(const String &ssid, const String &pass, uint32_t timeoutMs, String &error) {
	if (!reasonHooked) {
		WiFi.onEvent(
		    [](WiFiEvent_t, WiFiEventInfo_t info) {
			    lastDisconnectReason = info.wifi_sta_disconnected.reason;
			    disconnectCount = disconnectCount + 1;
		    },
		    ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
		reasonHooked = true;
	}
	wifi_mode_t mode = WiFi.getMode();
	if (mode == WIFI_OFF) WiFi.mode(WIFI_STA);
	else if (mode == WIFI_AP) WiFi.mode(WIFI_AP_STA);
	WiFi.disconnect(false);
	delay(200);
	lastDisconnectReason = 0;
	disconnectCount = 0;
	WiFi.begin(ssid.c_str(), pass.c_str());
	NX_LOG("uji WiFi \"%s\"...", ssid.c_str());

	uint8_t authFails = 0, noAp = 0, seen = 0;
	uint32_t start = millis();
	while (millis() - start < timeoutMs) {
		if (WiFi.status() == WL_CONNECTED) {
			onWiFiUp();
			return true;
		}
		if (disconnectCount != seen) {
			seen = disconnectCount;
			if (isAuthReason(lastDisconnectReason)) authFails++;
			else if (isNoApReason(lastDisconnectReason)) noAp++;
			if (authFails >= 2) {
				error = "Password WiFi \"" + ssid + "\" salah.";
				break;
			}
			if (noAp >= 3) {
				error = "WiFi \"" + ssid + "\" tidak ditemukan. Pastikan nama benar, jaringan 2.4 GHz, dan device dekat router.";
				break;
			}
		}
		checkResetButton();
		delay(100);
	}
	if (error.isEmpty())
		error = "Gagal terhubung ke WiFi \"" + ssid + "\" (waktu habis). Periksa password & jarak ke router.";
	NX_LOG("uji WiFi gagal: %s", error.c_str());
	WiFi.disconnect(false);
	return false;
}

/** Nama Bluetooth: "<prefix>-XXXX" (2 byte terakhir MAC WiFi). */
String NextreeIoT::setupName() {
	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_WIFI_STA);  // dari eFuse — valid sebelum WiFi aktif
	char name[40];
	snprintf(name, sizeof(name), "%s-%02X%02X", _setupPrefix.c_str(), mac[4], mac[5]);
	return name;
}

/**
 * Menunggu setup WiFi & pairing lewat aplikasi Nextree IoT (Bluetooth). Tidak kembali: device restart
 * setelah aplikasi menyimpan, atau berkala bila tidak ada aplikasi yang tersambung.
 */
void NextreeIoT::waitForSetup(const String &message) {
	setState(NextreeState::Provisioning);
	closeStream();
	bleStart();  // bisa sudah dimatikan (dipanggil dari loop() saat kode pairing hilang)
	WiFi.disconnect(true);
	WiFi.mode(WIFI_STA);  // untuk perintah "scan" dari aplikasi
	if (message.length()) NX_LOG("%s", message.c_str());
	if (_ble.active()) {
		NX_LOG("menunggu setup: buka aplikasi Nextree IoT → pilih device → Atur lewat Bluetooth → \"%s\"",
		       setupName().c_str());
	} else {
		NX_LOG("Bluetooth tidak tersedia (ESP32-S2 / setBle(false) / NEXTREE_NO_BLE) — isi WiFi & kredensial "
		       "dengan setWiFi() dan setCredentials() (lihat contoh ManualCredentials)");
	}
	uint32_t started = millis();
	while (true) {
		checkResetButton();
		bleStart();  // coba ulang (berjeda) bila gagal dinyalakan
		bleService();
		if (_ble.connected()) started = millis();  // jangan restart saat aplikasi sedang mengatur device
		if (_ble.active() && millis() - started > SETUP_RESTART_MS) {
			NX_LOG("belum ada setup, restart");
			ESP.restart();
		}
		delay(10);
	}
}

// ======================================================================= HTTP & TLS

// Bundle CA publik yang sudah tertanam di ESP-IDF (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE, libmbedtls),
// ±64 KB flash. Build flag -DNEXTREE_TLS_NO_CA_BUNDLE membuangnya: wajib setRootCA() (tetap aman —
// tanpa root CA koneksi ditolak, bukan jatuh ke tanpa verifikasi).
#ifndef NEXTREE_TLS_NO_CA_BUNDLE
extern const uint8_t nextree_ca_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t nextree_ca_bundle_end[] asm("_binary_x509_crt_bundle_end");
#endif

void NextreeIoT::secure(WiFiClientSecure &client) {
	if (_insecureTls) {
		client.setInsecure();
	} else if (_rootCA) {
		client.setCACert(_rootCA);
	} else {
#ifdef NEXTREE_TLS_NO_CA_BUNDLE
		NX_LOG("TLS: NEXTREE_TLS_NO_CA_BUNDLE aktif tetapi setRootCA() belum dipanggil — koneksi akan ditolak");
#elif defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
		client.setCACertBundle(nextree_ca_bundle_start, nextree_ca_bundle_end - nextree_ca_bundle_start);
#else
		client.setCACertBundle(nextree_ca_bundle_start);
#endif
	}
}

int NextreeIoT::request(const String &url, const char *method, const String &body, String &response,
                        const char *contentType, const char *authorization) {
	WiFiClientSecure client;
	secure(client);
	HTTPClient http;
	http.setTimeout(10000);
	http.setReuse(false);
	if (!http.begin(client, url)) return -1;
	if (contentType) http.addHeader("Content-Type", contentType);
	if (authorization) http.addHeader("Authorization", authorization);
	int code = strcmp(method, "GET") == 0 ? http.GET() : http.sendRequest(method, body);
	response = code > 0 ? http.getString() : String();
	http.end();
	return code;
}

// ============================================================== pairing & autentikasi

/** Tukar kode pairing → deviceId + secret (disimpan di NVS). Mengembalikan status HTTP. */
int NextreeIoT::pairRequest(const String &code, String &error) {
	setState(NextreeState::Pairing);
	JsonDocument req;
	req["code"] = code;
	req["mac"] = WiFi.macAddress();
	req["chip"] = ESP.getChipModel();
	req["fw"] = _fw;
	String body, resp;
	serializeJson(req, body);
	int status = request(_apiUrl + "/api/device/pair", "POST", body, resp);
	if (status == 200) {
		JsonDocument doc;
		deserializeJson(doc, resp);
		_deviceId = doc["data"]["deviceId"].as<String>();
		_deviceSecret = doc["data"]["deviceSecret"].as<String>();
		_prefs.begin(PREFS_NS, false);
		_prefs.putString("id", _deviceId);
		_prefs.putString("secret", _deviceSecret);
		_prefs.remove("code");
		_prefs.remove("err");
		_prefs.end();
		_authRejects = 0;
		NX_LOG("pairing berhasil: %s (%s)", doc["data"]["name"] | "", _deviceId.c_str());
		return status;
	}
	NX_LOG("pairing gagal (HTTP %d): %s", status, resp.c_str());
	error = status == 401   ? "Kode pairing salah atau kedaluwarsa. Buat kode baru di Nextree IoT."
	        : status == 403 ? "Device dinonaktifkan pemiliknya."
	        : status > 0    ? "Server Nextree menolak (HTTP " + String(status) + "). Coba lagi."
	                        : "Server Nextree tidak terjangkau. Periksa koneksi internet WiFi.";
	return status;
}

bool NextreeIoT::pair(const String &code) {
	String error;
	int status = pairRequest(code, error);
	if (status == 200) return true;
	if (status == 401 || status == 403) {
		// Kode tidak bisa dipakai lagi → kembali menunggu setup lewat Bluetooth, dengan pesan.
		_prefs.begin(PREFS_NS, false);
		_prefs.remove("code");
		_prefs.putString("err", error);
		_prefs.end();
		delay(500);
		ESP.restart();
	}
	return false;  // jaringan / server — coba lagi nanti (kode tetap disimpan)
}

bool NextreeIoT::authenticate() {
	// Penyegaran konfigurasi berkala terjadi saat Online — status tidak diubah kecuali gagal.
	const bool wasOnline = _state == NextreeState::Online;
	if (!wasOnline) setState(NextreeState::Authenticating);
	JsonDocument req;
	req["deviceId"] = _deviceId;
	req["deviceSecret"] = _deviceSecret;
	req["fw"] = _fw;
	String body, resp;
	serializeJson(req, body);
	int status = request(_apiUrl + "/api/device/token", "POST", body, resp);
	if (status != 200) {
		handleAuthFailure(status, resp);
		return false;
	}
	_authRejects = 0;

	JsonDocument doc;
	if (deserializeJson(doc, resp)) {
		NX_LOG("respons token tidak valid");
		setState(NextreeState::Offline);
		return false;
	}
	JsonObjectConst data = doc["data"];
	_apiKey = data["firebase"]["apiKey"].as<String>();
	_dbUrl = data["firebase"]["databaseURL"].as<String>();
	while (_dbUrl.endsWith("/")) _dbUrl.remove(_dbUrl.length() - 1);
	_dbHost = _dbUrl;
	_dbHost.replace("https://", "");
	int slash = _dbHost.indexOf('/');
	if (slash > 0) _dbHost = _dbHost.substring(0, slash);

	JsonObjectConst dev = data["device"];
	_heartbeatSec = dev["heartbeatSec"] | 30;
	_ingestIntervalSec = dev["ingestIntervalSec"] | 60;
	uint32_t version = dev["configVersion"] | 0;
	if (_configVersion && version != _configVersion) NX_LOG("konfigurasi diperbarui (versi %u)", (unsigned)version);
	_configVersion = version;
	_pathState = dev["paths"]["state"].as<String>();
	_pathControl = dev["paths"]["control"].as<String>();
	_pathStatus = dev["paths"]["status"].as<String>();
	_configFetchedAt = millis();
	parseOtaOffer(data["ota"]);

	if (!signInWithCustomToken(data["token"].as<String>())) {
		setState(NextreeState::Offline);
		return false;
	}
	NX_LOG("terautentikasi — heartbeat %us, riwayat tiap %us", (unsigned)_heartbeatSec, (unsigned)_ingestIntervalSec);
	return true;
}

void NextreeIoT::handleAuthFailure(int status, const String &body) {
	NX_LOG("autentikasi gagal (HTTP %d): %s", status, body.c_str());
	if (status == 401 && !_credsFixed && ++_authRejects >= AUTH_REJECT_LIMIT) {
		// Secret ditolak berulang (dirotasi / device dihapus) → kembali ke mode pairing.
		_prefs.begin(PREFS_NS, false);
		_prefs.remove("id");
		_prefs.remove("secret");
		_prefs.putString("err", "Kredensial device ditolak. Buat kode pairing baru di Nextree IoT.");
		_prefs.end();
		delay(500);
		ESP.restart();
	}
	setState(status == 403 ? NextreeState::Suspended : NextreeState::Offline);
}

bool NextreeIoT::signInWithCustomToken(const String &customToken) {
	JsonDocument req;
	req["token"] = customToken;
	req["returnSecureToken"] = true;
	String body, resp;
	serializeJson(req, body);
	int status = request("https://identitytoolkit.googleapis.com/v1/accounts:signInWithCustomToken?key=" + _apiKey, "POST", body, resp);
	if (status != 200) {
		NX_LOG("signInWithCustomToken gagal (HTTP %d)", status);
		return false;
	}
	JsonDocument doc;
	deserializeJson(doc, resp);
	_idToken = doc["idToken"].as<String>();
	_refreshToken = doc["refreshToken"].as<String>();
	uint32_t expires = String(doc["expiresIn"] | "3600").toInt();
	_tokenExpiresAt = millis() + (expires > 300 ? expires - 300 : expires) * 1000UL;
	return _idToken.length() > 0;
}

bool NextreeIoT::refreshIdToken() {
	String resp;
	int status = request("https://securetoken.googleapis.com/v1/token?key=" + _apiKey, "POST",
	                     "grant_type=refresh_token&refresh_token=" + _refreshToken, resp, "application/x-www-form-urlencoded");
	if (status != 200) {
		NX_LOG("refresh token gagal (HTTP %d) — autentikasi ulang", status);
		return authenticate();
	}
	JsonDocument doc;
	deserializeJson(doc, resp);
	_idToken = doc["id_token"].as<String>();
	_refreshToken = doc["refresh_token"].as<String>();
	uint32_t expires = String(doc["expires_in"] | "3600").toInt();
	_tokenExpiresAt = millis() + (expires > 300 ? expires - 300 : expires) * 1000UL;
	return true;
}

bool NextreeIoT::ensureToken() {
	if (_idToken.length() && (int32_t)(millis() - _tokenExpiresAt) < 0) return true;
	return refreshIdToken();
}

// ============================================================================ RTDB

String NextreeIoT::rtdbUrl(const String &path, bool silent) {
	return _dbUrl + "/" + path + ".json?auth=" + _idToken + (silent ? "&print=silent" : "");
}

bool NextreeIoT::rtdbPatch(const String &path, const String &json) {
	if (!ensureToken()) return false;
	String resp;
	int status = request(rtdbUrl(path, true), "PATCH", json, resp);
	if (status == 401 && refreshIdToken()) status = request(rtdbUrl(path, true), "PATCH", json, resp);
	if (status != 200 && status != 204) {
		NX_LOG("tulis RTDB %s gagal (HTTP %d) %s", path.c_str(), status, resp.c_str());
		return false;
	}
	return true;
}

void NextreeIoT::sendHeartbeat(bool online) {
	_lastHeartbeat = millis();
	JsonDocument doc;
	doc["online"] = online;
	doc["lastSeen"][".sv"] = "timestamp";
	doc["fw"] = _fw;
	doc["rssi"] = WiFi.RSSI();
	doc["ip"] = WiFi.localIP().toString();
	String json;
	serializeJson(doc, json);
	rtdbPatch(_pathStatus, json);
}

// =================================================================== streaming kontrol

bool NextreeIoT::openStream() {
	closeStream();
	if (_pathControl.isEmpty() || !ensureToken()) return false;
	String host = _dbHost;
	String path = "/" + _pathControl + ".json?auth=" + _idToken;

	for (int redirect = 0; redirect < 2; redirect++) {
		secure(_stream);
		// Core 3.x: Stream::setTimeout dalam milidetik; core 2.x: WiFiClient::setTimeout dalam detik.
		// Salah satuan (10 ms) membuat status line terbaca kosong → "stream: HTTP 0".
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
		_stream.setTimeout(10000);
#else
		_stream.setTimeout(10);
#endif
		if (!_stream.connect(host.c_str(), 443)) {
			char tlsError[96] = {0};
			int code = _stream.lastError(tlsError, sizeof(tlsError));
			// Heap kecil / blok terbesar < ±40 KB = TLS kehabisan RAM (mis. Bluetooth + sketch besar).
			NX_LOG("stream: gagal terhubung ke %s (TLS %d: %s) — heap bebas %u, blok terbesar %u byte, BLE %s",
			       host.c_str(), code, tlsError, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
			       _ble.active() ? "aktif" : "mati");
			return false;
		}
		_stream.print(String("GET ") + path + " HTTP/1.1\r\nHost: " + host +
		              "\r\nAccept: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n");

		// Tunggu balasan secara eksplisit (tidak bergantung pada satuan Stream::setTimeout di tiap versi core).
		uint32_t waitStart = millis();
		while (_stream.connected() && !_stream.available() && millis() - waitStart < 10000) delay(10);
		uint32_t waited = millis() - waitStart;
		bool gotReply = _stream.available() > 0;
		String statusLine = _stream.readStringUntil('\n');
		statusLine.trim();
		int status = statusLine.startsWith("HTTP/") && statusLine.length() >= 12 ? statusLine.substring(9, 12).toInt() : 0;
		if (status == 0) {
			char tlsError[96] = {0};
			int code = _stream.lastError(tlsError, sizeof(tlsError));
			NX_LOG("stream: tidak ada status HTTP — %s setelah %u ms, koneksi %s, balasan \"%s\", TLS %d: %s",
			       gotReply ? "ada data" : "tidak ada data", (unsigned)waited, _stream.connected() ? "terbuka" : "TERPUTUS",
			       statusLine.c_str(), code, tlsError);
		}
		String location;
		_streamChunked = false;
		while (_stream.connected()) {
			String h = _stream.readStringUntil('\n');
			h.trim();
			if (h.isEmpty()) break;
			String lower = h;
			lower.toLowerCase();
			if (lower.startsWith("location:")) location = h.substring(9);
			if (lower.startsWith("transfer-encoding:") && lower.indexOf("chunked") > 0) _streamChunked = true;
		}

		if ((status == 307 || status == 302) && location.length()) {
			// RTDB dapat mengarahkan ke host namespace lain.
			location.trim();
			_stream.stop();
			String rest = location.substring(location.indexOf("://") + 3);
			int s = rest.indexOf('/');
			host = rest.substring(0, s);
			path = rest.substring(s);
			continue;
		}
		if (status != 200) {
			NX_LOG("stream: HTTP %d", status);
			_stream.stop();
			return false;
		}
		_streamOpen = true;
		_chunkRemaining = 0;
		_line = "";
		_event = "";
		_streamLastData = millis();
		NX_LOG("stream kontrol terhubung (/%s) — heap bebas %u byte", _pathControl.c_str(), (unsigned)ESP.getFreeHeap());
		return true;
	}
	return false;
}

void NextreeIoT::closeStream() {
	if (_streamOpen) NX_LOG("stream kontrol ditutup");
	_stream.stop();
	_streamOpen = false;
}

void NextreeIoT::pollStream() {
	if (!_streamOpen) return;
	auto feed = [this](char c) {
		if (c == '\n') {
			if (_line.endsWith("\r")) _line.remove(_line.length() - 1);
			handleStreamLine(_line);
			_line = "";
		} else if (_line.length() < MAX_LINE) {
			_line += c;
		}
	};

	while (_streamOpen && _stream.available()) {
		_streamLastData = millis();
		if (!_streamChunked) {
			feed((char)_stream.read());
			continue;
		}
		if (_chunkRemaining <= 0) {
			String size = _stream.readStringUntil('\n');
			size.trim();
			if (size.isEmpty()) continue;
			_chunkRemaining = strtol(size.c_str(), nullptr, 16);
			if (_chunkRemaining == 0) {
				closeStream();  // server menutup stream
				return;
			}
			continue;
		}
		feed((char)_stream.read());
		if (--_chunkRemaining == 0) _stream.readStringUntil('\n');  // CRLF penutup chunk
	}

	if (_streamOpen && (!_stream.connected() || millis() - _streamLastData > STREAM_IDLE_MS)) closeStream();
}

void NextreeIoT::handleStreamLine(const String &line) {
	if (line.startsWith("event:")) {
		_event = line.substring(6);
		_event.trim();
	} else if (line.startsWith("data:")) {
		String data = line.substring(5);
		data.trim();
		handleStreamEvent(_event, data);
	} else if (line.isEmpty()) {
		_event = "";
	}
}

void NextreeIoT::handleStreamEvent(const String &event, const String &data) {
	if (event == "keep-alive") return;
	if (event == "cancel" || event == "auth_revoked") {
		NX_LOG("stream: %s — sambung ulang", event.c_str());
		closeStream();
		if (event == "auth_revoked") _tokenExpiresAt = millis();  // paksa refresh token
		return;
	}
	if (event != "put" && event != "patch") return;

	JsonDocument doc;
	if (deserializeJson(doc, data)) return;
	String path = doc["path"] | "/";
	JsonVariantConst payload = doc["data"];
	bool snapshot = event == "put" && path == "/";

	if (path == "/") {
		if (!payload.is<JsonObjectConst>()) return;
		// Terapkan semua kontrol dulu, baru satu ack. flush() = HTTPS blocking (ratusan ms): bila dipanggil
		// per key, motor_a sudah jalan sementara motor_b menunggu ack motor_a selesai (Kemudi tidak serempak).
		bool ack = false;
		for (JsonPairConst kv : payload.as<JsonObjectConst>()) {
			if (strcmp(kv.key().c_str(), "_ota") == 0) _otaCheck = true;  // update dikirim / dibatalkan dari Nextree IoT
			else ack |= applyControl(String(kv.key().c_str()), kv.value(), snapshot);
		}
		if (ack) flush();
		return;
	}
	if (path == "/_ota" || path.startsWith("/_ota/")) {
		_otaCheck = true;
		return;
	}
	// "/relay1" (put) atau "/relay1" + objek (patch bertingkat — hanya level pertama yang dipakai).
	String key = path.substring(1);
	int slash = key.indexOf('/');
	if (slash >= 0) return;
	if (applyControl(key, payload, false)) flush();
}

/** Jalankan handler kontrol. Mengembalikan true bila ack menunggu di `_pending` — pemanggil yang flush(). */
bool NextreeIoT::applyControl(const String &key, JsonVariantConst value, bool force) {
	if (key.startsWith("_") || value.isNull()) return false;
	for (auto &h : _handlers) {
		if (h.key != key) continue;
		String incoming, cached;
		serializeJson(value, incoming);
		serializeJson(_controlCache[key], cached);
		if (!force && incoming == cached) return false;
		_controlCache[key].set(value);
		NX_LOG("kontrol %s = %s", key.c_str(), incoming.c_str());
		h.fn(value);
		if (!_autoAck) return false;
		_pending[key].set(value);
		return true;
	}
	// Key dashboard tidak cocok dengan sketch — sebab umum "saklar tidak berpengaruh".
	NX_LOG("kontrol %s diabaikan — tidak ada iot.onControl(\"%s\") di sketch", key.c_str(), key.c_str());
	return false;
}

// ============================================================================= data

void NextreeIoT::write(const char *key, float value) { _pending[key] = value; }
void NextreeIoT::write(const char *key, int value) { _pending[key] = value; }
void NextreeIoT::write(const char *key, bool value) { _pending[key] = value; }
void NextreeIoT::write(const char *key, const char *value) { _pending[key] = value; }

bool NextreeIoT::flush() {
	if (_pending.isNull() || _pending.as<JsonObjectConst>().size() == 0) return true;
	String data;
	serializeJson(_pending, data);
	pushSample(data);

	bool ok = false;
	if (_state == NextreeState::Online) {
		_pending["_ts"][".sv"] = "timestamp";
		String json;
		serializeJson(_pending, json);
		ok = rtdbPatch(_pathState, json);
	}
	_pending.clear();
	return ok;
}

uint64_t NextreeIoT::epochMs() const {
	struct timeval tv;
	gettimeofday(&tv, nullptr);
	if (tv.tv_sec < 1700000000) return 0;  // jam belum sinkron (NTP) → biarkan server memberi waktu
	return (uint64_t)tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}

void NextreeIoT::pushSample(const String &dataJson) {
	uint64_t ts = epochMs();
	String sample;
	sample.reserve(dataJson.length() + 32);
	if (ts) {
		char buf[24];
		snprintf(buf, sizeof(buf), "%llu", (unsigned long long)ts);
		sample = String("{\"ts\":") + buf + ",\"data\":" + dataJson + "}";
	} else {
		sample = "{\"data\":" + dataJson + "}";
	}
	if (_samples.size() >= NEXTREE_MAX_PENDING_SAMPLES) _samples.erase(_samples.begin());
	_samples.push_back(sample);
}

void NextreeIoT::sendIngest() {
	_lastIngest = millis();
	size_t count = min<size_t>(_samples.size(), 500);
	// Satu alokasi untuk seluruh body: menyambung ratusan sampel tanpa reserve() memecah heap tepat
	// sebelum handshake TLS (±40 KB) — gagal alokasi setelah lama offline.
	size_t bytes = 16;
	for (size_t i = 0; i < count; i++) bytes += _samples[i].length() + 1;
	String body;
	if (!body.reserve(bytes)) {
		NX_LOG("memori tidak cukup untuk %u sampel — kirim sebagian", (unsigned)count);
		count = max<size_t>(1, count / 4);
	}
	body += "{\"samples\":[";
	for (size_t i = 0; i < count; i++) {
		if (i) body += ',';
		body += _samples[i];
	}
	body += "]}";
	String auth = deviceAuth();
	String resp;
	int status = request(_apiUrl + "/api/device/ingest", "POST", body, resp, "application/json", auth.c_str());

	if (status == 200) {
		_samples.erase(_samples.begin(), _samples.begin() + count);
		JsonDocument doc;
		if (!deserializeJson(doc, resp)) {
			uint32_t next = doc["data"]["nextIngestSec"] | _ingestIntervalSec;
			if (next) _ingestIntervalSec = next;
		}
		return;
	}
	if (status == 429) {
		JsonDocument doc;
		deserializeJson(doc, resp);
		uint32_t wait = doc["meta"]["details"]["retryAfterSec"] | 10;
		_ingestBackoffUntil = (millis() + wait * 1000UL) | 1;
		return;
	}
	NX_LOG("kirim riwayat gagal (HTTP %d) — %u sampel ditahan", status, (unsigned)_samples.size());
	if (status == 401 || status == 403) {
		handleAuthFailure(status, resp);
		closeStream();
		return;
	}
	_ingestBackoffUntil = (millis() + 30000UL) | 1;
}

// ========================================================================== reset

void NextreeIoT::checkResetButton() {
	if (_resetPin < 0) return;
	if (digitalRead(_resetPin) == LOW) {
		if (!_resetPressedAt) _resetPressedAt = millis() | 1;
		else if (millis() - _resetPressedAt > _resetHoldMs) factoryReset();
	} else {
		_resetPressedAt = 0;
	}
}

void NextreeIoT::factoryReset() {
	NX_LOG("reset pabrik: menghapus WiFi & kredensial");
	_prefs.begin(PREFS_NS, false);
	_prefs.clear();
	_prefs.end();
	delay(300);
	ESP.restart();
}

String NextreeIoT::deviceAuth() const { return "Bearer " + _deviceId + "." + _deviceSecret; }

// ============================================================================== OTA

namespace {
/** Stream tujuan `HTTPClient::writeToStream` (menangani chunked) → tulis ke partisi OTA. */
class OtaSink : public Stream {
public:
	OtaSink(size_t total, const NextreeOtaProgressHandler &progress) : _total(total), _progress(progress) {
		mbedtls_md_init(&_sha);
		_hashing = mbedtls_md_setup(&_sha, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0) == 0 &&
		           mbedtls_md_starts(&_sha) == 0;
	}
	~OtaSink() { mbedtls_md_free(&_sha); }
	size_t written = 0;

	/** SHA-256 (hex kecil) dari byte yang benar-benar ditulis ke flash; kosong bila hash gagal. */
	String sha256Hex() {
		if (!_hashing) return "";
		uint8_t out[32];
		if (mbedtls_md_finish(&_sha, out) != 0) return "";
		_hashing = false;
		char hex[65];
		for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", out[i]);
		return String(hex);
	}

	size_t write(uint8_t b) override { return write(&b, 1); }
	size_t write(const uint8_t *buf, size_t len) override {
		size_t n = Update.write(const_cast<uint8_t *>(buf), len);
		if (_hashing && n) mbedtls_md_update(&_sha, buf, n);
		written += n;
		uint8_t pct = _total ? (uint8_t)(written * 100 / _total) : 0;
		if (pct != _lastPct) {
			_lastPct = pct;
			if (pct % 10 == 0) NX_LOG("OTA: %u%%", pct);
			if (_progress) _progress(written, _total);
		}
		return n;
	}
	int available() override { return 0; }
	int read() override { return -1; }
	int peek() override { return -1; }
	void flush() {}

private:
	size_t _total;
	const NextreeOtaProgressHandler &_progress;
	uint8_t _lastPct = 0;
	mbedtls_md_context_t _sha;
	bool _hashing = false;
};
}  // namespace

void NextreeIoT::parseOtaOffer(JsonVariantConst offer) {
	if (!offer["id"].is<const char *>()) {
		if (_ota.id.length()) NX_LOG("OTA: update %s dibatalkan", _ota.version.c_str());
		_ota = OtaOffer();
		return;
	}
	String id = offer["id"].as<String>();
	if (id != _ota.id) {
		NX_LOG("OTA: firmware %s tersedia", offer["version"] | "?");
		_otaRetryWait = 0;  // tawaran baru → jangan tunggu jeda percobaan sebelumnya
	}
	_ota.id = id;
	_ota.version = offer["version"] | "";
	_ota.md5 = offer["md5"] | "";
	_ota.sha256 = offer["sha256"] | "";
	_ota.sha256.toLowerCase();
	_ota.url = offer["url"] | "";
	_ota.size = offer["size"] | 0;
}

/** Ambil tawaran terbaru dari server. `false` = gagal menghubungi (tawaran lama dipertahankan). */
bool NextreeIoT::fetchOtaOffer() {
	String resp;
	String auth = deviceAuth();
	int status = request(_apiUrl + "/api/device/ota", "GET", "", resp, nullptr, auth.c_str());
	if (status != 200) {
		NX_LOG("OTA: cek update gagal (HTTP %d)", status);
		return false;
	}
	JsonDocument doc;
	if (deserializeJson(doc, resp)) return false;
	parseOtaOffer(doc["data"]);
	return true;
}

bool NextreeIoT::reportOta(const String &firmwareId, const char *status, const String &message) {
	JsonDocument req;
	req["firmwareId"] = firmwareId;
	req["status"] = status;
	if (message.length()) req["message"] = message;
	req["fw"] = _fw;
	String body, resp;
	serializeJson(req, body);
	String auth = deviceAuth();
	int code = request(_apiUrl + "/api/device/ota/status", "POST", body, resp, "application/json", auth.c_str());
	if (code != 200) NX_LOG("OTA: lapor status %s gagal (HTTP %d)", status, code);
	return code == 200;
}

static void clearOtaTries(Preferences &prefs) {
	prefs.begin(PREFS_NS, false);
	prefs.remove("ota_tid");
	prefs.remove("ota_try");
	prefs.end();
}

void NextreeIoT::runOta() {
	// Pastikan update belum dibatalkan / diganti sejak tawaran diterima.
	if (!fetchOtaOffer()) {
		_otaRetryFrom = millis();
		_otaRetryWait = 30000UL;
		return;
	}
	if (_ota.id.isEmpty()) return;
	const OtaOffer offer = _ota;

	if (_otaRequestHandler && !_otaRequestHandler(offer.version.c_str())) {
		_otaRetryFrom = millis();
		_otaRetryWait = OTA_DEFER_MS;
		return;
	}

	// Batasi percobaan (tersimpan di NVS agar crash / mati listrik di tengah unduhan tidak berulang tanpa akhir).
	_prefs.begin(PREFS_NS, false);
	uint8_t tries = _prefs.getString("ota_tid", "") == offer.id ? _prefs.getUChar("ota_try", 0) : 0;
	if (tries < OTA_MAX_TRIES) {
		_prefs.putString("ota_tid", offer.id);
		_prefs.putUChar("ota_try", tries + 1);
	}
	_prefs.end();
	if (tries >= OTA_MAX_TRIES) {
		reportOta(offer.id, "failed", "Gagal mengunduh " + String(OTA_MAX_TRIES) + " kali — periksa koneksi lalu kirim ulang");
		clearOtaTries(_prefs);
		_ota = OtaOffer();
		return;
	}

	NX_LOG("OTA: memasang firmware %s (%u byte), percobaan %u", offer.version.c_str(), (unsigned)offer.size, tries + 1);
	reportOta(offer.id, "downloading", "");
	closeStream();
	setState(NextreeState::Updating);

	String error;
	bool permanent = false;
	if (downloadAndFlash(offer, error, permanent)) {
		_prefs.begin(PREFS_NS, false);
		_prefs.putString("ota_id", offer.id);  // dilaporkan "success" oleh firmware baru setelah online
		_prefs.end();
		clearOtaTries(_prefs);
		reportOta(offer.id, "installed", "");
		if (!_samples.empty()) sendIngest();  // riwayat di RAM hilang saat restart
		NX_LOG("OTA: selesai, restart...");
		delay(500);
		ESP.restart();
	}

	NX_LOG("OTA gagal: %s", error.c_str());
	if (permanent) {
		reportOta(offer.id, "failed", error);
		clearOtaTries(_prefs);
		_ota = OtaOffer();
	} else {
		_otaRetryFrom = millis();
		_otaRetryWait = (30000UL << tries);  // 30 dtk, 1, 2, 4 menit
	}
	_retryDelay = 5000;
	setState(NextreeState::Online);  // stream kontrol dibuka lagi di loop()
}

bool NextreeIoT::downloadAndFlash(const OtaOffer &offer, String &error, bool &permanent) {
	if (offer.size == 0 || offer.url.isEmpty()) {
		error = "tawaran update tidak lengkap";
		permanent = true;
		return false;
	}
	// Image tanpa checksum tidak pernah di-flash (dulu MD5 dilewati diam-diam bila kosong).
	const bool hasSha = offer.sha256.length() == 64;
	const bool hasMd5 = offer.md5.length() == 32;
	if (!hasSha && !hasMd5) {
		error = "tawaran update tanpa checksum — ditolak";
		permanent = true;
		return false;
	}
	WiFiClientSecure client;
	secure(client);
	HTTPClient http;
	http.setTimeout(20000);
	http.setReuse(false);
	if (!http.begin(client, _apiUrl + offer.url)) {
		error = "URL unduhan tidak valid";
		permanent = true;
		return false;
	}
	String auth = deviceAuth();
	http.addHeader("Authorization", auth);
	int code = http.GET();
	if (code != 200) {
		error = "unduhan gagal (HTTP " + String(code) + ")";
		permanent = code == 404;
		http.end();
		return false;
	}
	int length = http.getSize();
	if (length > 0 && (size_t)length != offer.size) {
		error = "ukuran file tidak cocok (" + String(length) + " / " + String((unsigned)offer.size) + " byte)";
		http.end();
		return false;
	}
	if (!Update.begin(offer.size, U_FLASH)) {
		error = String("partisi OTA tidak cukup / tidak ada (") + Update.errorString() + ") — gunakan skema partisi dengan OTA";
		permanent = true;
		http.end();
		return false;
	}
	if (hasMd5) Update.setMD5(offer.md5.c_str());

	OtaSink sink(offer.size, _otaProgressHandler);
	int result = http.writeToStream(&sink);
	http.end();
	if (result < 0 || sink.written != offer.size) {
		Update.abort();
		error = "unduhan terputus (" + String((unsigned)sink.written) + " / " + String((unsigned)offer.size) + " byte)";
		return false;
	}
	if (hasSha) {
		String actual = sink.sha256Hex();
		if (actual != offer.sha256) {
			Update.abort();  // partisi baru tidak diaktifkan
			error = actual.isEmpty() ? "gagal menghitung SHA-256" : "SHA-256 firmware tidak cocok — update ditolak";
			permanent = !actual.isEmpty();
			return false;
		}
	}
	if (!Update.end()) {
		error = String("verifikasi firmware gagal: ") + Update.errorString();
		permanent = true;
		return false;
	}
	return true;
}

/** Setelah restart OTA: tandai image valid (bila rollback aktif) lalu lapor "success" ke server. */
void NextreeIoT::confirmOtaBoot() {
	esp_ota_mark_app_valid_cancel_rollback();
	_prefs.begin(PREFS_NS, true);
	String id = _prefs.getString("ota_id", "");
	_prefs.end();
	if (id.isEmpty()) {
		_otaConfirmed = true;
		return;
	}
	if (!reportOta(id, "success", "")) {
		_otaConfirmFrom = millis();
		_otaConfirmWait = 60000UL;
		return;
	}
	NX_LOG("OTA: firmware %s berjalan", _fw.c_str());
	_prefs.begin(PREFS_NS, false);
	_prefs.remove("ota_id");
	_prefs.end();
	_otaConfirmed = true;
}

// ================================================================ setup Bluetooth
//
// Protokol: satu objek JSON per baris (lihat README "Setup lewat Bluetooth").
//   app → {"op":"hello"}                               ← info device + nonce sesi
//   app → {"op":"auth","proof":"<hex>"}                ← wajib bila device sudah dipasangkan
//   app → {"op":"scan"}                                ← daftar WiFi di sekitar
//   app → {"op":"save","ssid":"..","pass":"..","code":"XXXX-XXXX"}
//         ← {"op":"save","stage":"wifi"|"pairing"} … {"op":"save","ok":true,"stage":"done"} lalu restart
//         ← {"op":"save","ok":false,"stage":"wifi"|"pairing","error":".."} (WiFi lama tetap dipakai)

namespace {
String toHex(const uint8_t *data, size_t len) {
	static const char *digits = "0123456789abcdef";
	String out;
	out.reserve(len * 2);
	for (size_t i = 0; i < len; i++) {
		out += digits[data[i] >> 4];
		out += digits[data[i] & 15];
	}
	return out;
}

String sha256Hex(const String &value) {
	uint8_t out[32];
	mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const unsigned char *)value.c_str(), value.length(), out);
	return toHex(out, sizeof(out));
}

// HMAC-SHA256 (RFC 2104) di atas `mbedtls_md` saja: `mbedtls_md_hmac` tidak tersedia di semua
// versi core (mis. Arduino-ESP32 3.x dengan mbedTLS 3 "MD light").
String hmacSha256Hex(const String &key, const String &message) {
	const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
	const size_t BLOCK = 64;
	uint8_t k[BLOCK] = {0};
	if (key.length() > BLOCK) mbedtls_md(sha, (const unsigned char *)key.c_str(), key.length(), k);
	else memcpy(k, key.c_str(), key.length());

	std::vector<uint8_t> buf(BLOCK + (message.length() > 32 ? message.length() : 32));
	uint8_t inner[32], out[32];
	for (size_t i = 0; i < BLOCK; i++) buf[i] = k[i] ^ 0x36;
	memcpy(buf.data() + BLOCK, message.c_str(), message.length());
	mbedtls_md(sha, buf.data(), BLOCK + message.length(), inner);
	for (size_t i = 0; i < BLOCK; i++) buf[i] = k[i] ^ 0x5c;
	memcpy(buf.data() + BLOCK, inner, sizeof(inner));
	mbedtls_md(sha, buf.data(), BLOCK + sizeof(inner), out);
	return toHex(out, sizeof(out));
}

bool safeEquals(const String &a, const String &b) {
	if (a.length() != b.length()) return false;
	uint8_t diff = 0;
	for (size_t i = 0; i < a.length(); i++) diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
	return diff == 0;
}

String randomHex(size_t bytes) {
	uint8_t buf[32];
	if (bytes > sizeof(buf)) bytes = sizeof(buf);
	esp_fill_random(buf, bytes);
	return toHex(buf, bytes);
}
}  // namespace

void NextreeIoT::bleStart() {
	if (!_bleEnabled || !NEXTREE_HAS_BLE || _ble.active()) return;
	static uint32_t retryAt = 0;  // jeda setelah gagal agar loop() tidak mencoba init tiap iterasi
	if (retryAt && (int32_t)(millis() - retryAt) < 0) return;
	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	if (_ble.begin(setupName(), mac, !_deviceSecret.isEmpty())) {
		retryAt = 0;
		NX_LOG("Bluetooth aktif: \"%s\" — atur WiFi & pairing dari aplikasi Nextree IoT", setupName().c_str());
	} else {
		retryAt = (millis() + 30000UL) | 1;
		NX_LOG("Bluetooth gagal dinyalakan (heap bebas %u byte) — dicoba lagi 30 detik", (unsigned)ESP.getFreeHeap());
	}
}

void NextreeIoT::bleStop(const char *reason) {
	if (!_ble.active()) return;
	uint32_t before = ESP.getFreeHeap();
	_ble.end();
	NX_LOG("Bluetooth dimatikan (%s) — heap bebas %u → %u byte", reason, (unsigned)before, (unsigned)ESP.getFreeHeap());
}

void NextreeIoT::bleUpdate(uint32_t now) {
	if (!_bleEnabled || !NEXTREE_HAS_BLE) return;
	static bool bootWindowOver = false;  // sekali lewat, tidak kembali saat millis() melimpah (±49 hari)
	if (!bootWindowOver && now >= BLE_BOOT_WINDOW_MS) bootWindowOver = true;

	const bool offlineLong = _notOnlineSince && now - _notOnlineSince > BLE_OFFLINE_MS &&
	                         _state != NextreeState::Updating;  // OTA butuh seluruh RAM
	if (_bleAlwaysOn || !bootWindowOver || offlineLong) {
		bleStart();  // no-op bila sudah menyala
		return;
	}
	// Jangan putuskan aplikasi yang sedang mengatur device; dicek lagi setelah terputus.
	if (_ble.active() && !_ble.connected() && !_bleBusy)
		bleStop(_state == NextreeState::Online ? "device online" : "offline < 2 menit");
}

void NextreeIoT::bleService() {
	if (!_ble.active() || _bleBusy) return;
	uint32_t gen = _ble.generation();
	if (gen != _bleGen) {
		// Koneksi baru / terputus → sesi baru.
		_bleGen = gen;
		_bleAuthed = false;
		_bleAuthFails = 0;
		_bleNonce = randomHex(16);
	}
	String line;
	while (_ble.readLine(line)) {
		_bleBusy = true;
		bleHandle(line);
		_bleBusy = false;
	}
}

void NextreeIoT::bleSend(JsonDocument &doc) {
	String line;
	serializeJson(doc, line);
	_ble.sendLine(line);
}

void NextreeIoT::bleError(const char *op, const char *code, const String &message) {
	JsonDocument doc;
	doc["op"] = op;
	doc["ok"] = false;
	doc["code"] = code;
	doc["error"] = message;
	bleSend(doc);
}

void NextreeIoT::bleHandle(const String &line) {
	JsonDocument cmd;
	if (deserializeJson(cmd, line) || !cmd["op"].is<const char *>()) {
		bleError("error", "invalid", "Perintah tidak valid");
		return;
	}
	String op = cmd["op"].as<String>();
	if (op == "hello") return bleHello();
	if (op == "auth") return bleAuth(cmd["proof"] | "");
	// Device yang sudah dipasangkan hanya bisa diubah pemiliknya.
	if (!_deviceSecret.isEmpty() && !_bleAuthed) {
		bleError(op.c_str(), "auth", "Device ini sudah terpasang — masuk sebagai pemiliknya di aplikasi Nextree IoT.");
		return;
	}
	if (op == "scan") return bleScan();
	if (op == "save") return bleSave(cmd.as<JsonObjectConst>());
	bleError(op.c_str(), "unknown", "Perintah tidak dikenal");
}

void NextreeIoT::bleHello() {
	_prefs.begin(PREFS_NS, true);
	String lastError = _prefs.getString("err", "");
	bool hasCode = _prefs.getString("code", "").length() > 0;
	_prefs.end();

	JsonDocument doc;
	doc["op"] = "hello";
	doc["v"] = 1;
	doc["name"] = setupName();
	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	char macStr[18];
	snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	doc["mac"] = macStr;
	doc["chip"] = ESP.getChipModel();
	doc["fw"] = _fw;
	doc["lib"] = NEXTREE_IOT_VERSION;
	doc["paired"] = !_deviceSecret.isEmpty();
	if (!_deviceSecret.isEmpty()) doc["deviceId"] = _deviceId;
	doc["auth"] = !_deviceSecret.isEmpty() && !_bleAuthed;  // perlu bukti pemilik
	doc["nonce"] = _bleNonce;
	doc["ssid"] = _wifiSsid;
	doc["wifi"] = WiFi.status() == WL_CONNECTED;
	if (WiFi.status() == WL_CONNECTED) doc["rssi"] = WiFi.RSSI();
	doc["state"] = nextreeStateName(_state);
	doc["pendingCode"] = hasCode;
	if (lastError.length()) doc["err"] = lastError;
	doc["wifiFixed"] = _wifiFixed;
	doc["credsFixed"] = _credsFixed;
	bleSend(doc);
}

void NextreeIoT::bleAuth(const String &proof) {
	if (_deviceSecret.isEmpty() || _bleAuthed) {
		JsonDocument doc;
		doc["op"] = "auth";
		doc["ok"] = true;
		bleSend(doc);
		return;
	}
	if (_bleAuthFails >= 5) {
		bleError("auth", "locked", "Terlalu banyak percobaan. Putuskan lalu sambungkan ulang Bluetooth.");
		return;
	}
	String expected = hmacSha256Hex(sha256Hex(_deviceSecret), "nextree-ble:" + _deviceId + ":" + _bleNonce);
	String given = proof;
	given.toLowerCase();
	if (!safeEquals(expected, given)) {
		_bleAuthFails++;
		bleError("auth", "auth", "Bukti pemilik tidak cocok. Pastikan device ini milik akun Anda.");
		return;
	}
	_bleAuthed = true;
	NX_LOG("Bluetooth: pemilik terverifikasi");
	JsonDocument doc;
	doc["op"] = "auth";
	doc["ok"] = true;
	bleSend(doc);
}

void NextreeIoT::bleScan() {
	wifi_mode_t mode = WiFi.getMode();
	if (mode == WIFI_OFF) WiFi.mode(WIFI_STA);
	else if (mode == WIFI_AP) WiFi.mode(WIFI_AP_STA);
	int found = WiFi.scanNetworks();
	JsonDocument doc;
	doc["op"] = "scan";
	doc["ok"] = found >= 0;
	JsonArray list = doc["networks"].to<JsonArray>();
	std::vector<String> seen;
	for (int i = 0; i < found && list.size() < 20; i++) {
		String ssid = WiFi.SSID(i);
		if (ssid.isEmpty()) continue;
		bool dup = false;
		for (auto &s : seen) dup = dup || s == ssid;
		if (dup) continue;
		seen.push_back(ssid);
		JsonObject n = list.add<JsonObject>();
		n["ssid"] = ssid;
		n["rssi"] = WiFi.RSSI(i);
		n["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
	}
	WiFi.scanDelete();
	bleSend(doc);
}

void NextreeIoT::bleSave(JsonObjectConst cmd) {
	auto fail = [&](const char *stage, const String &message) {
		JsonDocument doc;
		doc["op"] = "save";
		doc["ok"] = false;
		doc["stage"] = stage;
		doc["error"] = message;
		bleSend(doc);
	};
	auto progress = [&](const char *stage) {
		JsonDocument doc;
		doc["op"] = "save";
		doc["stage"] = stage;
		bleSend(doc);
	};

	String ssid = cmd["ssid"] | "";
	const bool changeWifi = ssid.length() > 0;
	const bool hasPass = cmd["pass"].is<const char *>();
	String pass = hasPass ? cmd["pass"].as<String>() : String();
	String code = cmd["code"] | "";
	code.toUpperCase();
	code.replace("-", "");
	code.replace(" ", "");

	if (changeWifi && _wifiFixed) return fail("input", "WiFi diatur di sketch (setWiFi) — tidak bisa diubah lewat Bluetooth.");
	if (code.length() && _credsFixed)
		return fail("input", "Kredensial diatur di sketch (setCredentials) — kode pairing tidak dipakai.");
	if (code.length() && code.length() != 8) return fail("input", "Kode pairing harus 8 karakter (XXXX-XXXX).");
	if (!changeWifi && code.isEmpty()) return fail("input", "Tidak ada yang diubah.");
	if (_deviceSecret.isEmpty() && code.isEmpty() && !_credsFixed)
		return fail("input", "Device belum dipasangkan — sertakan kode pairing.");
	if (ssid.length() > 32 || pass.length() > 64) return fail("input", "Nama atau password WiFi terlalu panjang.");

	if (!changeWifi) {
		ssid = _wifiSsid;
		pass = _wifiPass;
	} else if (!hasPass) {
		if (ssid != _wifiSsid) return fail("input", "Masukkan password WiFi \"" + ssid + "\".");
		pass = _wifiPass;  // jaringan sama → pakai password tersimpan
	}
	if (ssid.isEmpty()) return fail("input", "Atur WiFi terlebih dahulu.");

	// 1. Uji WiFi — disimpan hanya bila berhasil, sehingga device tidak kehilangan WiFi yang masih benar.
	const bool sameNetwork = WiFi.status() == WL_CONNECTED && WiFi.SSID() == ssid && pass == _wifiPass;
	if (!sameNetwork) {
		progress("wifi");
		closeStream();
		String error;
		if (!tryWiFi(ssid, pass, 25000, error)) {
			if (_wifiSsid.length()) WiFi.begin(_wifiSsid.c_str(), _wifiPass.c_str());  // kembali ke WiFi lama
			return fail("wifi", error);
		}
	}
	if (!_wifiFixed) {
		_prefs.begin(PREFS_NS, false);
		_prefs.putString("ssid", ssid);
		_prefs.putString("pass", pass);
		_prefs.remove("err");
		_prefs.end();
		_wifiSsid = ssid;
		_wifiPass = pass;
	}

	// 2. Pairing langsung (kode baru dari aplikasi) — hasilnya dilaporkan, bukan ditebak setelah restart.
	if (code.length()) {
		progress("pairing");
		String error;
		if (pairRequest(code, error) != 200) return fail("pairing", error + " WiFi sudah tersimpan.");
	}

	JsonDocument doc;
	doc["op"] = "save";
	doc["ok"] = true;
	doc["stage"] = "done";
	if (_deviceId.length()) doc["deviceId"] = _deviceId;
	bleSend(doc);
	NX_LOG("Bluetooth: pengaturan tersimpan, restart");
	delay(1500);
	ESP.restart();
}
