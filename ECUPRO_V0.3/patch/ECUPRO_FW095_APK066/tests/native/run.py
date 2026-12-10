"""Compile real ota_lab.h against mock ESP flash APIs + real OpenSSL crypto.
Requires host g++ and OpenSSL dev headers; does NOT replace a PlatformIO build."""
import random,struct,subprocess,sys,tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[2];sys.path.insert(0,str(root/'tests/tools'))
from delta import plan,frames
from release import ec,public
with tempfile.TemporaryDirectory() as d:
    d=Path(d);old=bytearray(random.Random(10).randbytes(80000));old[0]=0xe9;old[12:14]=b'\x05\x00';old[32:36]=b'\x32\x54\xcd\xab';old=bytes(old);new=old[:1000]+b'NEW'+old[1003:]
    k=ec.generate_private_key(ec.SECP256R1());b,ops=plan(old,new,'0.9.6',k);packets=[b]+[p for p,_ in frames(ops,247)]+[b'\xa5\x03']
    (d/'ecupro_public_keys.h').write_text('static const unsigned char OTA_PUBLIC[]={'+','.join(map(str,public(k)))+'};\n')
    (d/'base.bin').write_bytes(old);(d/'new.bin').write_bytes(new);(d/'wire').write_bytes(b''.join(struct.pack('<H',len(p))+p for p in packets))
    for flag in ('-DCONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=1','-DECUPRO_OTA_LAB_NO_ROLLBACK=1'):
        subprocess.run(['g++','-std=c++17',flag,'-I'+str(d),'-I'+str(root/'tests/native/stubs'),'-I'+str(root/'firmware'),str(root/'tests/native/test_engine.cpp'),'-lcrypto','-o',str(d/'test')],check=True)
        subprocess.run([str(d/'test'),str(d/'base.bin'),str(d/'new.bin'),str(d/'wire')],check=True)
