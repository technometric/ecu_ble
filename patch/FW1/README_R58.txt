FLASHPRO / EAZYPROFLASH R58 - Ignition timeout
Base: R57 IMMO Contract. Replace only src/main.cpp in the original project. Preserve sdkconfig, platformio.ini, signing keys, uploader, partitions and hardware wiring.

Each FI ignition-on window and OBD2 CAN initial connection window: 30000 ms, using unsigned millis subtraction. Validated response before the deadline advances the existing workflow; no wait until timeout. FI first and second ignition windows are independent. Existing 5000 ms OFF interval is unchanged (starts at prompt, not physical ignition detection). Duplicate connect during the same wait does not extend deadline.

FI generic timeout: ymh_connect_result ok=false plus ymh_connect_failed. DIAG timeout: error + ymh_diag_failed + ymh_disconnected. CO probe timeout: ymh_co_result ok=false + ymh_co_failed + ymh_disconnected. OBD2 timeout: obd2_connect_result ok=false. Cleanup stops polling and releases transport. Existing cancel/disconnect paths retained. Small scheduling/transport latency possible.

APK original classes2.dex inspection: yamahaConnect(), obd2Connect(), YmhConnectThen, OBD2Screen and dialog functions did not reveal a dedicated ignition timeout. parseAndEmit maps ymh_connect_failed to YmhConnected(false); handleEvent sets FAILED. ContentFailed has CONNECT GAGAL and ECU tidak merespons (timeout). OBD2 uses Obd2ConnectResult. APK runtime not verified. A failure screen may remain until dismissed. No APK change.

Test results: R58_test_results.txt. test_r58.py extracts actual timeout and tick functions, stubs transport/JSON/hardware, builds via g++ and tests state logic. It does not compile the full Arduino/ESP32 firmware. Original R57 prefix compared before OBD region; no key or security config included. Existing CO, IMMO and clear-DTC limitations retained. No new ECU commands.

Hardware test: ignition OFF, open each menu, verify timeout at about 30 seconds and return to menu; repeat with ignition ON after 5-10 seconds, verify valid ACK closes/advances initial connection; DIAG second ignition window independently 30 seconds. No engine start needed.
