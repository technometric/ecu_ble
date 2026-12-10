# ECUPRO R09-C3C / FW 0.9.0 — OTA LAB (not production)

Baseline: firmware/src/main.cpp and activation.h inspected in ECUPRO_V0.6.2_Splash_R08.zip (R08). PlatformIO settings taken from archived ECUPRO_FW_R05_C3C/platformio.ini; actual installed board/partitions have not been supplied. The diagnostic functions and UART pins are preserved. APK 0.6.3 and server 1.2 remain unchanged; server firmware publication must stay disabled (ALLOW_PUBLIC_FW=0). No shared activation key from R08 is included in this project.

## Safety and limitations
- Only a spare ESP32-C3, disconnected from motorcycle ECU, stable USB power. Do not update customer scanners. Save the complete local R08 project, old activation key, and local flash backup securely before migrating. Never share that backup: it contains old secrets. Check actual chip flash capacity and installed partition layout before changing the table. This table assumes 4 MiB. Never erase all flash casually. New NVS license uses `sig_v2`; old token is not accepted. Re-activation once per scanner is required via USB; old NVS is not deliberately erased, but changed partition layouts may cause data loss. No key migration via BLE.
- Native USB C3 default target. `esp32c3` for UART bridge. `esp32c3_ota_lab` explicitly bypasses the rollback requirement for a spare board ONLY. Stock Arduino prebuilt bootloader may have rollback disabled. The normal build refuses OTA if rollback is not configured. Do NOT simulate rollback support with a build macro: both bootloader and SDK must really support it. The minimal boot check tests activation, queues and advertising, NOT vehicle protocol. Secure Boot and flash encryption are not configured; ECDSA licenses cannot prevent a physical attacker from patching firmware. Downgrade check applies only to the OTA ticket and current running code, not physical flash writes.
- No C++ toolchain or physical BLE available during preparation. Python tests only. Neither APK integration nor compressed/delta OTA is implemented. APK update remains functional unchanged. Server remains private for firmware.

## 1. Prepare keys on development PC (not server)
From this extracted folder:
```
python3 -m pip install cryptography bleak
python3 tools/release.py init "$HOME/.ecupro-r09-keys"
python3 tools/release.py header "$HOME/.ecupro-r09-keys" firmware/include/ecupro_public_keys.h
```
If necessary use a Python virtual environment. Back up both private keys offline; do not copy to server, APK, firmware source or Git. The generated header and ota_public.der are public. Keep keys consistent for future builds. Key tool creates two independent P-256 private keys and does not overwrite existing keys. It does not use the existing server manifest signing key.

## 2. Build (do not flash until checking hardware)
```
cd firmware
pio run -e esp32c3_usb
```
Record actual board, flash layout and build size. For lab transfer with stock bootloader only, build `pio run -e esp32c3_ota_lab` instead. Verify backup and partition compatibility before uploading via `pio run -e esp32c3_ota_lab -t upload` on the spare unit, using the correct port. This is a one-time USB installation; if using normal target instead use its exact environment. Do not publish either build. Existing project local changes outside R08 archive are not included.

## 3. Re-activate using USB
115200 baud, send `GET_SN` and use the 12 hex characters returned. From package root:
```
python3 tools/release.py activate "$HOME/.ecupro-r09-keys" SN_12_HEX
```
Paste the entire `ACTIVATE ...` output into USB serial monitor, then `REBOOT`. Check `GET_LOCK` => `ACT:UNLOCKED`, `GET_FW` => `ACT:FW:0.9.0`, `VERIFY` => `ACT:VALID`. The old HMAC generator / Production panel is not compatible with R09 licenses. R08 remains usable with its old activation method. Reconnect APK 0.6.3 and verify version/normal diagnostics on simulator separately, not while OTA is armed.

## 4. Test OTA on bench with PC only
Close ECUPRO on nearby phones so they cannot auto-connect. From package root create a candidate version 0.9.1 by changing BOTH macros in firmware/include/ecupro_version.h to `"0.9.1"` and `9001u`, then rebuild the same lab target. Preserve both version source snapshots and binaries. Sign only the newly built C3 application image (not merged.bin or bootloader.bin):
```
python3 tools/release.py sign "$HOME/.ecupro-r09-keys" firmware/.pio/build/esp32c3_ota_lab/firmware.bin 0.9.1 candidate.json
```
The tool checks basic app header, not compiled project version. Manually verify declared version matches source. Ticket binds board domain, numeric version, length and SHA256 to ECDSA signature. The running scanner must still be 0.9.0.

Disconnect scanner from ECU; keep USB power. At idle with BLE disconnected, send `OTA_STATUS` and `OTA_ARM` over USB. A lab build can arm even with rollback disabled; this is not suitable for field use. Normal build refuses without rollback configuration. Connect the PC via BLE within 120s. Use scanner's actual BLE address from OS scanner. If Linux BlueZ reports MTU 23 incorrectly, only use `--mtu 247` if actual scanner log confirms 247; otherwise use the actual negotiated value (minimum 118 for ticket).
```
python3 tools/ble_lab.py BLE_ADDRESS firmware/.pio/build/esp32c3_ota_lab/firmware.bin candidate.json firmware/include/ota_public.der --mtu 247
```
One acknowledged packet at a time; 238 bytes of application data per ATT MTU 247, no diagnostic notify delay for OTA. This is a conservative baseline, not an optimized throughput guarantee. No automatic retry/resume. If notification is lost near final commit, check the actual running version before doing anything else. A successful `!O:BOOT` is not proof that new firmware works. After reboot check GET_FW, GET_LOCK and VERIFY, then reconnect APK and test simulator. If no boot, recover via USB from known-good source/backup. Do not cut power during commit in normal use. Bench-only fault injection (USB recovery available): abort transfer halfway, wrong signature, wrong offset, corrupted image, disconnect, and eventually boot rollback with an actual rollback-enabled bootloader. After failed partial update verify old firmware and activation still work.

## 5. Measure potential speedup (not an OTA feature)
```
python3 tools/release.py measure new.bin --base old.bin
```
Reports raw size, zlib compressed size, positional XOR compressed size as an experiment only. It does not produce an installable delta. Evaluate Espressif esp_delta_ota compatibility with actual SDK before adding compressed delta decoding. Production delta must bind base hash + target hash/size/version/board to a signature, reconstruct only inactive slot, verify final image, and fall back to signed full firmware if base mismatch. Benchmark actual transfer and compare. Do not set ALLOW_PUBLIC_FW=1 yet.

## Protocol
Existing NUS write / notify characteristics, binary magic A5 (distinct from ASCII diagnostic commands). BEGIN A5 01 + LE32 versionCode + LE32 image length + 32 byte SHA256 + u8 signature length + DER ECDSA signature. DATA A5 02 + LE32 offset + bytes; END A5 03; ABORT A5 04. ACK `!O:<committed_offset>`; `!O:BOOT` after esp_ota_end and boot partition selection; `!O:ERR:*` or `!O:ABORT`. Queue and flash work in main loop, not BLE callback; disconnect/unsubscribe/timeout disarms. Maintenance blocks diagnostic processing while armed. USB arming is deliberate lab restriction.

## Tests
`python3 tests/test_release.py`: seven host tests (synthetic headers, signature verification and tampering, per-device activation, key preservation, partition arithmetic). No firmware C++ build, no Android build, no on-device transfer or speed measurement done. Actual partition table, SDK rollback state and board recovery remain unverified.


## cmd build dan upload
BASE_VERSION=0.9.5 MIN_APK_CODE=66 bash build-fw.sh