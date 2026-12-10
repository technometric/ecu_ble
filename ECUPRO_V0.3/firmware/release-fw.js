'use strict';
const fs=require('node:fs'),path=require('node:path'),os=require('node:os'),crypto=require('node:crypto');
// Shared configuration: one .env in the ECUPRO project root.
const env = path.resolve(__dirname, '..', '.env');
if (fs.existsSync(env)) {
    for (const line of fs.readFileSync(env, 'utf8').split(/\r?\n/)) {
        const m = line.match(/^\s*([A-Z_][A-Z_0-9]*)\s*=\s*(.*?)\s*$/);
        if (!m || process.env[m[1]] !== undefined) continue;
        let value = m[2];
        if ((value.startsWith('"') && value.endsWith('"')) ||
            (value.startsWith("'") && value.endsWith("'"))) value = value.slice(1, -1);
        process.env[m[1]] = value;
    }
}
if (!process.env.ADMIN_PASSWORD) {
    console.error('ADMIN_PASSWORD not configured. Set it in: ' + env);
    process.exit(1);
}
const sha=b=>crypto.createHash('sha256').update(b).digest('hex');
function code(v){if(!/^(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})\.(0|[1-9]\d{0,2})$/.test(v))throw Error('Invalid version');const [a,b,c]=v.split('.').map(Number);return a*1000000+b*1000+c;}
(async()=>{const [mode,file,v,baseVersion,...notes]=process.argv.slice(2);if(!['base','delta'].includes(mode)||!file||!v||(mode==='delta'&&!baseVersion)||!process.env.ADMIN_PASSWORD)throw Error('Usage: release-fw.js base BIN VERSION | delta BIN VERSION BASE_VERSION [notes]');const base=(process.env.ADMIN_URL||'https://ecu.gardik.my.id').replace(/\/$/,'');const url=new URL(base);if(url.protocol!=='https:'&&!(url.protocol==='http:'&&['localhost','127.0.0.1'].includes(url.hostname)))throw Error('HTTPS required');const b=fs.readFileSync(file);if(b.length<288||b.length>0x140000||b[0]!==0xe9||b.readUInt16LE(12)!==5||b.readUInt32LE(32)!==0xabcd5432)throw Error('Not ESP32-C3 app BIN');
const l=await fetch(base+'/api/login',{method:'POST',redirect:'error',headers:{'Content-Type':'application/json'},body:JSON.stringify({username:process.env.ADMIN_USERNAME||'admin',password:process.env.ADMIN_PASSWORD})});if(!l.ok)throw Error('Login failed: '+l.status);const cookie=l.headers.get('set-cookie')?.split(';')[0];if(!cookie)throw Error('No session');async function request(route,options={}){const r=await fetch(base+route,{...options,redirect:'error',headers:{Cookie:cookie,...options.headers}});const j=await r.json();if(!r.ok)throw Error(j.error||r.status);return j;}
try{let e;if(mode==='base')e=await request('/api/firmware/base?'+new URLSearchParams({version:v}),{method:'POST',body:b});else{const old=await request('/api/firmware/base?'+new URLSearchParams({version:baseVersion}));const meta=Buffer.alloc(76);meta.writeUInt32LE(code(v),0);meta.writeUInt32LE(b.length,4);Buffer.from(sha(b),'hex').copy(meta,8);meta.writeUInt32LE(old.size,40);Buffer.from(old.sha256,'hex').copy(meta,44);const key=crypto.createPrivateKey(fs.readFileSync(process.env.OTA_KEY||path.join(os.homedir(),'.ecupro-r09-keys/ota.pem')));if(key.asymmetricKeyType!=='ec'||key.asymmetricKeyDetails.namedCurve!=='prime256v1')throw Error('Expected P-256 OTA key');const sig=crypto.sign('sha256',Buffer.concat([Buffer.from('ECUPRO:DELTA:V1:ECUPRO-C3:'),meta]),key);const ticket=Buffer.concat([Buffer.from([0xa5,5]),meta,Buffer.from([sig.length]),sig]);e=await request('/api/upload/delta?'+new URLSearchParams({version:v,base:baseVersion,code:process.env.MIN_APK_CODE||'64',notes:notes.join(' ')}),{method:'POST',headers:{'X-OTA-Ticket':ticket.toString('hex')},body:b});}console.log(JSON.stringify(e,null,2));console.log(mode==='base'?'Base archived privately.':'Signed delta draft uploaded; publish after testing.');}finally{await request('/api/logout',{method:'POST'}).catch(()=>{});}})().catch(e=>{console.error(e.message);process.exitCode=1;});
