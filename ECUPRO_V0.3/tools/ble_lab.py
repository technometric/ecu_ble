#!/usr/bin/env python3
"""Bench sender. Requires Bleak; never connect to a motor during OTA."""
import argparse, asyncio, json, struct, time
from pathlib import Path
from cryptography.hazmat.primitives import serialization
from release import begin_packet
RX='6e400002-b5a3-f393-e0a9-e50e24dcca9e'; TX='6e400003-b5a3-f393-e0a9-e50e24dcca9e'
async def run(a):
    from bleak import BleakClient
    b=a.image.read_bytes(); t=json.loads(a.ticket.read_text());pub=serialization.load_der_public_key(a.public.read_bytes());begin=begin_packet(b,t,pub)
    q=asyncio.Queue();start=time.monotonic()
    async with BleakClient(a.address,timeout=20) as c:
        def rx(_,data):
            if data.startswith(b'!O:'):q.put_nowait(bytes(data).decode('ascii'))
        await c.start_notify(TX,rx)
        async def exchange(packet,expected):
            await asyncio.wait_for(c.write_gatt_char(RX,packet,response=True),20)
            reply=await asyncio.wait_for(q.get(),30)
            if reply!=expected:raise RuntimeError(f'Expected {expected}, received {reply}')
        # BlueZ can report 23 even when negotiated larger; explicit --mtu must be confirmed on scanner USB log.
        mtu=a.mtu or c.mtu_size
        if not 118<=mtu<=247:raise RuntimeError('Need confirmed ATT MTU 118..247; inspect scanner USB log')
        chunk=min(mtu-3-6,238)
        try:
            await exchange(begin,'!O:0');offset=0;last=0
            while offset<len(b):
                part=b[offset:offset+chunk];nxt=offset+len(part)
                await exchange(b'\xa5\x02'+struct.pack('<I',offset)+part,f'!O:{nxt}');offset=nxt
                if offset-last>=16384 or offset==len(b):print(f'{offset}/{len(b)} ({offset/len(b):.0%}) {offset/max(time.monotonic()-start,.001)/1024:.1f} KiB/s',flush=True);last=offset
            await exchange(b'\xa5\x03','!O:BOOT');print('Image verified and boot requested. Verify version/activation after reconnect; not yet SUCCESS.')
        except Exception:
            try:await c.write_gatt_char(RX,b'\xa5\x04',response=True)
            except Exception:pass
            raise
async def main():
    p=argparse.ArgumentParser();p.add_argument('address');p.add_argument('image',type=Path);p.add_argument('ticket',type=Path);p.add_argument('public',type=Path);p.add_argument('--mtu',type=int);a=p.parse_args();await run(a)
if __name__=='__main__':asyncio.run(main())
