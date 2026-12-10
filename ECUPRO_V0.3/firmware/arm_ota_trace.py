#!/usr/bin/env python3
"""Arm ECUPRO legacy OTA once and keep USB serial open for diagnostics.
No flashing, reboot, automatic re-arm, or further commands.
"""
import argparse
import datetime
import time
import serial

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('port', nargs='?', default='/dev/ttyACM0')
a = p.parse_args()
s = serial.Serial(port=None, baudrate=115200, timeout=0.2, write_timeout=2)
s.port = a.port
s.dtr = False
s.rts = False

def log(message):
    print(f'{datetime.datetime.now():%H:%M:%S.%f} {message}', flush=True)

try:
    with s:
        time.sleep(0.5)
        s.reset_input_buffer()
        log('TX: OTA_ARM')
        s.write(b'OTA_ARM\n')
        s.flush()
        deadline = time.monotonic() + 4
        armed = False
        buf = bytearray()
        while True:
            data = s.read(s.in_waiting or 1)
            if data:
                buf.extend(data)
                while b'\n' in buf:
                    raw, _, rest = buf.partition(b'\n')
                    buf = bytearray(rest)
                    line = raw.decode(errors='replace').strip()
                    if not line:
                        continue
                    log(line)
                    if not armed and line.startswith('OTA:'):
                        if line != 'OTA:ARMED_120S':
                            raise SystemExit('ARM refused; no automatic retry.')
                        armed = True
                        log('Open ECUPRO and start OTA. USB trace remains active; Ctrl+C after result.')
            if not armed and time.monotonic() >= deadline:
                raise SystemExit('ARM response timeout; no automatic retry.')
except KeyboardInterrupt:
    log('Trace stopped by operator.')
except serial.SerialException as e:
    raise SystemExit(f'Serial error: {e}')
