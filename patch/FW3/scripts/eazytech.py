"""EAZYTECH ESP32 Classic security tooling. Explicit provision only; build never writes hardware."""
import argparse, hashlib, json, os, re, secrets, struct, subprocess, sys, tempfile
from pathlib import Path
from datetime import datetime
ROOT=Path(__file__).resolve().parents[1]
BUILD=ROOT/'.pio/build/esp32dev'
KEYS=ROOT/'keys'
SIGN=KEYS/'eazytech_private.pem'
MARK=KEYS/'developer.sha256'
FLASH_SIZE=0x400000
TABLE=0x10000
PARTS={'nvs':(0x11000,0x5000),'otadata':(0x16000,0x2000),'app0':(0x20000,0x180000),'app1':(0x1a0000,0x180000),'spiffs':(0x320000,0xd0000),'coredump':(0x3f0000,0x10000)}

def die(s): raise RuntimeError(s)
def sha(b): return hashlib.sha256(b).hexdigest()
def run(args, capture=False):
    args=[str(a) for a in args]
    p=subprocess.run(args,cwd=ROOT,check=True,stdout=subprocess.PIPE if capture else None,stderr=subprocess.STDOUT if capture else None,text=True,encoding='utf-8',errors='replace')
    return p.stdout if capture else ''
def secpython():
    x=os.environ.get('EAZYTECH_SECPY')
    p=Path(x) if x else Path(os.environ.get('LOCALAPPDATA',''))/'FLASHPRO-security-tools/esptool451/Scripts/python.exe'
    if not p.is_file(): die('Run INSTALL_TOOLS.bat or set EAZYTECH_SECPY to the isolated Python executable.')
    return p
def cli(module,*args,capture=False):
    return run([secpython(),'-c',f'import {module}; {module}.main()',*args],capture=capture)
def tool(port,*args,capture=False,after='no_reset'):
    return cli('esptool','--chip','esp32','--port',port,'--baud','460800','--after',after,*args,capture=capture)
def fuse(port,*args,capture=False): return cli('espefuse','--chip','esp32','--port',port,*args,capture=capture)
def secure(*args): return cli('espsecure',*args)
def identity():
    if not SIGN.is_file() or not MARK.is_file(): die('Developer key or identity marker missing. Restore original keys; never regenerate for locked units.')
    if sha(SIGN.read_bytes())!=MARK.read_text().strip(): die('Developer key does not match identity marker.')
def init():
    KEYS.mkdir(exist_ok=True)
    if SIGN.exists() or MARK.exists() or (KEYS/'devices').exists():
        identity(); print('[OK] Existing EAZYTECH signing key retained'); return
    if input('Create NEW EAZYTECH developer identity? Type NEW EAZYTECH: ').strip()!='NEW EAZYTECH': die('Cancelled')
    secure('generate_signing_key','--version','2',SIGN)
    MARK.write_text(sha(SIGN.read_bytes())+'\n')
    print('[OK] Back up the keys folder privately before provisioning.')
def verify_image(a):
    with tempfile.TemporaryDirectory() as td:
        public=Path(td)/'public.pem'
        run([secpython(),'-c', 'from pathlib import Path; import sys; from cryptography.hazmat.primitives import serialization as s; k=s.load_pem_private_key(Path(sys.argv[1]).read_bytes(),password=None); Path(sys.argv[2]).write_bytes(k.public_key().public_bytes(s.Encoding.PEM,s.PublicFormat.SubjectPublicKeyInfo))',SIGN,public])
        secure('verify_signature','--version','2','--keyfile',public,a)
def configs():
    p=ROOT/'sdkconfig.esp32dev'
    if not p.is_file(): p=ROOT/'sdkconfig'
    if not p.is_file(): die('Generated sdkconfig missing; build first.')
    v=dict(re.findall(r'^(CONFIG_\w+)=(.*)$',p.read_text(encoding='utf-8'),re.M))
    required={'CONFIG_SECURE_BOOT':'y','CONFIG_SECURE_BOOT_V2_ENABLED':'y','CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES':'y','CONFIG_SECURE_FLASH_ENC_ENABLED':'y','CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE':'y','CONFIG_SECURE_INSECURE_ALLOW_DL_MODE':'y','CONFIG_PARTITION_TABLE_OFFSET':'0x10000','CONFIG_ESPTOOLPY_FLASHSIZE_4MB':'y','CONFIG_BT_CLASSIC_ENABLED':'y','CONFIG_BT_SPP_ENABLED':'y'}
    for k,val in required.items():
        if v.get(k)!=val: die(f'Unsafe or incompatible build config {k}: expected {val}, got {v.get(k)}')
    for k in ['CONFIG_SECURE_DISABLE_ROM_DL_MODE','CONFIG_SECURE_BOOT_INSECURE','CONFIG_NVS_ENCRYPTION','CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE']:
        if v.get(k)=='y': die('Unexpected config: '+k)
    if v.get('CONFIG_SECURE_BOOT_SIGNING_KEY','').strip('"').replace('\\','/')!='keys/eazytech_private.pem': die('Signing key config mismatch')
    if v.get('CONFIG_ESP_COREDUMP_ENABLE_TO_NONE')!='y': die('Core dumps must be disabled.')
