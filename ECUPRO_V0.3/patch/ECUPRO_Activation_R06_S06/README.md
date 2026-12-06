# ECUPRO R06-C3C + Simulator S06 — internal production

Baseline: scanner R05-C3C; GUI S05, profile database 116. APK V0.5.4 and ECU simulator S02 unchanged.

## Setup on Linux production PC

1. Extract ZIP; open terminal in extracted root. Run `python3 setup_key.py` once. It creates a random SHA256-derived 32-byte HMAC key in `~/.config/ecupro/activation.key` and generates `scanner/include/activation_key.h`. Keep a private offline backup of the key. Re-running reuses the key. Never distribute the key, header, or production tool. A different key invalidates existing tokens.
2. Connect scanner ESP32-C3 USB, not ECU simulator. `cd scanner` then `pio run -e esp32c3_usb` and `pio run -e esp32c3_usb -t upload --upload-port /dev/ttyACM0` (adjust port; for UART bridge use `esp32c3`). Close serial monitor first. Do not erase flash unnecessarily. No eFuse modifications are performed.
3. From extracted root: `python3 simulator/gui.py` (requires Tkinter and pyserial; Ubuntu packages `python3-tk python3-serial`). In Production tab choose scanner port, Read SN, Generate token, Activate + reboot. If port changes during reboot, select new port then Verify. Normal simulator USB selection remains separate; do not open same port in both panels. Do not connect scanner to a real vehicle while provisioning.
4. Verify must return `ACT:UNLOCKED / ACT:VALID`. Power-cycle and verify again. Connect APK via BLE only after activation.

## Test checklist (physical board required)
- New/erased NVS: GET_LOCK LOCKED, VERIFY INVALID; no BLE advertisement or K-line requests even if serial AUTO is sent.
- Valid activation: reboot, verify VALID and UNLOCKED; diagnostic and DTC read-only regression.
- Power cycle: remains unlocked. Upload update with same key and preserved NVS: remains unlocked.
- Second unactivated board: token for first board rejected. Copying NVS to second board should not unlock it.
- Wrong token on locked board: rejected; remains locked after reboot.

## Protocol
USB serial 115200, newline-terminated. GET_SN, GET_FW, GET_LOCK, VERIFY, ACTIVATE followed by 64 HEX characters, REBOOT. Responses prefixed ACT:. SN is factory eFuse MAC in canonical byte order, uppercase without colons. Token = HMAC-SHA256(key, ASCII `ECUPRO:V1:` + SN). NVS namespace ecupro_act, key token, binary 32 bytes. Valid token required at every boot; activation takes effect only after reboot. No expiry or remote revocation.

## Security boundary
This is a basic anti-copy license, not tamper-proof protection. Shared HMAC key is present in compiled firmware, even though it is SHA-derived. Without Secure Boot and Flash Encryption an adversary can extract key or patch the lock. No eFuse changes included; plan secure boot and encrypted flash separately on sacrificial hardware. Prefer asymmetric signatures for production where possible. Do not give the workshop the production GUI, key, generated header or firmware build artifacts. Lending an activated unit does not restrict its use or prevent someone retaining it. This design does not protect against physical theft.

## Verification performed
Python syntax, Tkinter startup under Xvfb, token length and different SN test. Firmware build/upload and serial exchange not tested in this environment (PlatformIO and pyserial unavailable). No actual scanner attached.
