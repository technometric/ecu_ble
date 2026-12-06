"""Run once on the production PC; keep the key file backed up privately."""
import os, secrets, hashlib, pathlib
ROOT=pathlib.Path(__file__).resolve().parent
KEY=pathlib.Path.home()/'.config/ecupro/activation.key'
if __name__=='__main__':
    KEY.parent.mkdir(mode=0o700,parents=True,exist_ok=True)
    if not KEY.exists():
        fd=os.open(KEY,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
        with os.fdopen(fd,'wb') as f: f.write(hashlib.sha256(secrets.token_bytes(32)).digest())
    key=KEY.read_bytes()
    if len(key)!=32: raise ValueError('Invalid key length; restore original key')
    header=ROOT/'firmware/include/activation_key.h'
    data='#pragma once\n#include <stdint.h>\nstatic const uint8_t ECUPRO_KEY[32] = {'+','.join(f'0x{x:02x}' for x in key)+'};\n'
    if header.exists() and header.read_text()!=data: raise RuntimeError('Existing header differs; restore original key, do not rotate accidentally')
    header.write_text(data); header.chmod(0o600)
    print('Production key ready; generated firmware header. Keep both private.')
