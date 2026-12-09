# ECUPRO R09 Full BLE OTA Test — v0.9.0 → v0.9.1 (bench only)

Standalone PC GUI matching the actual archived R09 receiver (`ota_lab.h`, `main.cpp`, `activation.h`, `release.py`). Does not modify APK, server, S07 or existing firmware source. This is a first physical OTA test, not production deployment. No compression, delta or automatic rollback guarantee. Do not enable public firmware publication. No private keys are included. Use only a spare ESP32-C3 with no motorcycle connected, stable USB power, full flash backup and a working USB recovery path. Close the phone APK and other serial/BLE clients. Only one ECUPRO scanner should be advertising nearby; R09 does not expose a BLE-to-USB identity binding, so physically isolate the test device.

## Start
From extracted directory (same Python environment as S07):
```
python3 -m pip install -r requirements.txt
python3 gui.py
```
Linux may need python3-tk and a working BlueZ adapter, USB port permission. PlatformIO `pio` must be in PATH. No server connection. GUI uses pyserial + Bleak + Tkinter.

1. Select existing R09 **firmware** directory (contains platformio.ini, partitions_ab.csv, src, include). Select a new sibling candidate folder, not the original. Key folder defaults to `~/.ecupro-r09-keys`. Must use the original keys from the R09 build. Do not regenerate.
2. PREPARE v0.9.1. Copies the archived R09 layout (platformio.ini, partitions_ab.csv, src, include) to the new directory, checks existing embedded public keys match local private keys, changes only version macros, builds `esp32c3_ota_lab`, and signs the application image. No USB upload. Custom local sources outside those directories are not copied. Check build output. If a candidate already exists, Open candidate loads its image, ticket and public key; it verifies the signature locally, and the receiver separately verifies using its own trusted key.
3. READ USB: expect FW 0.9.0, ACT:UNLOCKED, ACT:VALID and the scanner SN. Close PlatformIO serial monitor first. The same port remains connected for arming and post-reboot verification.
4. SCAN BLE: only one NUS-advertising scanner should be detected. The displayed BLE address is not necessarily its factory SN. START OTA opens a confirmation, checks USB identity again, checks OTA_STATUS, and sends OTA_ARM. If OTA:ROLLBACK_REQUIRED, stop: the current normal firmware was built without rollback. For a spare unit only, first back up flash, check 4 MiB and partition compatibility, then use the original v0.9.0 project (NOT the candidate) and `pio run -e esp32c3_ota_lab -t upload --upload-port /dev/ttyACM0`. Verify activation and identity again. This intentionally relaxes the rollback guard on a lab scanner, never use for customers. Do not erase flash. If already running the lab target, skip USB reflash.
5. The GUI verifies the signed ticket and image, negotiates/reads ATT MTU (needs 118..247; up to 238 image bytes per packet), sends BEGIN, then one DATA at a time with a committed-offset ACK. At 100% transfer it sends END, waits for BOOT, then verifies USB after reboot. A lost commit ACK triggers read-only verification, never an automatic resend. SUCCESS requires FW 0.9.1, same SN and activation valid. If USB path changes or verification fails, inspect via serial GET_FW, GET_SN, GET_LOCK and VERIFY; do not retry blindly. Cancel is best effort between packets before END; no abort after commit. If no boot, recover known-good image/backup through USB. GUI cannot guarantee actual rollback.
6. Reopen APK 0.6.3 and test connection/version, Live, DTC on simulator. S07 archived activation_protocol.py only recognizes 0.9.0 for ECDSA, so for this candidate use GUI read-only probe or USB commands, not the old S07 activation button. No reactivation expected if NVS unchanged. Report GUI log including MTU, bytes and KiB/s.

## Tests / limitations
```
python3 -m unittest discover -s tests -v
```
Host tests use synthetic image and mock BLE transport. No physical transfer, no GUI display test, no PlatformIO compile in this environment. Candidate binary built on user's PC with original signing keys; no compiled firmware is supplied. Normal production R09 refuses OTA if rollback is not configured. The actual bootloader must support rollback before public rollout. Transfer is full application image only, no bootloader/NVS writes. No automatic retry/resume. If MTU fails do not force an unconfirmed value. If only one device is not available, stop. Current sender is conservative stop-and-wait, not a measured maximum speed. APK integration and server V1.3 are deliberately deferred until this isolated test passes.
