"""Prepare a version-only candidate in a separate project. Never uploads by USB."""
import json, re, shutil, subprocess
from pathlib import Path
from release import load, public, ticket, begin_packet

def key_arrays(header):
    s=header.read_text()
    result={}
    for name in ('ACT_PUBLIC','OTA_PUBLIC'):
        m=re.search(r'\b'+name+r'\s*\[\s*\]\s*=\s*\{([^}]+)\}',s)
        if not m: raise ValueError('Public key header invalid: '+name)
        result[name]=bytes(int(x.strip(),0) for x in m[1].split(',') if x.strip())
    return result

def prepare(source, dest, keys, log=print):
    source=Path(source).expanduser().resolve();dest=Path(dest).expanduser().resolve();keys=Path(keys).expanduser().resolve()
    if source==dest or source in dest.parents or dest in source.parents: raise ValueError('Pilih folder candidate di luar project firmware asli.')
    if dest.exists(): raise ValueError('Folder candidate sudah ada; pilih folder baru agar tidak menimpa hasil sebelumnya.')
    version=source/'include/ecupro_version.h';text=version.read_text()
    if not re.search(r'^\s*#define ECUPRO_FW_VERSION\s+"0\.9\.0"\s*$',text,re.M) or not re.search(r'^\s*#define ECUPRO_FW_CODE\s+9000u?\s*$',text,re.M): raise ValueError('Source harus R09 v0.9.0 / 9000.')
    arrays=key_arrays(source/'include/ecupro_public_keys.h')
    ota=load(keys/'ota.pem');act=load(keys/'activation.pem')
    if arrays!={'ACT_PUBLIC':public(act),'OTA_PUBLIC':public(ota)} or public(act)==public(ota):raise ValueError('Key tidak cocok dengan public header firmware lama. Jangan generate key baru.')
    if not (source/'platformio.ini').is_file() or not (source/'partitions_ab.csv').is_file():raise ValueError('Project R09 tidak lengkap.')
    # Whitelist the inspected R09 project layout; no .git, .pio, credentials or flash backups.
    dest.mkdir(parents=True)
    for name in ('platformio.ini','partitions_ab.csv'):
        shutil.copy2(source/name,dest/name)
    for folder in ('src','include'):
        shutil.copytree(source/folder,dest/folder,ignore=shutil.ignore_patterns('*.pem','*.key','*.bin','*.jks','*.keystore','.env','__pycache__'))
    new=re.sub(r'(#define ECUPRO_FW_VERSION\s+)"0\.9\.0"',r'\g<1>"0.9.1"',text)
    new=re.sub(r'(#define ECUPRO_FW_CODE\s+)9000u?',r'\g<1>9001u',new)
    (dest/'include/ecupro_version.h').write_text(new)
    pio=shutil.which('pio') or shutil.which('platformio')
    if not pio:raise RuntimeError('pio tidak ditemukan pada PATH. Jalankan GUI dari terminal PlatformIO.')
    log('Build candidate lab v0.9.1 — tidak ada USB upload')
    with subprocess.Popen([pio,'run','-e','esp32c3_ota_lab'],cwd=dest,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,errors='replace') as p:
        for line in p.stdout:log(line.rstrip())
        if p.wait():raise RuntimeError('Build gagal; folder candidate dipertahankan untuk pemeriksaan.')
    image=dest/'.pio/build/esp32c3_ota_lab/firmware.bin';b=image.read_bytes();t=ticket(b,'0.9.1',ota)
    begin_packet(b,t,ota.public_key())
    (dest/'candidate.json').write_text(json.dumps(t,indent=2)+'\n');(dest/'ota_public.der').write_bytes(public(ota))
    log(f'Candidate signed: {len(b)} bytes / {t["sha256"][:12]}…')
    return image,dest/'candidate.json',dest/'ota_public.der'
