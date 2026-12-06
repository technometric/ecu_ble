# ECUPRO Diagnostic V0.4 — APK print update / firmware R03

Baseline Android V0.3. Firmware/src/main.cpp is byte-for-byte identical to the R03 file that passed initialization and detected K46-N01 (ECM ID 0101A10F01, Table 17) in the user's screenshot. No need to upload firmware again if already on R03.

## Build APK only

JDK 17, Android SDK 35, Gradle Wrapper 8.9; minSdk 23. Existing application ID `com.ecupro.diag` retained, versionCode 4. Run from the new folder:

```sh
cd android
bash setup.gradle
./gradlew assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

The wrapper script is unchanged from V0.3. Gradle retrieves `com.sunmi:printerlibrary:1.0.18` from Maven Central. If signing keys differ, Android may reject in-place installation. Do not uninstall automatically.

## Changes

- Table 17 temperature follows original ANALISPRO `processtabel17()` DEX branch: byte 13 if equal to byte 9, otherwise byte 9, minus 40. Removed incorrect flag that hid the converted temperature when duplicate bytes differed. Voltage mismatch handling remains conservative. Negative temperature is a decoded reading, not proof of sensor health.
- D1 BAS/SSW fallback and starter branch follow `processDataD1()` from original APK. Gear is hidden in Table 17 per `showSelectedLayouts17()`. Pump and fan are retained: original layout enables 19 fields including four highlights, although the first screenshots showed 17. Switch states are not independently verified; compare live against the original with controlled switch changes.
- Dashboard hides transport type and table number, preserves ECM name and ID, removes rpm unit from numeric highlight. Debug log still contains raw frames and selected table.
- PRINT captures current displayed values on UI thread (including nonvisible scrolled rows), with local date/time, ECM name/ID, LIVE/HOLD marker and DTC read status. Missing readings are marked `--`, not zeros. A snapshot is the latest available values, not a simultaneous measurement. It can be printed after Stop Live while connected.
- Internal SUNMI option uses official printer library binding; Bluetooth option uses paired classic/dual-mode device, secure RFCOMM SPP UUID and 32-column ESC/POS ASCII receipt. Pair the external printer in Android settings first. The picker may list other paired classic devices, so choose the actual printer. Some SUNMI V2 units expose InnerPrinter as a paired device; this can be tried if internal binding fails. No automatic print, no cutter command. Toast confirms data submission, not physical paper output. Internal printer service and SPP compatibility require hardware testing.
- DTC on R03 remains `!DTC_PENDING`; no reset, erase or write features. Report labels unread/unverified DTC accurately.

## Test on the same ECU

1. Install V0.4 over the existing APK. Leave R03 firmware unchanged.
2. Connect K46-N01, wait for auto detection, then Start Live. Compare temperature and switches against ANALISPRO; expected screenshot temperature was -30.0 C on the earlier bench, not a hardcoded value.
3. Stop Live and Print; choose internal SUNMI. Try external paired SPP printer if available. Check all rows, including those below the screen. Check print with missing values; report must not imply normal DTC status.
4. For Vario 125 repeat auto detection. Turn off bench ECU before changing hardware. Dynamic table mapping remains as in R03; Vario 125 not yet validated.
5. Debug: `adb logcat -s ECUPRO_TX:D ECUPRO_RX:D ECUPRO_PRINT:D`; serial firmware log remains R03.

## Validation

Pure Kotlin decoder, temperature mismatch, D1 fallback, receipt layout and ESC/POS framing tests passed; retry tests passed. XML parsed and `bash -n android/setup.gradle` passed. No complete APK build here (Android SDK absent), no printer hardware test. Firmware unchanged. Use only with a stationary bench ECU and correct automotive transceiver. No guarantee all ECU profiles or printer models work. Review rights to reference-derived database before distribution.

```sh
kotlinc android/app/src/main/java/com/ecupro/diag/{HondaDiag,ReceiptFormat}.kt tests/Test.kt -include-runtime -d /tmp/ecupro-v04-test.jar
java -jar /tmp/ecupro-v04-test.jar
kotlinc android/app/src/main/java/com/ecupro/diag/AutoRetry.kt tests/RetryTest.kt -include-runtime -d /tmp/ecupro-v04-retry.jar
java -jar /tmp/ecupro-v04-retry.jar
```
