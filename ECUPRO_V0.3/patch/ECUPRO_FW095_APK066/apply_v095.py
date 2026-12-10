#!/usr/bin/env python3
"""Apply FW 0.9.5 and Android 0.6.6 to existing ECUPRO root; no build/upload/flash."""
import argparse, datetime, hashlib, json, os, re, shutil
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__);p.add_argument('project',type=Path);a=p.parse_args();root=a.project.expanduser().resolve();here=Path(__file__).resolve().parent
fw=root/'firmware';android=root/'android';java=android/'app/src/main/java/com/ecupro/diag';ver=fw/'include/ecupro_version.h'
if not (fw/'platformio.ini').is_file() or not java.is_dir():p.error('Pilih root ECUPRO yang berisi firmware/ dan android/')
for f in (fw/'include/ecupro_public_keys.h',android/'app/src/main/assets/update_public.der',ver):
    if not f.is_file():p.error(f'File baseline/key tidak ditemukan: {f.relative_to(root)}')
if not (java/'DtcDiag.kt').is_file() or '52-2' not in (java/'DtcDiag.kt').read_text():p.error('DTC fix v0.6.3 tidak ditemukan')
expected=json.loads((here/'baseline.json').read_text());changes={}
for name,h in expected.items():
    f=root/name;new=here/('firmware' if name.startswith('firmware/') else 'android')/f.name
    if not f.is_file():p.error(f'File baseline hilang: {name}')
    b=new.read_bytes();old=f.read_bytes()
    if old!=b and hashlib.sha256(old).hexdigest()!=h:p.error(f'{name} berbeda dari baseline; patch dihentikan. Review diff atau kirim file aktual; tidak ada file diubah.')
    changes[f]=b
s=ver.read_text();v=re.search(r'(?m)^#define ECUPRO_FW_VERSION "(0\.9\.[45])"\s*$',s);c=re.search(r'(?m)^#define ECUPRO_FW_CODE (900[45])u\s*$',s)
if not v or not c or (v[1],c[1]) not in [('0.9.4','9004'),('0.9.5','9005')]:p.error('Expected FW source 0.9.4/9004 or 0.9.5/9005')
changes[ver]=(here/'firmware/ecupro_version.h').read_bytes()
gs=[f for f in (android/'app/build.gradle',android/'app/build.gradle.kts') if f.is_file()]
if len(gs)!=1:p.error('Gradle app file tidak ditemukan / ambigu')
g=gs[0];s=g.read_text();cs=list(re.finditer(r'(?m)^\s*versionCode\s*(?:=\s*)?(6[456])\s*(?://[^\n]*)?$',s));vs=list(re.finditer(r'''(?m)^\s*versionName\s*(?:=\s*)?(["'])(0\.6\.[456])\1\s*(?://[^\n]*)?$''',s))
if len(cs)!=1 or len(vs)!=1 or (cs[0][1],vs[0][2]) not in [('64','0.6.4'),('65','0.6.5'),('66','0.6.6')]:p.error('Expected APK 0.6.4/64, 0.6.5/65, or 0.6.6/66')
for i,j,t in sorted([(cs[0].start(1),cs[0].end(1),'66'),(vs[0].start(2),vs[0].end(2),'0.6.6')],reverse=True):s=s[:i]+t+s[j:]
changes[g]=s.encode()
changes={f:b for f,b in changes.items() if f.read_bytes()!=b}
if not changes:print('Already FW 0.9.5 / APK 0.6.6');raise SystemExit(0)
backup=root/'.ecupro-backups'/('v095-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S-%f'))
for f in changes:
    q=backup/f.relative_to(root);q.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(f,q)
for f,b in changes.items():
    q=f.with_name(f.name+'.ecupro-tmp');q.write_bytes(b);shutil.copymode(f,q);os.replace(q,f);print('Updated:',f.relative_to(root))
print('Backup:',backup,'| Shared .env, keys, database, logo, scripts and server untouched.')