def parse_table(b):
    result={}
    for i in range(0,len(b)-31,32):
        magic,typ,sub,offset,size,label,flags=struct.unpack_from('<HBBII16sI',b,i)
        if magic==0xEBEB or magic==0xFFFF: break
        if magic!=0x50AA: die('Bad partition table magic')
        name=label.split(b'\0')[0].decode('ascii')
        if name in result or offset+size>FLASH_SIZE: die('Invalid partition table')
        result[name]=(offset,size)
    return result
def pick(*paths):
    for p in paths:
        if p.is_file(): return p
    die('Missing build artifact: '+str(paths[0]))
def artifacts(full=True, app=None):
    identity(); configs()
    a=Path(app).resolve() if app else BUILD/'firmware.bin'
    if not a.is_file() or not (0<a.stat().st_size<=PARTS['app0'][1]) or a.stat().st_size%4096: die('Invalid signed application size')
    verify_image(a)
    b=pick(BUILD/'bootloader.bin',BUILD/'bootloader/bootloader.bin')
    t=pick(BUILD/'partitions.bin',BUILD/'partition_table/partition-table.bin')
    if parse_table(t.read_bytes())!=PARTS: die('Unexpected partition table; do not flash')
    if b.stat().st_size>TABLE-0x1000 or b.stat().st_size%4096: die('Signed bootloader size exceeds allocated space or is unaligned')
    verify_image(b)
    fs=BUILD/'spiffs.bin'
    if full and (not fs.is_file() or fs.stat().st_size!=PARTS['spiffs'][1]): die('SPIFFS image absent or wrong size')
    return a,b,t,fs

def summary(port):
    # Text output from the already tested esptool 4.5.1. Never print the complete summary (may include secrets).
    text=fuse(port,'summary',capture=True)
    fields={}
    for m in re.finditer(r'^([A-Z0-9_]+) \([^\n]+?\):[^=]*=\s*([^\r\n]+)',text,re.M):
        fields[m[1]]=m[2].strip()
    return fields
def val(f,k):
    if k not in f: die('Missing eFuse '+k)
    return f[k].split()[0]
def zero(f,k): return val(f,k) in ('0','0x0','False')
def one(f,k): return val(f,k) in ('1','True','0x1')
def block_blank(f,k):
    x=f.get(k,''); return bool(re.fullmatch(r'(?:00\s+){31}00\s+R/W\s*',x))
def chip(port):
    out=tool(port,'chip_id',capture=True)
    m=re.search(r'Chip is ESP32-D0WD-V3 \(revision v3\.[0-9]+\)',out)
    mac=re.search(r'MAC:\s*([0-9a-f:]{17})',out,re.I)
    if not m or not mac: die('Expected ESP32-D0WD-V3 rev 3.x and MAC.')
    fl=tool(port,'flash_id',capture=True)
    if 'Detected flash size: 4MB' not in fl: die('Expected physical 4MB flash')
    return mac[1].replace(':','').upper()
def record(mac): return KEYS/'devices'/mac

def blank(f):
    for k in ['FLASH_CRYPT_CNT','FLASH_CRYPT_CONFIG','ABS_DONE_0','ABS_DONE_1','JTAG_DISABLE','DISABLE_DL_ENCRYPT','DISABLE_DL_DECRYPT','DISABLE_DL_CACHE','UART_DOWNLOAD_DIS','RD_DIS','WR_DIS']:
        if not zero(f,k): die('Not a blank security configuration: '+k)
    if not block_blank(f,'BLOCK1') or not block_blank(f,'BLOCK2'): die('Key blocks not empty/writable; stop.')
def locked(f):
    n=int(val(f,'FLASH_CRYPT_CNT'),0)
    if bin(n).count('1')%2!=1 or ' R/-' not in f['FLASH_CRYPT_CNT']: die('Flash encryption not active and write-protected (expected R/-).')
    if val(f,'FLASH_CRYPT_CONFIG') not in ('15','0xf','0xF'): die('Wrong FLASH_CRYPT_CONFIG')
    for k in ['ABS_DONE_1','JTAG_DISABLE','DISABLE_DL_ENCRYPT','DISABLE_DL_DECRYPT','DISABLE_DL_CACHE']:
        if not one(f,k): die('Protection not enabled: '+k)
    for k in ['UART_DOWNLOAD_DIS','ABS_DONE_0']:
        if not zero(f,k): die('Unexpected protection: '+k)
    # The actual key is not read here. The encrypted bootloader is checked independently.
def encrypt(key,address,src,dst):
    secure('encrypt_flash_data','--keyfile',key,'--address',hex(address),'--output',dst,src)
def write(port,pairs,force=False,after='hard_reset'):
    args=['write_flash','--flash_mode','keep','--flash_freq','keep','--flash_size','keep']
    if force: args+=['--force']
    for a,p in pairs: args += [hex(a),str(p)]
    tool(port,*args,after=after)
