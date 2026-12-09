# ECUPRO V0.6.1 UI Refresh / R08-C3C foundation
Based on ECUPRO_V0.6.0_R07.zip. No activation key included. Keep the existing key and NVS. No eFuse changes.

## Merge into current Android project
Copy apk/*.kt into app/src/main/java/com/ecupro/diag/; apk/*.xml into res/layout/; apk/drawable/*.xml into res/drawable/. Keep ReceiptPrinter, ReceiptFormat and AutoRetry. Keep existing 116-profile asset (copy ecu_profiles.json from assets/ here if needed). Set Gradle versionCode 61 and versionName '0.6.1'. Add these to the existing AndroidManifest.xml (do not replace other permissions):
```
<uses-permission android:name="android.permission.INTERNET"/>
<uses-permission android:name="android.permission.REQUEST_INSTALL_PACKAGES"/>
```
Inside application:
```
<provider android:name=".UpdateFileProvider" android:authorities="${applicationId}.updates" android:exported="false" android:grantUriPermissions="true"/>
```
Build and install using same APK signing key. UI uses native Android widgets; no new library. Manual check only. R07 won't answer FW?; header shows FW --. R08 answers !FW:0.8.0. DTC confirmation, progress, success/fail retained.

## Server setup
Set BASE_URL in UpdateCenter.kt to your HTTPS Cloudflare hostname (trailing slash). Create a dedicated P-256 release signing key offline, separate from activation key:
```
openssl ecparam -name prime256v1 -genkey -noout -out update_private.pem
openssl pkey -in update_private.pem -pubout -outform DER -out update_public.der
```
Copy public DER to Android assets. Keep private PEM offline, never on public server. Fill manifest.json from example with actual SHA256 (sha256sum file), versions and relative paths. Sign exact bytes:
```
openssl dgst -sha256 -sign update_private.pem -out manifest.sig manifest.json
```
Publish manifest.json, manifest.sig and payloads over HTTPS. Android verifies manifest before offering APK, verifies hash/package/version before handing to OS installer. Android enforces signing continuity. Installer launch is not installation success. No automatic polling yet. Do not publish fake hash or placeholder version.

## Firmware
Copy firmware/src/main.cpp and firmware/include/activation.h to current project. Keep activation_key.h and platformio.ini. Build R08 via USB. OTA base header is deliberately NOT included in main.cpp; BLE OTA is not enabled. BleOtaBase.kt is an abstract transport, not a working GATT implementation. Firmware update dialog shows availability only. Do not use OTA on customer hardware yet. To integrate: separate binary GATT characteristics, exclusive maintenance state, fixed trusted public key, verify signed target board/version metadata and reject downgrades, enforce chunk offsets and ACKs after flash writes, abort on disconnect/timeouts, verify partition size and configure bootloader rollback/self-test. Sign firmware image using openssl dgst -sha256 -sign update_private.pem -out firmware.sig firmware.bin. Never send merged flash image or partition table over OTA; app image only. Shared activation key remains a cloning risk if firmware BIN is publicly downloadable; restrict access and migrate to public-key activation or device-bound key before distributing firmware OTA. No real Android build, PlatformIO build or BLE test performed here.
