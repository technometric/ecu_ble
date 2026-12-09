"""Host-side R09 bench protocol. No automatic retries or downgrade."""
import asyncio, json, re, struct, time
from dataclasses import dataclass
from pathlib import Path
from cryptography.hazmat.primitives import serialization
from release import begin_packet
RX='6e400002-b5a3-f393-e0a9-e50e24dcca9e';TX='6e400003-b5a3-f393-e0a9-e50e24dcca9e';SVC='6e400001-b5a3-f393-e0a9-e50e24dcca9e'
@dataclass(frozen=True)
class Identity:
    sn:str;fw:str;lock:str;verify:str
    @property
    def valid(self):return self.lock=='ACT:UNLOCKED' and self.verify=='ACT:VALID'

def ask(s,cmd,predicate,timeout=3):
    s.reset_input_buffer();s.write((cmd+'\n').encode());s.flush();end=time.monotonic()+timeout
    while time.monotonic()<end:
        line=s.readline().decode('ascii','replace').strip()
        if predicate(line):return line
    raise RuntimeError('USB timeout: '+cmd)

def probe(s):
    sn=ask(s,'GET_SN',lambda x:x.startswith('ACT:SN:'))[7:]
    if not re.fullmatch(r'[0-9A-F]{12}',sn):raise RuntimeError('SN tidak valid')
    fw=ask(s,'GET_FW',lambda x:x.startswith('ACT:FW:'))[7:]
    lock=ask(s,'GET_LOCK',lambda x:x in ('ACT:LOCKED','ACT:UNLOCKED'))
    verify=ask(s,'VERIFY',lambda x:x in ('ACT:VALID','ACT:INVALID'))
    return Identity(sn,fw,lock,verify)

def open_usb(port):
    import serial, os
    s=serial.Serial();s.port=port;s.baudrate=115200;s.timeout=.15;s.write_timeout=2;s.dtr=False;s.rts=False
    if os.name=='posix':s.exclusive=True
    s.open();time.sleep(.5);return s

def candidate(image,ticket_path,public_path):
    b=Path(image).read_bytes();t=json.loads(Path(ticket_path).read_text());pub=serialization.load_der_public_key(Path(public_path).read_bytes())
    if t['version']!='0.9.1' or t['versionCode']!=9001:raise ValueError('Lab ini hanya untuk v0.9.0 → v0.9.1.')
    return b,begin_packet(b,t,pub)

class CommitUnknown(RuntimeError):pass

async def transfer(c,q,b,begin,mtu,progress,cancel=lambda:False):
    if not 118<=mtu<=247:raise RuntimeError('ATT MTU harus 118–247; cek log USB, jangan menebak MTU.')
    chunk=mtu-9;start=time.monotonic();offset=0;commit_sent=False
    async def exchange(packet,expected):
        if cancel() and not commit_sent:raise RuntimeError('Dibatalkan pengguna')
        await asyncio.wait_for(c.write_gatt_char(RX,packet,response=True),15)
        reply=await asyncio.wait_for(q.get(),30)
        if reply!=expected:raise RuntimeError(f'Expected {expected}; received {reply}')
    try:
        await exchange(begin,'!O:0')
        while offset<len(b):
            part=b[offset:offset+chunk];nxt=offset+len(part)
            await exchange(b'\xa5\x02'+struct.pack('<I',offset)+part,f'!O:{nxt}')
            offset=nxt;progress(offset,len(b),offset/max(time.monotonic()-start,.001))
        if cancel():raise RuntimeError('Dibatalkan sebelum commit')
        commit_sent=True
        await exchange(b'\xa5\x03','!O:BOOT')
    except Exception as e:
        if commit_sent:raise CommitUnknown('Hasil commit belum pasti; cek GET_FW dan VERIFY, jangan retry otomatis. '+str(e)) from e
        try:await asyncio.wait_for(c.write_gatt_char(RX,b'\xa5\x04',response=True),3)
        except Exception:pass
        raise

def read_mtu(s,timeout=4):
    end=time.monotonic()+timeout;mtu=None
    while time.monotonic()<end:
        line=s.readline().decode('ascii','replace').strip();m=re.fullmatch(r'\[BLE MTU\] (\d+)',line)
        if m:mtu=int(m[1]);break
    return mtu

async def run_ota(port,device,expected,image,ticket_path,public_path,log,progress,cancel):
    from bleak import BleakClient
    b,begin=candidate(image,ticket_path,public_path)
    with open_usb(port) as s:
        before=probe(s)
        if before!=expected or before.fw!='0.9.0' or not before.valid:raise RuntimeError('Scanner berubah, bukan v0.9.0, atau lisensi tidak valid; READ USB lagi.')
        if cancel():raise RuntimeError('Dibatalkan sebelum arm')
        status=ask(s,'OTA_STATUS',lambda x:x.startswith('OTA:'))
        if not status.startswith('OTA:IDLE '):raise RuntimeError('OTA tidak idle: '+status)
        log(status)
        arm=ask(s,'OTA_ARM',lambda x:x.startswith('OTA:'))
        if arm!='OTA:ARMED_120S':raise RuntimeError(arm+' — gunakan lab build pada scanner cadangan; jangan bypass production guard.')
        log(arm)
        commit_attempted=False
        try:
            async with BleakClient(device,timeout=20) as c:
                q=asyncio.Queue()
                def notify(_,data):
                    if data.startswith(b'!O:'):q.put_nowait(bytes(data).decode('ascii','replace'))
                await c.start_notify(TX,notify)
                observed=await asyncio.to_thread(read_mtu,s)
                mtu=observed if observed is not None else c.mtu_size
                mtu=min(247,mtu)
                log(f'ATT MTU {mtu} ({"USB log" if observed is not None else "BLE client"})')
                try:
                    await transfer(c,q,b,begin,mtu,progress,cancel)
                    commit_attempted=True
                    log('!O:BOOT diterima; belum SUCCESS, cek versi setelah reboot.')
                except CommitUnknown as e:
                    commit_attempted=True;log(str(e))
        except Exception as e:
            if commit_attempted:log('BLE terputus setelah commit: '+str(e))
            else:
                # USB arm expires/disconnect disarms; best-effort abort, never resend END.
                try:ask(s,'OTA_ABORT',lambda x:x=='OTA:ABORT',timeout=1)
                except Exception:pass
                raise
    # Native USB may disconnect during reboot; read only, never reissue commit.
    end=time.monotonic()+25;last='USB belum kembali'
    while time.monotonic()<end:
        await asyncio.sleep(.8)
        try:
            with open_usb(port) as s:after=probe(s)
        except Exception as e:last=str(e);continue
        if after.sn!=before.sn:raise RuntimeError('SN berbeda setelah reboot; hentikan.')
        if after.fw=='0.9.1' and after.valid:return after
        last=f'{after.fw}, {after.lock}, {after.verify}'
    raise RuntimeError('Belum terverifikasi setelah reboot: '+last+'; cek USB / recovery. Jangan retry otomatis.')

async def scan():
    from bleak import BleakScanner
    devices=await BleakScanner.discover(timeout=6,return_adv=True)
    return [(f'{d.name or a.local_name or "ECUPRO"} | {d.address}',d) for d,a in devices.values() if SVC in [u.lower() for u in a.service_uuids]]
