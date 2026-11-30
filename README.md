# ECUPRO BLE V0.6 — prototipe bench

Gunakan APK dan firmware V0.6 sebagai satu pasangan. Aplikasi ECUPRO langsung menghubungi alamat BLE `02:71:9A:46:83:42` dan memeriksa versi protokol `ecupro-direct/1`. Nyalakan satu board dengan alamat itu pada satu waktu. Mode bench membatasi perintah yang dapat dikirim aplikasi ke ECU.

## Firmware

Jalankan perintah berikut dari direktori root proyek untuk mengunggah firmware dan tabel partisi ke ESP32-C3.

```bash
pio run -d firmware -e esp32c3 -t upload
```

Untuk inisialisasi SPIFFS, jalankan perintah berikut setelah firmware dan tabel partisi terunggah. `uploadfs` menimpa isi partisi SPIFFS dengan isi `firmware/data/`. Folder kosong menghasilkan SPIFFS kosong.

```bash
mkdir -p firmware/data
pio run -d firmware -e esp32c3 -t uploadfs
```

Untuk build tanpa upload, gunakan `pio run -d firmware -e esp32c3`. Environment lainnya adalah `esp32` dan `esp32s3`. Gunakan akhiran `_prod` untuk build dengan log debug dimatikan. Konfigurasi partisi membutuhkan flash minimal 4 MB dan menyediakan satu slot aplikasi 0x260000 serta SPIFFS 0x180000. Periksa ukuran firmware dan pinout board sebelum mengunggah.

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

## Pengujian

1. Buka aplikasi dan berikan izin Perangkat di Sekitar. Nyalakan ESP32 dan periksa koneksi otomatis.
2. Tanpa ECU, tekan INFO dan periksa bahwa aplikasi melaporkan ECU belum terdeteksi. Restart ESP32 dan periksa koneksi ulang.
3. Dengan ECU di bench, uji INFO, sensor live, dan pembacaan DTC. Halaman PIN ECU masih berupa placeholder.
