# ECUPRO Native 1.0
Port independen source Dart yang diberikan (main(1).dart, ble_link.dart, AndroidManifest.xml). Tidak menggunakan Flutter, AndroidX runtime, Compose atau plugin file picker. Android Activity + XML + Kotlin, Android BluetoothGatt, SAF.

## Build
- Android Studio, JDK 17, SDK Android 35, Gradle 8.9 (AGP 8.7.3, Kotlin 2.0.21). Min Android 6 / API 23; target 34 untuk sideload/internal test.
- Open folder ECUPRO-Native di Android Studio, sync Gradle. Project tidak menyertakan binary Gradle wrapper; gunakan Gradle 8.9 terinstal untuk `gradle wrapper --gradle-version 8.9` bila diperlukan.
- `gradle :app:assembleDebug` atau `./gradlew :app:assembleDebug` setelah wrapper dibuat.
- APK: `app/build/outputs/apk/debug/app-debug.apk`.
- Release: `gradle :app:assembleRelease`; hasil unsigned perlu signing melalui Android Studio > Generate Signed Bundle / APK atau konfigurasi keystore sendiri. R8/minify/resource shrink aktif. Jangan bagikan keystore.
- Package sementara `com.ecupro.nativeapp`, supaya dapat dites berdampingan dengan Flutter. Jika ingin mengganti aplikasi lama, samakan applicationId, versionCode yang lebih besar, dan signing key asli; namespace Kotlin tidak perlu diubah.

## Fitur
- Direct connect hardcoded 02:71:9A:46:83:42, UUID NUS dan handshake ecupro-direct/1. Reconnect 4 detik tanpa scan aplikasi, tidak ada nama/logo Bluetooth di UI. Izin Nearby Devices tetap diperlukan oleh Android 12+.
- INFO Honda, live data, read DTC; kegagalan ECU tidak memerintahkan disconnect. Yamaha Diagnostic, Remap dan Immo masih disabled. PIN ECU offline: 9 Honda + 15 Yamaha, dengan reversal dan label A tetap. Data pinout belum diverifikasi terhadap manual servis.
- Update file lokal firmware ESP32, header application BIN, chip code, batas ukuran, CRC32, BOOT physical confirmation, fw_status/start/chunk/end/cancel. 1024 byte + batch 65536 bila disetujui firmware, fallback 256 byte atau ACK per chunk. Notifikasi JSON direassembly sampai newline; write dengan response, payload maksimal 244 atau MTU-3 bila lebih kecil. Prioritas link tinggi selama fast batch; kembali balanced sesudahnya.
- Setelah fw_end slot dan ID diperiksa pada koneksi berikutnya. Status pending disimpan lintas restart proses; mismatch tidak dianggap sukses dan update tetap diblokir. Jika pending tidak terselesaikan, periksa slot dan versi via USB, lalu hapus data aplikasi hanya setelah keadaan firmware dipastikan aman. Tidak ada retry flashing otomatis.
- Log detail hanya Logcat debug (tag ECUPRO); release tidak menampilkan protokol/raw data. Tidak ada izin internet. Ikon vector + adaptive icon Android 8+.

## Uji bench sebelum dipakai
1. Jangan hapus Flutter working build. Install APK native secara berdampingan, tutup aplikasi Flutter saat menguji.
2. Tanpa ECU: direct connect, INFO gagal dengan interface tetap online, power cycle interface, reconnect.
3. Dengan ECU bench: INFO, DTC, sensor. Cek urutan pin terhadap manual sebelum tegangan.
4. Lepas ECU, supply stabil, pilih application firmware.bin yang sesuai chip. BOOT 2 detik lepas, konfirmasi. Biarkan aplikasi di foreground; jangan force close atau reset selama update. Cek ACK, progress, restart, ID dan slot baru. Uji fallback dan kegagalan transfer pada board cadangan. Jangan uji pertama pada alat produksi.
5. Bandingkan ukuran APK release signed dengan Flutter release pada konfigurasi yang sebanding.

## Batasan
Source dibuat dan diperiksa statis; Android SDK dan Gradle tidak tersedia di lingkungan pembuatan, jadi belum dikompilasi atau diuji pada perangkat. Belum ada bukti ukuran APK final. BLE fixed address dan protocol ID bukan autentikasi kriptografi; persetujuan BOOT yang ada di firmware tetap penting. Tidak menambah OTA internet, limiter, remap, clear DTC atau smartkey. Foreground Activity, bukan background service. Jika proses Android dihentikan saat transfer, tidak melanjutkan upload otomatis. Firmware tidak disertakan karena port menggunakan firmware terakhir yang sudah berfungsi.
