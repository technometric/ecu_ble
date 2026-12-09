#!/usr/bin/env python3
"""Bench only. Power from USB, ECU unplugged, close APK / serial monitor before running."""
import argparse,time,serial
p=argparse.ArgumentParser(description=__doc__);p.add_argument('port',nargs='?',default='/dev/ttyACM0');a=p.parse_args()
s=serial.Serial(port=None,baudrate=115200,timeout=.2,write_timeout=2);s.port=a.port;s.dtr=False;s.rts=False
with s:
    time.sleep(.5);s.reset_input_buffer();s.write(b'OTA_ARM\n');s.flush();end=time.monotonic()+4
    while time.monotonic()<end:
        line=s.readline().decode(errors='replace').strip()
        if line.startswith('OTA:'):
            print(line)
            if line=='OTA:ARMED_120S':print('Open ECUPRO v0.6.4 now; start OTA within 120 s.');raise SystemExit(0)
            raise SystemExit(1)
    raise SystemExit('USB timeout; do not retry automatically; check scanner.')
