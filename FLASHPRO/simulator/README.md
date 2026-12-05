# Simulator diagnostik Honda untuk APK FLASHPRO

Simulator memakai ESP32 Classic dengan Bluetooth SPP. Jalankan dengan ECU fisik dilepas. Profil awal berasal dari capture **0101A10F01 · 38770-K46-N01 · Vario 110 / BeAT 110**. Dropdown **Profil ECU** menyediakan satu contoh untuk masing-masing dari sembilan kelompok konektor Honda di Pin ECU.

## Menjalankan

1. Upload environment `esp32dev_simulator` ke ESP32 Classic via port USB–UART. Ganti port sesuai board.

   ```bash
   pio run -d FLASHPRO -e esp32dev_simulator -t upload --upload-port /dev/ttyUSB0
   ```

2. Tutup monitor serial agar GUI bisa memakai port tersebut. Install PySerial dan jalankan GUI dari root workspace. Sistem juga perlu menyediakan Tkinter.

   ```bash
   python3 -m pip install -r FLASHPRO/simulator/requirements.txt
   python3 FLASHPRO/simulator/panel.py
   ```

3. Pilih port ESP32 di GUI dan klik **Hubungkan**. Hubungkan APK FLASHPRO asli ke perangkat Bluetooth **FLASHPRO**. Simulator memakai alamat Bluetooth pabrik ESP32. Jika Android masih memakai pasangan FLASHPRO dari firmware lama, pilih pasangan yang baru.
4. Di GUI pilih profil, misalnya **33 pin / PCX–ADV 150 · PCX 150** dengan ECM ID `0102C70F01`. Pada APK, buka **Honda → Info ECU**, tutup pemilih file map bila tampil, lalu buka Live Diagnostic. Geser slider RPM atau TPS. APK menerima nilai terbaru pada sampel berikutnya, biasanya setiap 200 ms. Untuk ganti profil, hentikan Live, pilih profil lain, lalu jalankan Info ECU lagi. Nilai sensor dan DTC dummy dipertahankan saat pergantian agar perbandingannya memakai input yang sama.
5. Pilih kode dummy di tab **DTC**, lalu tekan **Read DTC** di APK. **Clear DTC** mengosongkan kode dummy dan mengirim hasil baca ulang. **Reset ECM** mengirim ACK simulasi dan mempertahankan daftar DTC dummy, karena efek reset pada ECU fisik belum diverifikasi. Tombol **Pulihkan nilai contoh** mengembalikan sensor dan tiga kode awal.

## Protokol USB serial

Kecepatan 115200 baud. Kirim satu objek JSON per baris. Contoh perubahan nilai dan pemilihan kode dummy pertama dan ketiga:

```json
{"type":"sim_set","values":{"rpm":3200,"tps_deg":18.5,"gear":"2","gearPos":"2","fan":"ON"},"dtcMask":5}
```

`sim_get` meminta kondisi saat ini beserta daftar profil. `{"type":"sim_profile","index":3}` memilih contoh PCX 150 saat Live berhenti. `sim_reset` mengembalikan nilai contoh. Firmware membalas dengan `sim_state`, termasuk status sambungan SPP, status stream, nilai sensor, dan bitmask DTC.

Environment simulator hanya mengompilasi aplikasi dummy diagnostik. Untuk kembali ke firmware FLASHPRO dengan logger K-Line, build dan upload environment `esp32dev`.
