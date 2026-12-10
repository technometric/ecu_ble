# ECUPRO FW 0.9.5 R11 + APK 0.6.6 — signed BLE Delta OTA (lab)

Baseline: R10 v0.9.4, APK 0.6.5 (0.6.4 source + Gradle version fix), Server 1.3.0. **No server change, no new keys, no new .env, no base re-upload** if 0.9.4 was already archived by Server V1.3. Existing EDP1 ticket/COPY/DATA protocol unchanged. This patch is not a production qualification.

## Apply once (root containing android/ and firmware/)

```
python3 apply_v095.py /home/rnd/Documents/PlatformIO/Projects/ecu_ble/ECUPRO_V0.3
```

The installer checks previous source hashes, backs up the changed files in `.ecupro-backups`, bumps only the official version header and Gradle version, and preserves the shared `.env`, signing keys, assets, DTC database, PlatformIO environment, and existing build/upload scripts. If local source differs, it stops before any write; do not force overwrite. Keep backups out of Git. Use the already-fixed automatic `build-apk.sh` and shared-env `release-fw.js`.

## Migration, one last USB ARM

1. Build and upload APK (from Android root):

```
bash build-apk.sh "Signed BLE Delta OTA"
```

Publish v0.6.6 in admin and update the test phone. Connect normally to v0.9.4 first to cache the actual version for legacy USB maintenance mode.

2. From firmware root, build and upload v0.9.5 (server already has exact base 0.9.4):

```
BASE_VERSION=0.9.4 MIN_APK_CODE=66 bash build-fw.sh
```

Publish FW 0.9.5 after APK 0.6.6. Do not USB flash 0.9.5 for this migration. Use a spare scanner, disconnect ECU, keep stable power, close app/serial monitor, then `python3 arm_ota.py /dev/ttyACM0`. Open APK within 120 seconds and update normally. The *running* v0.9.4 still requires USB ARM; the new firmware cannot change that before it boots.

## Prove remote-only OTA

After confirming FW 0.9.5, a subsequent signed target (for example version-only 0.9.6) is required to test no-USB ARM. Edit just `firmware/include/ecupro_version.h` to `ECUPRO_FW_VERSION "0.9.6"` and `ECUPRO_FW_CODE 9006u`, then from firmware root run `BASE_VERSION=0.9.5 MIN_APK_CODE=66 bash build-fw.sh`. Publish. With the scanner disconnected from ECU but powered, open APK, wait for fresh FW v0.9.5, bell > Update FW. Do not arm via USB. Check new version after reconnect. If failed or commit uncertain, inspect version first; no automatic retry. Do not overwrite any previously archived BIN.

## Guards / limits

- The first signed delta BEGIN (opcode 5) is the authorization for remote OTA; there is no unauthenticated ASCII ARM command. No remote full-image BEGIN. Signature verifies the release, not the identity of the BLE client: someone nearby possessing a valid published patch could initiate that approved update on an idle scanner. BLE access authentication/pairing hardening is not implemented here.
- Firmware admits remote begin only when activation passed, connection subscribed, no diagnostic ready/live/queued commands, rollback configuration reported active, and running slot reports `ESP_OTA_IMG_VALID`. USB lab override cannot bypass these remote gates. Signature, monotonic target version, exact running base hash, target slot bounds, reconstructed SHA256, flash readback and ESP OTA image validation remain required before boot selection. Physical DLC removal is a user prerequisite; idle flags cannot prove unplugging. Stop diagnostics and disconnect ECU before every test.
- APK pauses AUTO before the remote transfer and waits for outstanding diagnostic and GATT writes to complete (up to 14 s); never uses cached version for remote start. Legacy migration retains prior USB flow. Popup still requires fresh version from same BLE address after reconnect, not independent factory SN check.
- `!O:ERR:BASE_STATE`: running slot not VALID (possible after a USB-only initial install). Inspect bootloader and OTA metadata; no bypass or forced mark-valid. `!O:ERR:ROLLBACK`: rollback not configured; do not enable lab override for remote. Existing USB bench path remains available for testing/recovery only.
- `!O:ERR:DIAG_BUSY`: stop diagnosis, unplug ECU, wait for idle. No automatic retry. Remote availability is not proof rollback works on hardware; power-loss, bad image, reboot and rollback testing are still required before deployment. Existing boot self-test checks activation and BLE advertising, not comprehensive hardware function.

## Tests actually run

- `python tests/native/run.py`: real OTA header against simulated flash and OpenSSL-backed crypto; rollback enabled and disabled/lab override variants. Busy, unarmed data, invalid base state, signature, wrong base hash, abort, valid reconstruction, range, digest, readback, commit tests passed. Full main.cpp ESP32 compilation not run (PlatformIO not installed here).
- `tests/test_apply.py` with prior baseline directories: version bump, backups, idempotence, preservation of shared env/key/assets/auto build wrapper, refuse changed source. Passed.
- Kotlin JVM `AutoRetryTest.kt`: in-flight/timeout/cancel transitions passed. Full Android build and GATT hardware not tested.
- ZIP integrity checked. Actual local user repo/keys/BINs not modified here.
