#!/usr/bin/env python3
"""Offline key and signed ticket utility. Keep both private keys off the server."""
import argparse, hashlib, json, os, re, struct, zlib
from pathlib import Path
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
DOMAIN=b'ECUPRO:OTA:V1:ECUPRO-C3:'
ACT=b'ECUPRO:ACT:V2:ECUPRO-C3:'
def load(p):
    key=serialization.load_pem_private_key(Path(p).read_bytes(),password=None)
    if not isinstance(key,ec.EllipticCurvePrivateKey) or not isinstance(key.curve,ec.SECP256R1):raise ValueError('Expected P-256 key')
    return key
def public(k):return k.public_key().public_bytes(serialization.Encoding.DER,serialization.PublicFormat.SubjectPublicKeyInfo)
def sign(k,b):return k.sign(b,ec.ECDSA(hashes.SHA256()))
def version_code(v):
    if not re.fullmatch(r'(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})',v):raise ValueError('Version X.Y.Z, each 0..999')
    a,b,c=map(int,v.split('.'));return a*1000000+b*1000+c
def image_check(b):
    if not 24<=len(b)<=0x140000 or b[0]!=0xe9 or int.from_bytes(b[12:14],'little')!=5:raise ValueError('Expected ESP32-C3 application image (not merged flash)')
    if len(b)<288 or b[32:36]!=b'\x32\x54\xcd\xab':raise ValueError('Missing ESP-IDF app descriptor')
def ticket(b,v,key):
    image_check(b);code=version_code(v);meta=struct.pack('<II',code,len(b))+hashlib.sha256(b).digest();sig=sign(key,DOMAIN+meta)
    return {'version':v,'versionCode':code,'board':'ECUPRO-C3','size':len(b),'sha256':hashlib.sha256(b).hexdigest(),'signature':sig.hex()}
def begin_packet(b,t,pub):
    image_check(b);code=version_code(t['version']);digest=hashlib.sha256(b).digest();sig=bytes.fromhex(t['signature'])
    if t['board']!='ECUPRO-C3' or t['versionCode']!=code or t['size']!=len(b) or t['sha256']!=digest.hex() or not 8<=len(sig)<=72:raise ValueError('Ticket metadata mismatch')
    meta=struct.pack('<II',code,len(b))+digest;pub.verify(sig,DOMAIN+meta,ec.ECDSA(hashes.SHA256()));return b'\xa5\x01'+meta+bytes([len(sig)])+sig
def genkeys(d):
    d.mkdir(mode=0o700,parents=True,exist_ok=True)
    for name in ('activation','ota'):
        p=d/(name+'.pem')
        if p.exists():continue
        k=ec.generate_private_key(ec.SECP256R1());fd=os.open(p,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
        with os.fdopen(fd,'wb') as f:f.write(k.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
    print('Keys ready (existing keys not overwritten):',d)
def header(d,out):
    a,o=(public(load(d/(name+'.pem'))) for name in ('activation','ota'))
    if a==o:raise ValueError('Separate keys required')
    out.parent.mkdir(parents=True,exist_ok=True);out.write_text('#pragma once\n#include <stdint.h>\n'+''.join('static const uint8_t '+name+'[]={'+','.join(f'0x{x:02x}' for x in b)+'};\n' for name,b in [('ACT_PUBLIC',a),('OTA_PUBLIC',o)]));out.with_name('ota_public.der').write_bytes(o)
def main():
    p=argparse.ArgumentParser();s=p.add_subparsers(dest='cmd',required=True)
    x=s.add_parser('init');x.add_argument('keys',type=Path)
    x=s.add_parser('header');x.add_argument('keys',type=Path);x.add_argument('out',type=Path)
    x=s.add_parser('activate');x.add_argument('keys',type=Path);x.add_argument('sn')
    x=s.add_parser('sign');x.add_argument('keys',type=Path);x.add_argument('image',type=Path);x.add_argument('version');x.add_argument('out',type=Path)
    x=s.add_parser('measure');x.add_argument('image',type=Path);x.add_argument('--base',type=Path)
    a=p.parse_args()
    if a.cmd=='init':genkeys(a.keys)
    elif a.cmd=='header':header(a.keys,a.out)
    elif a.cmd=='activate':
        sn=a.sn.upper();assert re.fullmatch('[0-9A-F]{12}',sn),'Invalid factory MAC';print('ACTIVATE '+sign(load(a.keys/'activation.pem'),ACT+sn.encode()).hex())
    elif a.cmd=='sign':
        b=a.image.read_bytes();a.out.write_text(json.dumps(ticket(b,a.version,load(a.keys/'ota.pem')),indent=2)+'\n');print(a.out)
    elif a.cmd=='measure':
        b=a.image.read_bytes();print(f'Full: {len(b)} B; zlib: {len(zlib.compress(b,9))} B (measurement only)')
        if a.base:
            old=a.base.read_bytes();xor=bytes(x^y for x,y in zip(b,old))+b[len(old):];print(f'Positional XOR + zlib: {len(zlib.compress(xor,9))} B (experiment, NOT an OTA patch)')
if __name__=='__main__':main()
