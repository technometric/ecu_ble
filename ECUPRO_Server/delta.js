'use strict';
const crypto=require('node:crypto');
const LIMIT=0x140000, DOMAIN=Buffer.from('ECUPRO:DELTA:V1:ECUPRO-C3:');
const hash=b=>crypto.createHash('sha256').update(b).digest('hex');
function image(b){if(b.length<288||b.length>LIMIT||b[0]!==0xe9||b.readUInt16LE(12)!==5||b.readUInt32LE(32)!==0xabcd5432)throw Error('Expected ESP32-C3 application BIN');}
function code(v){if(!/^(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})$/.test(v))throw Error('Invalid firmware version');const [a,b,c]=v.split('.').map(Number);return a*1000000+b*1000+c;}
function ticket(old,target,v,t,pub){image(old);image(target);if(t.length<87||t.length>151||t[0]!==0xa5||t[1]!==5||t[78]!==t.length-79||t[78]<8||t[78]>72||t.readUInt32LE(2)!==code(v)||t.readUInt32LE(6)!==target.length||t.subarray(10,42).toString('hex')!==hash(target)||t.readUInt32LE(42)!==old.length||t.subarray(46,78).toString('hex')!==hash(old)||!crypto.verify('sha256',Buffer.concat([DOMAIN,t.subarray(2,78)]),pub,t.subarray(79)))throw Error('Invalid delta ticket / base / target signature');}
function make(old,target,t){const ix=new Map(), parts=[Buffer.from('EDP1'),Buffer.from([t.length&255,t.length>>8]),t];const block=48;let ops=0,wire=t.length+2,offset=0,literal=0;const digest=crypto.createHash('sha256');
for(let i=0;i+block<=old.length;i+=8){const k=old.toString('latin1',i,i+block);let a=ix.get(k);if(!a)ix.set(k,a=[]);if(a.length<8)a.push(i);}
function data(a,b){if(b<=a)return;const d=target.subarray(a,b),h=Buffer.alloc(5);h[0]=1;h.writeUInt32LE(d.length,1);parts.push(h,d);digest.update(d);wire+=d.length+6*Math.ceil(d.length/151);ops++;}
while(offset+block<=target.length){let best=0,src=0;for(const j of ix.get(target.toString('latin1',offset,offset+block))||[]){const lim=Math.min(65536,old.length-j,target.length-offset);let n=block;while(n+256<=lim&&old.subarray(j+n,j+n+256).equals(target.subarray(offset+n,offset+n+256)))n+=256;while(n<lim&&old[j+n]===target[offset+n])n++;if(n>best){best=n;src=j;}}if(best>=block){data(literal,offset);const h=Buffer.alloc(9);h.writeUInt32LE(src,1);h.writeUInt32LE(best,5);parts.push(h);digest.update(old.subarray(src,src+best));ops++;wire+=14;offset+=best;literal=offset;}else offset++;}
data(literal,target.length);parts.push(Buffer.from([255]));const patch=Buffer.concat(parts);if(digest.digest('hex')!==hash(target))throw Error('Reconstruction mismatch');if(wire>=target.length||patch.length>=target.length)throw Error('Delta not smaller; no automatic full fallback');return {patch,ops,wire};}
module.exports={hash,image,code,ticket,make};
