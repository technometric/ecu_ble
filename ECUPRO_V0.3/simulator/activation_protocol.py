"""USB activation protocol, matching archived R06/R07/R08 and R09 headers."""
import hashlib, hmac, re, time
from dataclasses import dataclass
from pathlib import Path

LEGACY={'R06-C3C','R07-C3C','R08-C3C'}
# Activation V2 protocol retained by the R10/R11 OTA releases.
# Keep explicit compatibility checks for future protocol changes.
R09={'0.9.0','0.9.3','0.9.4','0.9.5','0.9.6'}
DEFAULT_LEGACY=Path.home()/'.config/ecupro/activation.key'
DEFAULT_ECDSA=Path.home()/'.ecupro-r09-keys/activation.pem'

def algorithm(fw):
    if fw in LEGACY:return 'HMAC-SHA256'
    if fw in R09:return 'ECDSA P-256'
    raise ValueError('Firmware belum didukung: '+fw)

def license_for(fw,sn,key_path):
    if not re.fullmatch('[0-9A-F]{12}',sn):raise ValueError('SN tidak valid')
    mode=algorithm(fw)
    key=Path(key_path).expanduser().read_bytes()
    if mode=='HMAC-SHA256':
        if len(key)!=32:raise ValueError('Key HMAC harus 32 byte')
        return hmac.new(key,('ECUPRO:V1:'+sn).encode('ascii'),hashlib.sha256).hexdigest().upper()
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    k=serialization.load_pem_private_key(key,password=None)
    if not isinstance(k,ec.EllipticCurvePrivateKey) or not isinstance(k.curve,ec.SECP256R1):raise ValueError('Key aktivasi harus ECDSA P-256')
    return k.sign(('ECUPRO:ACT:V2:ECUPRO-C3:'+sn).encode('ascii'),ec.ECDSA(hashes.SHA256())).hex()

@dataclass(frozen=True)
class Identity:
    fw:str
    sn:str
    lock:str
    verification:str
    @property
    def valid(self):return self.lock=='ACT:UNLOCKED' and self.verification=='ACT:VALID'

class ProtocolError(RuntimeError):pass

def ask(s,cmd,accept,timeout=3):
    # Drain old output before each request; ignore diagnostic and unsolicited BLE logs.
    s.reset_input_buffer();s.write((cmd+'\n').encode('ascii'));s.flush()
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        line=s.readline().decode('ascii','replace').strip()
        if accept(line):return line
    raise ProtocolError('Tidak ada respons '+cmd.split()[0]+'; cek port scanner, tutup serial monitor, baud 115200.')

def probe(s):
    fw=ask(s,'GET_FW',lambda x:x.startswith('ACT:FW:'))[7:]
    algorithm(fw)
    sn=ask(s,'GET_SN',lambda x:x.startswith('ACT:SN:'))[7:]
    if not re.fullmatch('[0-9A-F]{12}',sn):raise ProtocolError('SN tidak valid')
    lock=ask(s,'GET_LOCK',lambda x:x in ('ACT:LOCKED','ACT:UNLOCKED'))
    verify=ask(s,'VERIFY',lambda x:x in ('ACT:VALID','ACT:INVALID'))
    return Identity(fw,sn,lock,verify)

def open_usb(port):
    import serial, os
    s=serial.Serial();s.port=port;s.baudrate=115200;s.timeout=.2;s.write_timeout=2;s.dtr=False;s.rts=False
    if os.name=='posix':s.exclusive=True
    s.open();time.sleep(.6);return s

def perform(port,mode,expected=None,key_path=None,opener=open_usb,progress=lambda _:None,pause=time.sleep,reconnect_seconds=20):
    with opener(port) as s:
        progress('Membaca firmware, SN dan status…');current=probe(s)
        if mode in ('read','verify'):return current
        if mode!='activate':raise ValueError('Mode tidak dikenal')
        if expected is None or (current.fw,current.sn)!=(expected.fw,expected.sn):raise ProtocolError('Scanner berubah; Read SN lagi')
        if current.valid:return current
        if current.lock=='ACT:UNLOCKED':raise ProtocolError('Status UNLOCKED tetapi lisensi INVALID; hentikan, periksa firmware/NVS')
        if current.verification=='ACT:VALID':
            progress('Lisensi sudah tersimpan; reboot saja…')
        else:
            progress('Membuat lisensi lokal…');token=license_for(current.fw,current.sn,key_path)
            progress('Mengirim lisensi…')
            result=ask(s,'ACTIVATE '+token,lambda x:x in ('ACT:SAVED_REBOOT_REQUIRED','ACT:REJECTED','ACT:ALREADY_ACTIVE'))
            if result!='ACT:SAVED_REBOOT_REQUIRED':raise ProtocolError('Aktivasi tidak dikonfirmasi: '+result+'; Read SN lagi. Cek key dari build firmware.')
        progress('Reboot scanner…');s.write(b'REBOOT\n');s.flush();pause(.4)
    # No retry of state-changing commands; reconnect and read only.
    end=time.monotonic()+reconnect_seconds
    last='Port belum tersedia'
    progress('Menunggu USB reconnect dan verifikasi…')
    while time.monotonic()<end:
        try:
            with opener(port) as s:
                result=probe(s)
        except (OSError,ProtocolError) as exc:
            last=str(exc);pause(.5);continue
        if (result.fw,result.sn)!=(current.fw,current.sn):raise ProtocolError('Perangkat berbeda setelah reboot')
        if result.valid:return result
        last=result.lock+' / '+result.verification;pause(.5)
    raise ProtocolError('Aktivasi belum terverifikasi setelah reboot: '+last+'; refresh port dan Verify. Jangan ulang aktivasi otomatis.')
