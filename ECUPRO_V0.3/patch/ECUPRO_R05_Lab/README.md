# ECUPRO R05 Lab / APK V0.5 / simulator S01

Baseline: firmware R04; Android V0.4 with MainActivity V0.4.1 and HondaDiag V0.4.2. R05 adds read-only DTC only; polling unchanged. Keep working backups. No erase/write/reset/clear ECU. No flashing of included reference BINs.

## Install scanner
`cd ECUPRO_V0.5/android; bash setup.gradle; ./gradlew assembleDebug` then `adb install -r app/build/outputs/apk/debug/app-debug.apk`. Existing environment: replace app folder. Firmware: replace main.cpp from ECUPRO_V0.5/firmware/src, `pio run -t upload` in scanner project.

DTC sends five requests from original BIN (73/01,73/02,74/01,74/02,74/03), accepts exact 12-byte checksummed frames with leading payload 00. The report indicates incomplete/limited coverage; no claim all DTC are clear. DTC read stops live, user restarts manually. Codes are numeric pairs only (no model-specific descriptions yet). 73 versus 74 meanings not independently verified on actual hardware. For a known physical DTC compare scanner with original before using clinically/operationally. Do not disconnect sensors on a running vehicle just to induce faults.

## Simulator S01
Second ESP32, isolated TTL bench ONLY, disconnect scanner from K-line transceiver and vehicle first. Scanner TX17 -> simulator RX16; scanner RX16 <- simulator TX17; common GND, both 3.3V logic, independent USB power; never join outputs or connect to 12V. Scanner and sim must not be attached to actual ECU. This tests UART frame protocol, not the electrical K-line wakeup/transceiver/echo. Simulator ignores programming commands.

`cd simulator; pio run -t upload --upload-port /dev/ttyUSB1` (verify port). On Linux install `python3-tk` and pyserial (`python -m pip install pyserial` in a venv). Run `python gui.py`. Select simulator USB port and Connect USB; after boot select profile and table manually. Apply profile while scanner disconnected, then connect/restart scanner and open APK. Use Update live values during live polling. Table change requires Apply and reconnect scanner. DTC example 7-1,8-2 is synthetic. Clear input for no codes. GUI updates are on button click, not continuous; serial ack can block briefly. No physical ECU simulation validation yet.

## Profiles/BIN
105 profile rows from baseline, 102 unique IDs. profile_validation.csv checks exact profile strings against original DEX; table assignment unknown except two prior bench profiles. 80 original res/*.bin copied byte-for-byte into APK assets/reference_bins, catalog has SHA256, exact original path, length, original resource name/ID extracted from resources.arsc (80/80), null profile mapping. All 105 profile names matched exact DEX string pool entries; this does not independently verify each ID/name pairing. Four zero length. No verified BIN-to-ECM association or authenticity; do not flash. No original classes.dex/native library transplanted; original APK has no lib/ entries. Existing decoder table mappings in decoder_mapping.csv are from baseline code, not newly proven against all physical ECUs. Table 16 uses AP1/AP2/TP1/TP2, 10/11/13 use IAT/MAP, 17 ECT fallback. Injection duration scaling and units remain uncertain. Simulator generates frames using same decoder assumptions: passing tests validates implementation consistency, not real protocol or per-model mapping.

## Tests
TestLab.kt with HondaDiag.kt and DtcDiag.kt uses simulator/fixtures.hex; checks primary, aux, ID and DTC pages plus bad checksums. Android SDK/PlatformIO and physical boards not tested here. For personal authorized reference only; verify license before redistribution of original BIN assets.
