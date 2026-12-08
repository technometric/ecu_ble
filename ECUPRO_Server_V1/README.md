# ECUPRO Server V1
Node.js >=22, tanpa npm dependency dan tanpa database SQL. Jalankan satu instance, user Linux non-root. Source API mengikuti UpdateCenter.kt V0.6.1: manifest.json (UTF-8), manifest.sig (binary DER ECDSA P-256 SHA256), apk.version/versionCode/url/sha256/changelog, firmware.version/board/minApkVersionCode/url/sha256/changelog.

## 1. Setup lokal server
```sh
cd ECUPRO_Server_V1
umask 077
node -e 'console.log(require("node:crypto").randomBytes(32).toString("hex"))'
# simpan output secara pribadi; masukkan tanpa echo:
read -rs -p 'Admin token: ' ADMIN_TOKEN; echo; export ADMIN_TOKEN
npm start
```
Public listener 127.0.0.1:8080, private admin 127.0.0.1:8081. DATA_DIR default ./data; backup private signing.pem dan state.json beserta artifacts, jangan commit atau publish. Key dibuat sekali ketika startup. Untuk deployment, gunakan systemd/secret environment file mode 600, bukan token di command line. Jangan hapus data/signing.pem: APK sudah mempercayai public key tersebut. Jangan jalankan beberapa instance pada data yang sama.

## 2. Cloudflare
Arahkan public hostname (misalnya ecupro.domain-anda.com) ke http://127.0.0.1:8080 pada tunnel yang berjalan di host yang sama. Jangan expose port 8081 atau folder data; untuk admin gunakan SSH tunnel:
```sh
ssh -N -L 8081:127.0.0.1:8081 user@server
```
Buka http://127.0.0.1:8081/ di PC. Token hanya dimasukkan ke halaman admin lokal. Jika memakai container, atur jaringan secara khusus; default loopback mengasumsikan proses pada host yang sama. Atur Cloudflare bypass cache untuk manifest.json, manifest.sig, /download/apk dan sebaiknya semua endpoint pada tahap awal. QR label gunakan URL https://ecupro.domain-anda.com/ yang stabil; /download/apk adalah link langsung rilis aktif. Domain contoh, ganti sebelum mencetak QR. QR tidak dibuat karena domain belum diketahui.

## 3. APK awal dan signing
Copy data/update_public.der ke app/src/main/assets/update_public.der; set BASE_URL di UpdateCenter.kt ke HTTPS public hostname dengan trailing slash. Ini memerlukan build ulang V0.6.1 atau versi berikutnya. APK yang sudah beredar harus memiliki key tersebut untuk memakai Update Center. Gunakan package name dan signing key Android yang sama dengan instalasi awal. Release keystore Android berbeda dari signing.pem manifest dan master key aktivasi. Bila pindah dari debug key ke release key, instalasi lama mungkin perlu di-uninstall sekali. Backup semua key secara terpisah. Pastikan versionCode metadata sama dengan APK asli; server hanya mengecek magic ZIP, bukan APK signature/manifest Android. APK V0.6.1 membatasi download ke 64 MiB. Upload APK yang sudah signed, bukan unsigned.

## 4. Upload draft setelah build
Di PC development, aktifkan SSH tunnel, export ADMIN_TOKEN (read -rs seperti di atas) dan opsional ADMIN_URL (default http://127.0.0.1:8081). Jangan taruh token di repo atau gunakan HTTP melalui internet.
```sh
node /path/ECUPRO_Server_V1/upload.js apk app/build/outputs/apk/release/app-release.apk 0.6.1 61 'Initial release'
node /path/ECUPRO_Server_V1/upload.js firmware .pio/build/esp32c3_usb/firmware.bin 0.8.0 61 'R08 candidate'
```
Wrapper otomatis (jalankan dari root masing-masing project):
```sh
APK_VERSION=0.6.2 APK_CODE=62 APK_FILE=app/build/outputs/apk/release/app-release.apk CHANGELOG='New ECU profiles' bash /path/ECUPRO_Server_V1/scripts/build-apk.sh
FW_VERSION=0.9.0 MIN_APK_CODE=62 CHANGELOG='Scanner update' bash /path/ECUPRO_Server_V1/scripts/build-fw.sh
```
Sesuaikan APK_FILE dengan output signed yang aktual dan GRADLE_TASK jika perlu. PIO_ENV default esp32c3_usb. Wrapper berhenti jika build gagal. Pastikan metadata version sesuai source build. Publish manual pada dashboard setelah tes; satu draft terbaru per jenis. Publish versi harus meningkat. Firmware publish memerlukan APK kompatibel.

## 5. Firmware security gate
R08 mengandung shared activation secret, maka ALLOW_PUBLIC_FW default OFF; upload firmware privat tersedia, publish dan download publik diblokir, manifest tidak memuat firmware. Jangan mengaktifkan ALLOW_PUBLIC_FW=1 pada R08 atau firmware yang masih menyimpan shared activation key. Migrasikan ke verifikasi lisensi asimetris (public key di scanner), implementasikan signature image di device, periksa OTA partition/rollback dan integrasikan transport BLE dahulu. Setelah audit, opsi ALLOW_PUBLIC_FW=1 mengizinkan publish. Header BIN dicek magic dan ESP32-C3 chip ID, bukan validasi image lengkap/OTA signature. Hanya upload app firmware.bin, bukan merged flash, bootloader, partition table atau NVS. Signature manifest bukan signature image yang diverifikasi oleh scanner. NVS/token retention dan OTA fisik belum diuji.

## 6. API dan batasan
Public: GET /, /download/apk, /manifest.json, /manifest.sig dan URL artifact aktif yang ada dalam manifest. Private: GET /api/state, /api/public-key; POST /api/upload/apk|firmware?version=...&code=...&notes=... (raw file bytes); POST /api/publish/apk|firmware?sha256=... . Bearer admin token. Tidak ada database profil di server. File lama tetap tersimpan privat, belum ada UI rollback/history/cleanup; monitor disk. Publish di antara dua request manifest/signature bisa menyebabkan verifikasi APK gagal sementara; ulangi check, tidak bypass signature. Server tidak memeriksa paket/signature Android lengkap maupun semver dari BIN secara otomatis; operator wajib memvalidasi. Belum ada integrasi Cloudflare/Android live, admin web belum diuji browser. Jalankan node test.js untuk tes HTTP lokal memakai file sintetis.
