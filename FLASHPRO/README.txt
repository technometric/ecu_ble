FLASHPRO V20 - large BIN storage fix (ESP32 classic 4 MiB)
Backup existing SPIFFS and firmware before partition migration. Disconnect ECU during ESP32 installation.
This project retains V19 ECU programming, live data, Bluetooth, and OTA handlers.
Install the entire project, or replace src/main.cpp, platformio.ini and partitions.csv together.
USB upload (not OTA) is required to install the changed partition table:
  pio run -e esp32dev -t clean
  pio run -e esp32dev -t upload --upload-port COM14
  pio device monitor -b 115200
Expected partition=917504. Actual total/used/free depend on SPIFFS metadata.
If mount fails after partition migration, or stale filesystem prevents capacity use,
back up existing filesystem, stop monitor, then explicitly initialize staging filesystem:
  pio run -e esp32dev -t uploadfs --upload-port COM14
WARNING: uploadfs overwrites SPIFFS contents. Do not use erase_flash (NVS/MAC risk).
No automatic format is performed by firmware. data/ contains only an empty .keep file.
Firmware image must fit within each 0x180000 OTA slot; full PlatformIO build not tested here.
Re-test INFO and upload BIN; optionally SH CHECK before WRITE. Hardware programming not validated.

USB trace for the original FLASHPRO APK

This firmware is the FLASHPRO 0.0.2.9 ESP32 Classic project. Use the
esp32dev board environment and pair FLASHPRO in Android as usual.
From the workspace root, open the USB–UART port at 115200 baud:

  pio device monitor -d FLASHPRO -e esp32dev -p /dev/ttyUSB0 -b 115200 --echo --filter log2file

Change the port to the one assigned to your ESP32 board. Enter TRACE ON
before opening Info ECU in the original APK. Start Live Diagnostic, stop
it, then perform the DTC actions you want to capture. Enter TRACE OFF.
PlatformIO's log2file filter saves the monitor session.

Each TRACE line has one JSON object with a sequence number and a
microsecond timestamp relative to boot.

  spp_rx        Diagnostic command from the original APK
  kline         ESP32 transmit and raw UART receive bytes in hex
  spp_tx        ESP32 reply JSON and local SPP queue byte counts
  capture_drop  Number of K-Line exchanges omitted after buffer overflow

K-Line rxHex can include the transmit echo. Empty rxHex means the UART
read window collected no bytes. commandSeq points to the triggering
command when available. The trace records UART bytes. A physical capture
is needed for the wake-up pulse and timing of each individual bus byte.
