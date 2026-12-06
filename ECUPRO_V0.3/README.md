# ECUPRO Diagnostic v0.3 — auto reconnect bench test

Project sumber Android Kotlin/XML dan PlatformIO ESP32 Classic. Belum ada APK/BIN hasil compile. Gunakan pada ECU cadangan/bench, mesin mati, suplai stabil, transceiver automotive K-Line dan ground bersama. Tidak ada erase, flash, clear DTC, reset ECM. Jangan gunakan saat kendaraan berjalan.

## 1. Firmware baru
Pertahankan backup firmware asli. Jika menggunakan board yang sama, backup seluruh flash dahulu. Contoh Linux untuk chip ESP32 4 MiB (sesuaikan port/kapasitas):

```sh
pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32 --port /dev/ttyUSB0 read_flash 0x0 0x400000 backup-original.bin
cd firmware
pio run
pio run -t upload --upload-port /dev/ttyUSB0
pio device monitor -p /dev/ttyUSB0 -b 115200
```

GPIO RX16, TX17, 10400 8N1 dan polaritas normal adalah asumsi uji, belum terbukti. Ubah `platformio.ini` sesuai wiring. Jangan sambungkan 12V K-Line langsung ke ESP32. Serial monitor: ketik AUTO untuk init dan probe otomatis, LIVE untuk polling, HENTI untuk berhenti. T10/T11/T13/T16/T17/T20/TD1 untuk tes individual. Gunakan LF. BLE advertising: ECUPRO-DEV, Nordic UART Service, MTU >=64, satu notifikasi per frame. AUTO mencoba tabel utama 10/11/13/16/17 sampai memperoleh frame valid, lalu 20 dan D1 jika merespons. Tabel pertama yang valid adalah pilihan sementara, bukan identitas model kendaraan. Status !INIT_FAIL dan !NO_TABLE berarti periksa log, bukan kesimpulan ECU rusak.

Firmware baru belum dapat membaca ECM ID karena request ID belum terkonfirmasi. APK menampilkan table ID, bukan menebak model. DTC baru mengembalikan !DTC_PENDING, tidak mengirim request K-Line yang belum dipastikan semantik read-only. DTC dengan ANALIST_PRO asli merupakan mode pembanding eksperimental.

## 2. APK Kotlin + XML
JDK 17, Android SDK 35, Gradle 8.9 (atau Android Studio yang kompatibel dengan AGP 8.7.3). Tidak ada Gradle wrapper binary yang dibundel. Set ANDROID_HOME sesuai lokasi SDK atau tulis `sdk.dir=/path/to/sdk` di android/local.properties.

