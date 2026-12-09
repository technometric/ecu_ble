# ECUPRO BLE V0.10 — prototipe bench

Menu UPDATE memerlukan firmware V0.10 dan layout partisi baru. Aplikasi ECUPRO langsung menghubungi alamat BLE `02:71:9A:46:83:42` dan memeriksa versi protokol `ecupro-direct/1`. Nyalakan satu board dengan alamat itu pada satu waktu. Mode bench membatasi perintah yang dapat dikirim aplikasi ke ECU.

## Firmware

Untuk migrasi pertama dari layout satu slot, cadangkan flash melalui USB sebelum mengunggah. SPIFFS berpindah dan menyusut. Jika ada file yang perlu dipertahankan, ekstrak file dari cadangan sebelum menulis image SPIFFS baru. Jalankan dari root proyek untuk mengunggah firmware dan tabel partisi ke ESP32-C3.

```bash
pio run -d firmware -e esp32c3 -t upload
```

Untuk inisialisasi SPIFFS, jalankan perintah berikut setelah firmware dan tabel partisi terunggah. `uploadfs` menimpa isi partisi SPIFFS dengan isi `firmware/data/`. Folder kosong menghasilkan SPIFFS kosong.

```bash
mkdir -p firmware/data
pio run -d firmware -e esp32c3 -t uploadfs
```

Untuk build tanpa upload, gunakan `pio run -d firmware -e esp32c3`. Environment lainnya adalah `esp32` dan `esp32s3`. Gunakan akhiran `_prod` untuk build dengan log debug dimatikan. Layout 4 MiB menyediakan dua slot aplikasi masing-masing 1728 KiB dan SPIFFS 576 KiB. Update aplikasi firmware melalui BLE tidak memerlukan SPIFFS.

| Board | UART | RX | TX | SDA | SCL | LED |
|---|---:|---:|---:|---:|---:|---:|
| ESP32 | 2 | 16 | 17 | 21 | 22 | 2 |
| C3 | 1 | 4 | 5 | 6 | 7 | 8 |
| S3 | 1 | 16 | 17 | 8 | 9 | 4 |

K-Line wajib memakai transceiver otomotif dan common ground; jangan hubungkan 12 V langsung ke GPIO. LED C3 GPIO8 adalah strapping pin, periksa board sebelum digunakan. Jangan gunakan pin flash/PSRAM yang terpakai pada modul tertentu.

## Flutter Android

`bash flutter_app/bootstrap.sh debug` menyalin sumber Dart ke proyek Android yang sudah ada, menjalankan analisis dan tes, lalu menghasilkan `flutter_app/ecu_workshop/build/app/outputs/flutter-apk/app-debug.apk`. Gunakan argumen `release` untuk build APK release.

## BLE

Nama GAP firmware adalah `Node`. Paket advertising berisi UUID layanan tanpa nama perangkat. Layanan NUS menggunakan UUID `6e400001-b5a3-f393-e0a9-e50e24dcca9e`, RX berakhiran `0002` memakai write with response, dan TX berakhiran `0003` memakai notify. Aplikasi menemukan karakteristik, berlangganan notifikasi, lalu mengirim `get_device_id`. MTU yang diminta 247 dengan fallback ke MTU aktual.

## Update firmware dari file

1. Build `firmware.bin` untuk tipe ESP32 yang sesuai, lalu salin ke HP. Gunakan image aplikasi dari board yang sama dengan layout V0.10. Lepaskan ECU dan pakai suplai stabil.
2. Buka **UPDATE**, pilih file BIN, lalu tekan **UPDATE FIRMWARE**. Saat dialog terbuka, tahan **BOOT** minimal dua detik, lepaskan, lalu tekan **MULAI** dalam 60 detik.
3. Tunggu board restart dan aplikasi mengonfirmasi slot baru. Jika status aktivasi belum jelas, periksa board melalui USB sebelum mencoba lagi.

Mulai versi 0.10.3, APK dan firmware dapat menyepakati konfirmasi per batch 64 KiB. Setiap batch terdiri dari blok 1.024 byte dan progres bertambah setelah board mengonfirmasi batch. Koneksi ke versi lama memakai konfirmasi per blok sesuai kemampuan firmware.

Firmware memeriksa target chip, ukuran, urutan blok, CRC32, dan validitas image ESP-IDF sebelum mengaktifkan slot baru. CRC32 mengecek integritas data. Gunakan file dari sumber tepercaya karena fitur bench ini belum memverifikasi tanda tangan digital dan belum menyediakan rollback otomatis.

## Pengujian

1. Buka aplikasi dan berikan izin Perangkat di Sekitar. Nyalakan ESP32 dan periksa koneksi otomatis.
2. Tanpa ECU, tekan INFO dan periksa bahwa aplikasi melaporkan ECU belum terdeteksi. Restart ESP32 dan periksa koneksi ulang.
3. Dengan ECU di bench, uji INFO, sensor live, dan pembacaan DTC. Gunakan halaman PIN ECU untuk melihat referensi konektor dan cocokkan dengan diagram servis model ECU.

## Rekam transaksi diagnostik lewat USB

Firmware debug ECUPro mendukung capture Honda untuk Info ECU, Live Diagnostic, dan DTC. Pilih environment `esp32c3` untuk port USB–UART board atau `esp32c3_usb_trace` untuk port USB Serial/JTAG bawaan ESP32-C3. Buka monitor pada 115200 baud. Ganti contoh port sesuai perangkat.

```bash
pio device monitor -d firmware -e esp32c3_usb_trace -p /dev/ttyACM0 -b 115200 --echo --filter log2file
```

Ketik `TRACE ON` lalu Enter sebelum menekan Info ECU di aplikasi. Jalankan Live Diagnostic dan operasi DTC yang tersedia, lalu ketik `TRACE OFF`. Filter `log2file` menyimpan sesi monitor ke file. Baris dengan awalan `TRACE ` berisi satu objek JSON per baris.

- `ble_rx` berisi perintah JSON dari aplikasi.
- `kline` memuat `txHex` dari ESP32 dan `rxHex` mentah yang dibaca UART. Respons mentah bisa diawali echo permintaan. Nilai RX kosong berarti UART tidak membaca byte dalam jendela transaksi.
- `ble_tx` memuat payload JSON dari firmware dan jumlah byte yang diantrekan versus ukuran frame. Antrean sukses menunjukkan frame diterima oleh transport lokal ESP32.
- `seq` berurutan dalam satu boot. `ms` dan `txMs` dihitung sejak boot. `commandSeq` merujuk ke perintah diagnostik yang memicu transaksi ketika tersedia.

Capture UART merekam byte dan waktu transaksi. Untuk gelombang wake-up atau timing tiap byte, gunakan capture fisik K-Line.
