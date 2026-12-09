# ECUPRO Simulator S07 — Production / R09 activation

Based on the archived ECUPRO_Activation_R06_S06 simulator/gui.py, production.py and 116-profile JSON. The simulator calculations and Auto Test are unchanged; only S07 labels, a guard against connecting simulator USB while production is busy, and the new Production panel/protocol are changed. No scanner or simulator firmware included or modified. The existing scanner R09 (FW 0.9.0) is still bench-only; do not deploy or publish it.

## Run (Linux)
Extract ZIP and open the ECUPRO_Simulator_S07 directory. Close PlatformIO Serial Monitor (`Ctrl+C`) and any other programs using the scanner USB. Disconnect the scanner from the motorcycle ECU, close the phone APK, and keep stable USB power.

```
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r requirements.txt
python gui.py
```
If tkinter is unavailable on Ubuntu/Debian, install `python3-tk` (and `python3-venv` if needed). If using an existing GUI environment that already has pyserial and cryptography, simply run `python3 gui.py` there. Do not install with sudo pip. For serial permission issues check `ls -l /dev/ttyACM0` and the applicable serial access group. Use the scanner port in Production, not the simulator port.

## Activate scanner
1. Open **Production S07** tab; no need to Connect USB on the top simulator toolbar.
2. Select scanner USB port (e.g. /dev/ttyACM0) and click READ SN. It opens USB at 115200, reads GET_FW, GET_SN, GET_LOCK, VERIFY, ignores BLE log lines, and closes USB.
3. If `ACT:UNLOCKED / ACT:VALID`, it is already activated. Activate is disabled; no key required for reading or verifying.
4. If locked, the key path is selected automatically for the detected firmware. For R09 use `~/.ecupro-r09-keys/activation.pem` (the exact key used when generating ecupro_public_keys.h before building R09). If stored elsewhere, Browse to it. For R06/R07/R08 default is `~/.config/ecupro/activation.key` (32 raw bytes). Do not generate replacement keys. Do not select ota.pem or the server signing.pem. Keys stay on the production PC; never upload, send or share them.
5. Click ACTIVATE + REBOOT, confirm SN, keep USB connected. GUI checks the same SN and version, generates a signature or token locally, sends ACTIVATE once, requests reboot only after acknowledgement (or if valid license already saved), reconnects to the same port, and verifies GET_LOCK and VERIFY. It does not log the license or key. If USB port changes on reboot, select the new port and click VERIFY. If rejection/timeout, read status again before doing anything; do not automatically retry write commands.
6. Success is `ACT:UNLOCKED / ACT:VALID`. Close or leave Production idle before starting diagnostics; it releases its USB connection after each task.

Supported exact responses: R06-C3C, R07-C3C, R08-C3C (HMAC-SHA256), 0.9.0 (ECDSA P-256). Other firmware versions deliberately rejected until their protocol is checked. The scanner's ordinary BLE STATE: WAITING loop in R09 source runs only after activation::unlocked is true; still verify with READ SN.

## Testing
`python3 -m unittest discover -s tests -v`: nine mocked-serial/host tests (HMAC for 3 versions, ECDSA signature, activation and reboot, already active, rejection, changed SN, saved license pending reboot, unsupported FW, contradictory status). Python syntax check and Tk widget construction under Xvfb passed with 116 profiles. No physical USB scanner, actual reboot/re-enumeration, real ECU, or BLE OTA test was performed. pyserial is required on the production PC. No private keys in this ZIP.
