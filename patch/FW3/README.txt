EAZYTECH FLASHPRO — PROTOTYPE SECURE BUILD / ESP32 CLASSIC REV 3.x

Goal: firmware build automatically RSA-3072 signed; unique AES-256 flash key per chip.
A raw UART dump is still possible (ciphertext for protected partitions), but not
bootable on another chip with another key. Secure Boot prevents unsigned apps
from running on the provisioned chip. UART ROM remains enabled deliberately.
A leaked plaintext signed firmware.bin is NOT cryptographically bound to each
individual device. The application has a guard against stock unprotected boot.
No guarantee against sophisticated physical attacks or a leaked developer key.

IMPORTANT: this is source + automation, NOT a hardware-tested release binary.
First test BUILD_EAZYTECH.bat on the PC with ESP32 disconnected. Compile and
verify all files, then inspect the build result. Do not provision a production
unit until the build, layout and first boot process are tested on a spare board.
Original Arduino functions kept via Arduino-IDF component, not standalone Arduino.
Only OTA finalization and boot security guard changed in main.cpp. No ECU command
or protocol changes. Disconnect ECU when testing/provisioning.

1. Extract into a NEW folder. Run INSTALL_TOOLS.bat (uses isolated Python from
   security precheck V2). Then BUILD_EAZYTECH.bat. First run asks NEW EAZYTECH,
   makes a private signing key ON YOUR PC. Back up entire keys folder securely.
   Never share keys. Do not create a replacement key after locking chips.
2. After successful build: .pio/build/esp32dev/firmware.bin is the signed app.
   Secure build has new partition map: table 0x10000, app0 0x20000, app1 0x1A0000.
   Both slots 1536 KiB, SPIFFS 832 KiB. Coredump disabled. NVS and SPIFFS are not
   encrypted by this configuration. No data migration; first provision erases
   NVS, BT bonds and SPIFFS. Backup includes raw old data; do not restore entire
   old image onto an encrypted chip. Keep old firmware.bin private.
3. FIRST PROVISION ONLY, after validation: close serial monitor, connect ESP32,
   stable USB power, run PROVISION_ONCE.bat. This is destructive and irreversible.
   Requires explicit MAC confirmation, backup, unique key backup confirmation,
   vendor burn-key prompt. Do not interrupt power during first encrypted boot.
   The secure bootloader programs remaining eFuses at first boot. Observe UART
   at 115200, then run CHECK_LOCK.bat. Do NOT repeat provisioning if it fails;
   preserve device record and keys. Do not use normal upload on a blank chip.
4. Later builds: BUILD_EAZYTECH.bat or PlatformIO Build. IDF signs automatically.
   OTA and local via existing FLASHPRO Bluetooth update UI: select firmware.bin
   directly; do not select encrypted UART images. Signature checked by secure
   boot/application image validation. Verify unsigned/corrupted BIN rejected on
   bench before using in production. No separate WiFi local updater added.
5. Later UART: PlatformIO Upload uses custom script (or UART_UPDATE.bat). It
   verifies signed build, MAC, eFuse state, key record and encrypted boot/table,
   then encrypts firmware separately for each app address and writes both app
   slots only; keeps NVS/SPIFFS/otadata and bootloader. This sacrifices fallback
   to an old version; power loss can require UART recovery. Prefer OTA normally.
   A selected official BIN can be flashed using:
   %USERPROFILE%\.platformio\penv\Scripts\python.exe scripts/eazytech.py update --port COM5 --bin path/to/firmware.bin
6. BACKUP_RAW.bat reads raw 4MB via ROM UART if supported. Treat any dump as
   confidential: data partitions may be plaintext. Test raw ciphertext not
   booting on a spare unprovisioned board; never overwrite a production unit.

Notes: first provisioning requires matching hardware and clean eFuses; no auto
burn on ordinary build/upload. If any verification fails, stop, send nonsecret
error log only. Do not share keys, decrypted backups or raw data. ESP-IDF and
PlatformIO packages must resolve; compile, flash, OTA and recovery not tested
in this environment. No automatic anti-rollback or per-device license included.
