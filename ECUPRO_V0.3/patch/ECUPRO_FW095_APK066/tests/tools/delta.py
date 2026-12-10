"""ECUPRO delta protocol V1. COPY from running image + literal DATA.
Signed base and target metadata; final SHA256 checked in firmware. No auto fallback.
"""
import hashlib, struct
from release import image_check, version_code, sign, public
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
DOMAIN=b'ECUPRO:DELTA:V1:ECUPRO-C3:'
MAX_COPY=65536
BLOCK=48
STRIDE=8

def operations(old,new):
    # Index sparse windows of old image. Scan at every byte of new image to find moved ranges.
    index={}
    for i in range(0,len(old)-BLOCK+1,STRIDE):
        bucket=index.setdefault(old[i:i+BLOCK],[])
        if len(bucket)<8:bucket.append(i)
    i=0; literal=0
    while i+BLOCK<=len(new):
        best_len=0;best_src=0
        for src in index.get(new[i:i+BLOCK],()):
            limit=min(len(old)-src,len(new)-i,MAX_COPY)
            n=BLOCK
            while n+256<=limit and old[src+n:src+n+256]==new[i+n:i+n+256]:n+=256
            while n<limit and old[src+n]==new[i+n]:n+=1
            if n>best_len:best_len,best_src=n,src
            if n==limit and n==MAX_COPY:break
        if best_len>=BLOCK:
            if literal<i:yield ('data',new[literal:i])
            yield ('copy',best_src,best_len)
            i+=best_len;literal=i
        else:i+=1
    if literal<len(new):yield ('data',new[literal:])

def reconstruct(old,ops):
    out=bytearray()
    for op in ops:
        if op[0]=='copy':
            _,src,n=op
            if not 0<n<=MAX_COPY or src<0 or src+n>len(old):raise ValueError('copy range')
            out.extend(old[src:src+n])
        elif op[0]=='data' and op[1]:out.extend(op[1])
        else:raise ValueError('invalid op')
    return bytes(out)

def begin_packet(old,new,version,key):
    image_check(old);image_check(new)
    meta=struct.pack('<II',version_code(version),len(new))+hashlib.sha256(new).digest()+struct.pack('<I',len(old))+hashlib.sha256(old).digest()
    sig=sign(key,DOMAIN+meta)
    serialization.load_der_public_key(public(key)).verify(sig,DOMAIN+meta,ec.ECDSA(hashes.SHA256()))
    return b'\xa5\x05'+meta+bytes([len(sig)])+sig

def frames(ops,mtu):
    if not 160<=mtu<=247:raise ValueError('Delta OTA requires ATT MTU 160–247')
    offset=0;chunk=mtu-9
    for op in ops:
        if op[0]=='copy':
            _,src,n=op;packet=b'\xa5\x06'+struct.pack('<III',offset,src,n);offset+=n;yield packet,offset
        else:
            data=op[1]
            for i in range(0,len(data),chunk):
                part=data[i:i+chunk];packet=b'\xa5\x02'+struct.pack('<I',offset)+part;offset+=len(part);yield packet,offset

def plan(old,new,version,key):
    ops=list(operations(old,new))
    if reconstruct(old,ops)!=new:raise RuntimeError('Local delta reconstruction mismatch')
    return begin_packet(old,new,version,key),ops
