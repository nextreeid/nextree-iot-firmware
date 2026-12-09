# NextreeIoT — library ESP32 untuk Nextree IoT Cloud

Hubungkan ESP32 ke [Nextree IoT Cloud](https://iot.nextree.id): setup WiFi & pairing lewat aplikasi mobile (Bluetooth), data sensor realtime ke dashboard, kontrol relay dari web/aplikasi, dan riwayat data sesuai paket.

- **Dependensi ringan:** [ArduinoJson](https://arduinojson.org) v7 dan [NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino) 2.x (ikut terpasang dari Library Manager). Firebase diakses langsung via REST + streaming (tanpa library Firebase).
- **Setup lewat aplikasi (Bluetooth):** buka aplikasi Nextree IoT → pilih device → pindai → isi WiFi; kode pairing dibuat otomatis. WiFi diuji dulu sebelum disimpan, jadi salah password tidak menghapus WiFi lama.
- **Tanpa Bluetooth** (ESP32-S2 / `setBle(false)`): tanam WiFi & kredensial di sketch (`setWiFi` + `setCredentials`, contoh `ManualCredentials`).
- **Kontrol realtime:** perintah relay diterima lewat stream (< 1 dtk), status terakhir diterapkan saat boot, lalu dikonfirmasi otomatis ke dashboard.
- **Riwayat dengan store & forward:** sampel ditahan saat offline (default 120) dan dikirim per interval paket.
- **Update OTA:** unggah `.bin` di Nextree IoT → device mengunduh, memverifikasi MD5, memasang, restart, lalu melapor.
- **Reset pabrik:** tahan tombol BOOT 5 detik.

## Mulai cepat

1. Di [Nextree IoT](https://iot.nextree.id): buat project → **Tambah device** → pilih template.
2. Instal library ini lewat **Library Manager** (cari "NextreeIoT"; ArduinoJson & NimBLE-Arduino ikut terpasang) dan board **esp32** lewat Boards Manager.
3. Di halaman device → **Firmware**, unduh sketch yang sudah disesuaikan dengan rangkaian device (atau buka contoh **QuickStart** untuk mencoba), lalu upload.
4. Buka aplikasi **Nextree IoT** di HP → login → pilih device → **Atur lewat Bluetooth** → pilih `Nextree-XXXX` → isi WiFi → **Simpan**.
5. Status device berubah **Online**; data tampil di dashboard bawaan template.

```cpp
#include <NextreeIoT.h>

NextreeIoT iot;
NextreeTimer sendTimer(5000);

void setup() {
  pinMode(2, OUTPUT);
  iot.onControl("relay1", [](JsonVariantConst v) { digitalWrite(2, v.as<bool>()); });
  iot.begin();                       // setup Bluetooth / WiFi / pairing / autentikasi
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
| `ManualCredentials` | WiFi & kredensial ditanam di `secrets.h` (dari *Kredensial Manual*), tanpa Bluetooth |
| `Relay4Channel` | 4 relay (aktif LOW), status dipulihkan setelah listrik padam |
| `Relay4ChannelAM2301` | 4 relay + sensor suhu & kelembapan AM2301A/DHT21 (key `relay1..4`, `dht1_temp`, `dht1_hum`; butuh *DHT sensor library*) |
| `Relay4ChannelDHT22` | Modul relay 4 channel + DHT22, sama dengan sketch dari generator (key `relay1_1..4`, `dht1_temp`, `dht1_hum`; butuh *DHT sensor library*) |
| `RobotCar` | Mobil 2 roda (L298N) + relay lampu untuk template *Robot Car* / widget Kemudi; motor berhenti saat offline & setelah batas waktu jalan |
| `DHT22Pump` | DHT22 + kelembapan tanah + pompa dengan failsafe lokal (butuh *DHT sensor library*) |
| `PowerMonitorPZEM` | PZEM-004T v3: V/A/W/kWh/Hz/PF + proteksi daya (butuh *PZEM-004T-v30*) |

## API

| Fungsi | Keterangan |
|---|---|
| `setWiFi(ssid, pass)` | WiFi tetap (tanpa ini: diatur lewat aplikasi, disimpan di NVS) |
| `setCredentials(id, secret)` | Kredensial manual (tanpa ini: pairing lewat aplikasi) |
| `onControl(key, fn)` | Handler perintah kontrol; `fn(JsonVariantConst)` — `v.as<bool>()`, `v.as<int>()`, `v.as<float>()`, `v.as<const char*>()` |
| `write(key, value)` + `flush()` | Kirim nilai (float/int/bool/teks) |
| `onStateChange(fn)` | `Provisioning`, `ConnectingWiFi`, `Pairing`, `Authenticating`, `Online`, `Offline`, `Suspended` |
| `setAutoAck(bool)` | Konfirmasi nilai kontrol ke dashboard setelah handler (default `true`) |
| `setResetButton(pin, ms)` | Tombol reset pabrik (default GPIO0, 5000 ms; `-1` = nonaktif) |
| `setFirmwareVersion(v)` | Ditampilkan di Nextree IoT; samakan dengan versi yang diisi saat unggah OTA |
| `setOta(bool)` | Terima update OTA dari Nextree IoT (default `true`) |
| `setBle(bool)` | Setup lewat aplikasi (Bluetooth), default `true`; `false` menghemat ±40 KB RAM |
| `setBleAlwaysOn(bool)` | Default `false`: Bluetooth hanya menyala saat dibutuhkan (lihat *Setup lewat Bluetooth*); `true` = selalu menyala (perilaku ≤ 0.4) |
| `onOtaRequest(fn)` | `fn(const char* version) → bool`; `false` = tunda (ditanya lagi 1 menit kemudian) |
| `onOtaProgress(fn)` | `fn(size_t written, size_t total)` selama unduhan |
| `checkOta()` | Paksa cek update sekarang (normalnya otomatis) |
| `setRootCA(pem)` | Root CA khusus untuk verifikasi TLS (default: bundle CA publik bawaan — lihat Keamanan) |
| `setInsecureTls()` | **Hanya pengembangan**: matikan verifikasi sertifikat TLS |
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

## Setup lewat Bluetooth

Device mengiklankan diri sebagai `Nextree-XXXX` (BLE, layanan `6e5a0001-8f3c-4a7b-9d2e-4e5854524545`) **hanya saat dibutuhkan** (sejak 0.5.0), agar RAM dan radio dipakai WiFi:

| Kondisi | Bluetooth |
|---|---|
| Belum ada WiFi / belum dipasangkan (menunggu setup) | menyala |
| 3 menit pertama setelah device menyala | menyala |
| Tidak online lebih dari 2 menit (WiFi/router putus, server tak terjangkau) | menyala |
| Online, di luar 3 menit pertama | **mati** (`NimBLEDevice::deinit`, RAM dikembalikan) |
| Aplikasi sedang tersambung | tidak dimatikan sampai aplikasi terputus |
| Update OTA berjalan | tidak dinyalakan |

**Ganti WiFi saat device masih online:** cabut-colok (atau tekan EN/RESET) device, lalu dalam 3 menit buka aplikasi → *Atur lewat Bluetooth*. Router diganti/dimatikan → Bluetooth menyala sendiri setelah 2 menit. `iot.setBleAlwaysOn(true)` mengembalikan perilaku lama (selalu menyala). Log Serial: `Bluetooth aktif …` / `Bluetooth dimatikan (device online) — heap bebas A → B byte`.

- **Belum dipasangkan:** siapa pun yang dekat bisa mengatur, kode pairing wajib.
- **Sudah dipasangkan:** hanya pemilik. Aplikasi meminta bukti ke server (`POST /api/iot/devices/:id/ble-proof`) = HMAC-SHA256 dengan kunci SHA-256 secret device atas nonce acak per koneksi; device memverifikasinya sendiri. Salah 5× → sambung ulang.
- **Simpan:** WiFi baru diuji dulu (≤ 25 dtk). Gagal → WiFi lama tetap dipakai dan aplikasi menampilkan alasannya (password salah / jaringan tidak ditemukan). Kode pairing dipakai langsung, hasilnya dilaporkan, lalu device restart.

Protokol (GATT, satu objek JSON per baris, karakteristik RX `…0002` write, TX `…0003` notify): `hello` → info + `nonce`; `auth {proof}`; `scan` → daftar WiFi; `save {ssid, pass?, code?}` → tahap `wifi` / `pairing` / `done`. `pass` boleh dihilangkan bila SSID sama dengan yang tersimpan.

Catatan:

- **Ukuran firmware:** dengan Bluetooth, firmware memakai ±1,27 MB (core 2.x) hingga ±1,4 MB (core 3.x/4.x). Partisi default board 4 MB hanya 1,25 MB per slot, sehingga muncul error *"text section exceeds available space"*. Pilih *Tools → Partition Scheme → Minimal SPIFFS (1.9MB APP with OTA)* (PlatformIO: `board_build.partitions = min_spiffs.csv`). Berlaku untuk ESP32 klasik, S3, dan C3 dengan flash 4 MB.
- **ESP32-S2** tidak punya Bluetooth: gunakan kredensial manual (`setWiFi` + `setCredentials`, contoh `ManualCredentials`). PlatformIO: tambahkan `lib_ignore = NimBLE-Arduino`.
- Mematikan Bluetooth: `iot.setBle(false)` (runtime) atau build flag `-DNEXTREE_NO_BLE` + `lib_ignore = NimBLE-Arduino` (tanpa biaya flash).
- Jangan memanggil `WiFi.setSleep(false)`: WiFi + Bluetooth bersamaan membutuhkan modem sleep.

## Perilaku

- **Boot:** belum ada WiFi / kode pairing → menunggu setup lewat aplikasi (Bluetooth). WiFi tersimpan tapi gagal → `loop()` terus mencoba (router mungkin belum menyala setelah listrik padam); WiFi baru bisa diatur lewat aplikasi (Bluetooth tetap menyala selama belum online). WiFi tersimpan tidak pernah dihapus karena gagal terhubung.
- **Pairing tertunda** (WiFi/server belum siap saat menyala) → dicoba ulang di `loop()`; kode tetap tersimpan. Kode salah/kedaluwarsa → kembali menunggu setup lewat aplikasi, dengan pesan.
- **Kredensial ditolak** (secret dirotasi / device dihapus) 3× berturut-turut → kembali ke mode pairing dengan pesan (sekali gagal karena gangguan server tidak menghapus kredensial).
- **Device dinonaktifkan / langganan habis** → status `Suspended`, mencoba ulang berkala (maks. 5 menit).
- **Offline** → sampel ditahan (`NEXTREE_MAX_PENDING_SAMPLES`, default 120), dikirim saat online.
- **Jam device** disinkronkan via NTP; sebelum sinkron, server memberi cap waktu.

## Troubleshooting: saklar di dashboard tidak berpengaruh

Buka Serial Monitor (115200), tekan RESET, lalu klik saklar di dashboard:

| Log | Artinya |
|---|---|
| `stream kontrol terhubung (/devices/…/control)` | Device mendengarkan perintah — harus muncul setelah online |
| `stream: gagal terhubung … (TLS …) — heap bebas …, blok terbesar …` | Koneksi perintah gagal. Blok terbesar < ±40 KB = RAM kurang untuk TLS |
| `kontrol lampu = true` | Perintah diterima & handler dijalankan. Bila aktuator tetap diam → periksa kabel / logika aktif-LOW relay |
| `kontrol relay1 diabaikan — tidak ada iot.onControl("relay1")` | Key widget dashboard tidak sama dengan key di sketch |
| tidak ada baris `kontrol …` | Perintah tidak sampai: widget terikat ke device lain, atau stream belum terhubung |

## Keamanan

Sejak 0.5.1 koneksi TLS **memverifikasi sertifikat** secara default memakai bundle CA publik yang sudah tertanam di ESP-IDF (seperti browser) — tidak perlu konfigurasi untuk server Nextree, dan tetap jalan bila Cloudflare/Google berganti CA. Versi sebelumnya memakai `setInsecure` (tanpa verifikasi).

- `iot.setRootCA(pem)` — pakai root CA sendiri (mis. server pribadi).
- `iot.setInsecureTls()` — **hanya untuk pengembangan** (server lokal self-signed). Jangan dipakai di produksi: device secret dan token bisa disadap di jaringan tidak tepercaya.
- Bundle memakai ±64 KB flash. Bila flash sangat sempit, build flag `-DNEXTREE_TLS_NO_CA_BUNDLE` membuangnya — lalu **wajib** `setRootCA()` (tanpa itu koneksi ditolak, tidak jatuh ke mode tanpa verifikasi).

Update OTA hanya di-flash bila checksum cocok: SHA-256 (server Nextree mengirimnya) dan/atau MD5. Tawaran tanpa checksum ditolak. Kredensial device disimpan di NVS — lindungi akses fisik bila perlu (flash encryption ESP32).

## Kompatibilitas

Diuji kompilasi pada Arduino-ESP32 2.0.17 (PlatformIO: ESP32, ESP32-S3, ESP32-S2 tanpa Bluetooth) dengan NimBLE-Arduino 2.x. Ditujukan juga untuk core 3.x/4.x (API `WiFiClientSecure`, `HTTPClient`, `WebServer`, `DNSServer`, `Preferences`).