def backup(port,mac):
    d=ROOT/'backups';d.mkdir(exist_ok=True)
    p=d/(mac+'_'+datetime.now().strftime('%Y%m%d_%H%M%S_%f')+'.bin')
    tool(port,'read_flash','0','0x400000',p)
    if p.stat().st_size!=FLASH_SIZE: die('Backup incomplete')
    print('[OK] Full raw backup:',p,'SHA256:',sha(p.read_bytes()))
    print('Reset ESP32 manually after backup if it stays in download mode.')
    return p

def provision(port):
    a,b,t,fs=artifacts(); mac=chip(port); blank(summary(port))
    d=record(mac)
    if d.exists(): die('Device record already exists; do not retry provisioning blindly.')
    print('ONE-TIME PERMANENT ACTION. Erases ESP32 flash, NVS and SPIFFS. Disconnect ECU and use stable power.')
    print('Device factory MAC:',mac,'Port:',port)
    if input('Type LOCK '+mac+' to authorize permanent provisioning: ').strip()!='LOCK '+mac: die('Cancelled')
    backup(port,mac)
    d.mkdir(parents=True)
    key=d/'flash_key.bin'
    with key.open('xb') as out: out.write(secrets.token_bytes(32))
    with tempfile.TemporaryDirectory() as td:
        td=Path(td); eb=td/'boot.enc'; et=td/'table.enc'
        encrypt(key,0x1000,b,eb); encrypt(key,TABLE,t,et)
        rec={'mac':mac,'key_sha256':sha(key.read_bytes()),'developer_sha256':MARK.read_text().strip(),'boot_prefix_sha256':sha(eb.read_bytes()[:4096]),'table_sha256':sha(et.read_bytes()),'table_length':et.stat().st_size}
    (d/'record.json').write_text(json.dumps(rec,indent=2))
    # Key is backed up before the irreversible operation. Bootloader enables the other security fuses on first boot.
    print('Back up keys/devices/'+mac+' to secure offline storage NOW.')
    if input('Type KEY BACKED UP: ').strip()!='KEY BACKED UP': die('Cancelled; record reserved, no fuse burned.')
    if chip(port)!=mac: die('Device changed')
    blank(summary(port))
    # The vendor tool independently prompts for approval of burn_key.
    fuse(port,'burn_key','flash_encryption',key)
    tool(port,'erase_flash')
    write(port,[(0x1000,b),(TABLE,t),(PARTS['app0'][0],a),(PARTS['spiffs'][0],fs)])
    print('First boot will irreversibly activate security and encrypt flash. Do not disconnect power. Observe serial boot output before running CHECK_LOCK.bat.')

def check_device(port):
    identity();mac=chip(port);locked(summary(port));d=record(mac)
    if not d.is_dir(): die('No stored key/record for this MAC; restore the original device keys.')
    r=json.loads((d/'record.json').read_text());key=d/'flash_key.bin'
    if r['mac']!=mac or r['developer_sha256']!=MARK.read_text().strip() or key.stat().st_size!=32 or sha(key.read_bytes())!=r['key_sha256']: die('Device record/key mismatch')
    with tempfile.TemporaryDirectory() as td:
        td=Path(td); b=td/'boot.raw';t=td/'table.raw'
        tool(port,'read_flash','0x1000','0x1000',b)
        tool(port,'read_flash',hex(TABLE),hex(r['table_length']),t)
        if sha(b.read_bytes())!=r['boot_prefix_sha256'] or sha(t.read_bytes())!=r['table_sha256']: die('Encrypted bootloader/table do not match original provisioned unit; no write.')
    print('[OK] EAZYTECH protected unit',mac)
    print('Reset ESP32 manually after check if not proceeding to update.')
    return key

def update(port,app=None):
    a,b,t,fs=artifacts(False,app);key=check_device(port)
    # Preserve bootloader, table, NVS, SPIFFS and otadata. Both OTA slots receive same version so existing selection remains usable.
    with tempfile.TemporaryDirectory() as td:
        td=Path(td); pairs=[]
        for name in ('app0','app1'):
            addr=PARTS[name][0];dst=td/(name+'.enc');encrypt(key,addr,a,dst);pairs.append((addr,dst))
        # --force is necessary for pre-encrypted ciphertext with DL_ENCRYPT disabled; only two app addresses allowed here.
        write(port,pairs,force=True)
    print('[OK] EAZYTECH signed application uploaded to both OTA slots.')

def main():
    p=argparse.ArgumentParser();p.add_argument('action',choices=['init','verify','provision','check','update','backup']);p.add_argument('--port',default='COM5');p.add_argument('--bin',type=Path);a=p.parse_args()
    if a.action=='init': init()
    elif a.action=='verify': artifacts();print('[OK] Signed build verified, no hardware accessed')
    elif a.action=='provision': provision(a.port)
    elif a.action=='check': check_device(a.port)
    elif a.action=='update': update(a.port,a.bin)
    elif a.action=='backup': backup(a.port,chip(a.port))
if __name__=='__main__':
    try: main()
    except (RuntimeError, OSError, ValueError, subprocess.CalledProcessError, KeyError) as e:
        print('[STOP]',e,file=sys.stderr);sys.exit(1)
