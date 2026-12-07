# NextreeIoT — library ESP32 untuk Nextree IoT Cloud

Hubungkan ESP32 ke [Nextree IoT Cloud](https://iot.nextree.id): pairing lewat portal WiFi, data sensor realtime ke dashboard, kontrol relay dari web/aplikasi, dan riwayat data sesuai paket.

- **Satu dependensi:** [ArduinoJson](https://arduinojson.org) v7. Firebase diakses langsung via REST + streaming (tanpa library Firebase).
- **Pairing tanpa ngoding kredensial:** device membuka WiFi `Nextree-XXXX`; isi WiFi rumah + kode pairing dari aplikasi Nextree IoT.
- **Kontrol realtime:** perintah relay diterima lewat stream (< 1 dtk), status terakhir diterapkan saat boot, lalu dikonfirmasi otomatis ke dashboard.
- **Riwayat dengan store & forward:** sampel ditahan saat offline (default 120) dan dikirim per interval paket.
- **Update OTA:** unggah `.bin` di Nextree IoT → device mengunduh, memverifikasi MD5, memasang, restart, lalu melapor.
- **Reset pabrik:** tahan tombol BOOT 5 detik.

## Mulai cepat

1. Di [Nextree IoT](https://iot.nextree.id): buat project → **Tambah device** → pilih template.
2. Instal library ini lewat **Library Manager** (cari "NextreeIoT"; ArduinoJson ikut terpasang) dan board **esp32** lewat Boards Manager.
3. Di halaman device → **Firmware**, unduh sketch yang sudah disesuaikan dengan rangkaian device (atau buka contoh **QuickStart** untuk mencoba), lalu upload.
4. Sambungkan HP ke WiFi `Nextree-XXXX` → portal terbuka → isi WiFi + **kode pairing** dari halaman device.
5. Status device berubah **Online**; data tampil di dashboard bawaan template.

```cpp
#include <NextreeIoT.h>

NextreeIoT iot;
NextreeTimer sendTimer(5000);

void setup() {
  pinMode(2, OUTPUT);
  iot.onControl("relay1", [](JsonVariantConst v) { digitalWrite(2, v.as<bool>()); });
  iot.begin();                       // portal / WiFi / pairing / autentikasi
}

void loop() {
  iot.loop();                        // stream kontrol, heartbeat, token, kirim riwayat
  if (sendTimer.ready()) {
    iot.write("temp", 27.5);
    iot.write("hum", 61);
    iot.flush();                     // 1 update realtime + 1 sampel riwayat
  }
}
```

Key di `write()` / `onControl()` harus sama dengan **key datastream** di Nextree IoT (huruf/angka/underscore, mis. `temp`, `relay1`, `power_kw`). Key yang tidak terdaftar tetap tampil live tetapi tidak disimpan di riwayat.

## Contoh

| Contoh | Isi |
|---|---|
| `QuickStart` | Tanpa sensor (suhu internal chip) + 1 relay — cocok dengan template *Demo* |
| `ManualCredentials` | WiFi & kredensial ditanam di `secrets.h` (dari *Kredensial Manual*), tanpa portal |
| `Relay4Channel` | 4 relay (aktif LOW), status dipulihkan setelah listrik padam |
| `DHT22Pump` | DHT22 + kelembapan tanah + pompa dengan failsafe lokal (butuh *DHT sensor library*) |
| `PowerMonitorPZEM` | PZEM-004T v3: V/A/W/kWh/Hz/PF + proteksi daya (butuh *PZEM-004T-v30*) |

## API

| Fungsi | Keterangan |
|---|---|
| `setWiFi(ssid, pass)` | WiFi tetap (tanpa ini: dari portal, disimpan di NVS) |
| `setCredentials(id, secret)` | Kredensial manual (tanpa ini: pairing lewat portal) |
| `onControl(key, fn)` | Handler perintah kontrol; `fn(JsonVariantConst)` — `v.as<bool>()`, `v.as<int>()`, `v.as<float>()`, `v.as<const char*>()` |
| `write(key, value)` + `flush()` | Kirim nilai (float/int/bool/teks) |
| `onStateChange(fn)` | `Provisioning`, `ConnectingWiFi`, `Pairing`, `Authenticating`, `Online`, `Offline`, `Suspended` |
| `setAutoAck(bool)` | Konfirmasi nilai kontrol ke dashboard setelah handler (default `true`) |
| `setResetButton(pin, ms)` | Tombol reset pabrik (default GPIO0, 5000 ms; `-1` = nonaktif) |
| `setFirmwareVersion(v)` | Ditampilkan di Nextree IoT; samakan dengan versi yang diisi saat unggah OTA |
| `setOta(bool)` | Terima update OTA dari Nextree IoT (default `true`) |
| `onOtaRequest(fn)` | `fn(const char* version) → bool`; `false` = tunda (ditanya lagi 1 menit kemudian) |
| `onOtaProgress(fn)` | `fn(size_t written, size_t total)` selama unduhan |
| `checkOta()` | Paksa cek update sekarang (normalnya otomatis) |
| `setRootCA(pem)` | Verifikasi sertifikat TLS (lihat Keamanan) |
| `setApiUrl(url)` | Default `https://api.nextree.id` (atau `#define NEXTREE_API_URL`) |
| `factoryReset()` | Hapus WiFi & kredensial, restart ke mode pairing |

Interval riwayat mengikuti paket (Free 60 dtk → Ultimate 5 dtk) dan diatur otomatis dari server. `flush()` boleh lebih sering — data live tetap realtime, riwayat dikumpulkan lalu dikirim per interval.

## Update OTA

1. Upload pertama tetap lewat USB (firmware dengan NextreeIoT ≥ 0.2.0).
2. Naikkan versi di sketch: `iot.setFirmwareVersion("1.1.0");`, lalu compile:
   - **Arduino IDE:** *Sketch → Export Compiled Binary* → pakai `<sketch>.ino.bin` (bukan `.merged.bin` / `.bootloader.bin`).
   - **PlatformIO:** `.pio/build/<env>/firmware.bin`.
3. Di Nextree IoT: **Device → Firmware → Update OTA**, unggah `.bin` + versi, *Kirim ke device*.
4. Device menerima perintah lewat stream (atau saat login berikutnya), status di Nextree IoT: *Menunggu → Mengunduh → Terpasang → Berhasil*.

```cpp
iot.onOtaRequest([](const char *version) {
  return !pumpRunning;               // tunda selama pompa menyala
});
iot.onOtaProgress([](size_t done, size_t total) {
  Serial.printf("OTA %u%%
", (unsigned)(done * 100 / total));
});
```

Catatan:

- Skema partisi harus punya 2 slot app (default Arduino/PlatformIO sudah). *Huge APP (no OTA)* akan gagal dengan pesan di Nextree IoT.
- File diverifikasi MD5 sebelum dipasang; header `.bin` dicek server (harus image aplikasi untuk chip yang sama dengan device).
- Unduhan terputus dicoba ulang (maks. 5 kali, termasuk bila device restart di tengah unduhan) lalu dilaporkan gagal.
- Firmware baru **harus memakai NextreeIoT** agar bisa melapor "berhasil" dan menerima update berikutnya. Bila firmware baru tidak pernah online, status tetap *Terpasang* — perbaiki lewat USB.
- Selama update (`Updating`), `loop()` tertahan ±10–60 detik; pastikan aktuator aman (gunakan `onOtaRequest` / `onStateChange`).

## Perilaku

- **Boot:** belum ada WiFi / kredensial → portal. WiFi gagal 20 dtk → portal lagi (kecuali `setWiFi`).
- **Kredensial ditolak** (secret dirotasi / device dihapus) → kembali ke portal pairing dengan pesan.
- **Device dinonaktifkan / langganan habis** → status `Suspended`, mencoba ulang berkala (maks. 5 menit).
- **Offline** → sampel ditahan (`NEXTREE_MAX_PENDING_SAMPLES`, default 120), dikirim saat online.
- **Jam device** disinkronkan via NTP; sebelum sinkron, server memberi cap waktu.

## Keamanan

Secara default koneksi TLS **tidak memverifikasi sertifikat** (`setInsecure`) agar langsung jalan. Untuk produksi, berikan root CA dengan `iot.setRootCA(pem)` yang mencakup penerbit `api.nextree.id` (Cloudflare), `*.firebasedatabase.app` / `*.firebaseio.com`, `identitytoolkit.googleapis.com`, dan `securetoken.googleapis.com` (Google Trust Services). Kredensial device disimpan di NVS — lindungi akses fisik bila perlu (flash encryption ESP32).

## Kompatibilitas

Diuji kompilasi pada Arduino-ESP32 2.0.17 (PlatformIO, ESP32-S3). Ditujukan juga untuk core 3.x/4.x (API `WiFiClientSecure`, `HTTPClient`, `WebServer`, `DNSServer`, `Preferences`).