```sh
cd android
bash setup.gradle
./gradlew assembleDebug
adb devices -l
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Script `setup.gradle` mengambil Gradle Wrapper 8.9 resmi, menggunakan SHA256 yang sama dengan script ECUPRO sebelumnya, tanpa system Gradle. Script diperiksa dengan `bash -n`, belum diuji mengunduh di mesin ini. Debug APK menggunakan signing debug normal, tidak menghindari Play Protect. Setujui Nearby Devices (Android 12+) atau izin lokasi untuk BLE pada Android lama. Aktifkan Bluetooth; pada Android lama mungkin perlu lokasi aktif. Gunakan hanya satu perangkat target aktif agar auto scan tidak memilih perangkat salah. Aplikasi mencoba ECUPRO-DEV atau ANALIST_PRO; tidak menghubungkan semua perangkat BLE. Dengan firmware baru, AUTO otomatis setelah CCCD terpasang. Ketuk Start Live untuk polling; Stop Live menahan nilai terakhir. APK otomatis mengulangi AUTO setiap 2,5 detik setelah !INIT_FAIL atau !NO_TABLE; jika tidak ada status akhir AUTO, timeout 12 detik lalu ulang. Hanya satu AUTO outstanding. BLE scan berulang (15 detik scan + 2 detik jeda), setup timeout 20 detik, write timeout 5 detik. Firmware V0.3 menguji tabel utama setiap 2 detik saat standby tanpa memperbarui dashboard; setelah tiga gagal berturut-turut mengirim !ECU_LOST. Saat live, tiga kegagalan tabel utama juga memicu !ECU_LOST. APK V0.3 juga memulihkan live timeout 8 detik pada firmware V0.2. Setelah recovery tekan Start Live kembali. Auto retry ECU hanya untuk ECUPRO-DEV, tidak mengirim AUTO yang tidak terverifikasi ke ANALIST_PRO asli. DTC tombol membuka dialog. Dengan ANALIST_PRO asli, APK mencoba LIVE/HENTI/DTC, tetapi auto initialization asli belum terkonfirmasi, mungkin perlu inisialisasi dari APK asli dulu; jangan menjalankan dua APK bersamaan. Jika asli memakai notifikasi non-raw atau MTU berbeda, parser ketat dapat menolak frame. Tidak ada klaim kompatibilitas drop-in.

Dashboard portrait satu halaman, 4 highlight RPM/TPS/TEMP/BAT, grid 2 kolom dan scroll untuk sisanya. Parameter muncul dari frame decoder, tidak diisi data demo. Nilai kosong ditampilkan —, nilai lama ditandai HOLD/STALE. Database 105 baris/102 ECM ID unik dari APK referensi, tampil hanya bila menerima notifikasi AB+5 byte ID. ID ganda tidak dipilih sembarang. Label/nilai mengikuti decoder hasil ekstraksi sejauh diketahui; `MAP Sensor (raw)` sengaja belum dianggap kPa. D1 mereplikasi perbandingan nibble APK, tetapi ketersediaan dan polaritas switch masih perlu uji nyata. Pada table 16, TPS highlight memakai TP1 sebagai pilihan sementara; TP1/TP2 tetap terlihat.

## 3. Uji pembanding
- Bench Beat/Vario 110: catat seluruh TX/RX_RAW/RX_NO_ECHO selama AUTO dan LIVE, bandingkan dengan ANALISPRO. ECM ID yang sudah diketahui dari screenshot: 0101A10F01 (K46-N01).
- Bench Vario 125: matikan suplai/putuskan aplikasi terlebih dahulu sebelum mengganti ECU, kemudian ulangi. Jangan menganggap table ID sama. Validasi RPM/TPS/temp/battery dan ubah switch satu per satu sesuai kondisi bench.
- Android log: `adb logcat -s ECUPRO_TX:D ECUPRO_RX:D`.
- Jika tidak ada data, kirim log serial dan logcat; jangan mengubah ECU untuk mencoba mengatasi masalah.

## 4. Tes dan batasan
```sh
kotlinc android/app/src/main/java/com/ecupro/diag/HondaDiag.kt tests/Test.kt -include-runtime -d ecupro-test.jar
java -jar ecupro-test.jar
```
Tes Kotlin sintetis T17/T20/D1 dan validasi paket lulus di lingkungan analisis. Android Gradle build dan firmware PlatformIO build belum diuji karena SDK/toolchain tidak tersedia. Belum ada uji fisik. Algoritma probe/init/polling masih kandidat dari konstanta BIN. Firmware tidak mengirim DTC K-Line, clear DTC atau reset. DTC asli membaca pasangan kode dari respons 12 byte 73/74; deskripsi kerusakan belum diimplementasi. Belum ada jaminan semua profil/tabel bekerja. Tidak ada network permission dalam APK. Database referensi lokal; periksa hak penggunaan sebelum distribusi.

## 5. Uji V0.3
APK V0.3 dapat diuji dahulu dengan firmware V0.2: BLE connect dan retry AUTO tetap bekerja. Untuk pemantauan putusnya ECU saat standby, upload firmware V0.3 juga.

- Buka APK saat ESP32 mati; nyalakan ESP32, tunggu koneksi otomatis.
- Biarkan ECU mati selama beberapa percobaan AUTO; nyalakan ECU tanpa mengetuk layar.
- Setelah !READY, tekan Start Live; matikan ECU pada bench dan tunggu recovery. Nyalakan ECU kembali, tunggu !READY lalu tekan Start Live.
- Stop Live menghentikan streaming; firmware V0.3 masih melakukan pemeriksaan tabel utama secara read-only saat standby untuk mendeteksi ECU terputus.
- Jika tetap !INIT_FAIL, periksa wiring, transceiver, timing dan log TX/RX. Retry bukan jaminan bahwa protokol atau wiring sudah tepat.

Tes tambahan scheduler (tanpa Android SDK):

```sh
kotlinc android/app/src/main/java/com/ecupro/diag/AutoRetry.kt tests/RetryTest.kt -include-runtime -d ecupro-retry.jar
java -jar ecupro-retry.jar
```

Lulus: initial attempt, retry delay, timeout, 100 successive retries, cancel, reconnect. Decoder lama juga lulus uji sintetis. APK lengkap dan firmware belum dibuild/diuji fisik di lingkungan analisis.
