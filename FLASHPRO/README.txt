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
