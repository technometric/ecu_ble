const http=require('node:http'), fs=require('node:fs'), path=require('node:path'), crypto=require('node:crypto');
const root=__dirname, data=path.resolve(process.env.DATA_DIR||path.join(root,'data')), port=Number(process.env.PORT||8080);
fs.mkdirSync(data,{recursive:true,mode:0o700});
const keyfile=path.join(data,'signing.pem'), statefile=path.join(data,'state.json');
if(!fs.existsSync(keyfile)) {if(fs.existsSync(statefile))throw Error('Signing key missing; restore backup');const {privateKey}=crypto.generateKeyPairSync('ec',{namedCurve:'prime256v1'});fs.writeFileSync(keyfile,privateKey.export({type:'pkcs8',format:'pem'}),{mode:0o600,flag:'wx'});}
const key=crypto.createPrivateKey(fs.readFileSync(keyfile));const pub=crypto.createPublicKey(key).export({type:'spki',format:'der'});fs.writeFileSync(path.join(data,'update_public.der'),pub);
let state=fs.existsSync(statefile)?JSON.parse(fs.readFileSync(statefile)):{drafts:{},published:{}};
function save(next){fs.writeFileSync(statefile+'.tmp',JSON.stringify(next,null,2),{mode:0o600});fs.renameSync(statefile+'.tmp',statefile);state=next;}
const delta=require('./delta');
const otaPubFile=path.join(data,'ota_public.der');
const allowFw=process.env.ALLOW_PUBLIC_FW==='1' && fs.existsSync(otaPubFile);
const archive=()=>state.firmwareArchive||{};
function otaKey(){const k=crypto.createPublicKey({key:fs.readFileSync(otaPubFile),format:'der',type:'spki'});if(k.asymmetricKeyType!=='ec'||k.asymmetricKeyDetails.namedCurve!=='prime256v1')throw Error('Expected OTA P-256 public key');return k;}
function archiveFile(h){if(!/^[a-f0-9]{64}$/.test(h||''))throw Error('Invalid hash');return path.join(data,h+'.bin');}
function store(f,b){if(!fs.existsSync(f))fs.writeFileSync(f,b,{mode:0o600,flag:'wx'});else if(delta.hash(fs.readFileSync(f))!==delta.hash(b))throw Error('Archive collision');}
function archiveEntry(v,b){return {version:v,sha256:delta.hash(b),size:b.length};}
const username=process.env.ADMIN_USERNAME||'admin', password=process.env.ADMIN_PASSWORD;
if(!password||password.length<8)throw Error('Set ADMIN_PASSWORD in .env');
const sessions=new Map(), attempts=new Map(), ttl=7*86400000;
const secure=process.env.COOKIE_SECURE!=='0';
function equal(a,b){return crypto.timingSafeEqual(crypto.createHash('sha256').update(String(a)).digest(),crypto.createHash('sha256').update(String(b)).digest());}
function sid(r){return (r.headers.cookie||'').match(/(?:^|;\s*)ecupro_session=([a-f0-9]{64})(?:;|$)/)?.[1];}
function auth(r){const id=sid(r), expiry=sessions.get(id);if(expiry>Date.now())return true;if(id)sessions.delete(id);return false;}
function cookie(id,age){return `ecupro_session=${id}; Path=/; HttpOnly; SameSite=Strict; Max-Age=${age}${secure?'; Secure':''}`;}
function originOK(r){if(!r.headers.origin)return true;try{return new URL(r.headers.origin).host===r.headers.host;}catch{return false;}}
setInterval(()=>{const now=Date.now();for(const [k,v] of sessions)if(v<=now)sessions.delete(k);for(const [k,v] of attempts)if(v.until<=now)attempts.delete(k);},60000).unref();
async function login(r,s){const ip=process.env.TRUST_CLOUDFLARE==='1'?(r.headers['cf-connecting-ip']||r.socket.remoteAddress):r.socket.remoteAddress;let x=attempts.get(ip);if(!x||x.until<Date.now())x={count:0,until:Date.now()+900000};if(x.count>=10)return json(s,429,{error:'Too many login attempts; try again in 15 minutes'});let body;try{body=JSON.parse((await read(r,4096)).toString());}catch{return json(s,400,{error:'Invalid login'});}if(!equal(body?.username,username)||!equal(body?.password,password)){x.count++;attempts.set(ip,x);return json(s,401,{error:'Username atau password salah'});}attempts.delete(ip);sessions.delete(sid(r));const id=crypto.randomBytes(32).toString('hex');sessions.set(id,Date.now()+ttl);s.setHeader('Set-Cookie',cookie(id,ttl/1000));return json(s,200,{ok:true});}
function send(s,n,b,type='application/json'){s.writeHead(n,{'Content-Type':type,'Cache-Control':'no-store','X-Content-Type-Options':'nosniff','Referrer-Policy':'no-referrer','Content-Security-Policy':"default-src 'self'; script-src 'self'; style-src 'self'; frame-ancestors 'none'; base-uri 'none'"});s.end(b);}
function json(s,n,x){send(s,n,JSON.stringify(x));}
function manifest(){const m={};for(const k of ['apk','firmware'])if(state.published[k]&&(k!=='firmware'||(allowFw&&state.published[k].format==='EDP1')))m[k]=state.published[k];return Buffer.from(JSON.stringify(m));}
function asset(s,name,type){send(s,200,fs.readFileSync(path.join(root,name)),type);}
function stream(s,entry){const f=path.join(data,entry.sha256+'.'+(entry.url.endsWith('.apk')?'apk':entry.format==='EDP1'?'edp':'bin'));if(!fs.existsSync(f))return json(s,404,{error:'Missing file'});s.writeHead(200,{'Content-Type':entry.url.endsWith('.apk')?'application/vnd.android.package-archive':'application/octet-stream','Content-Length':fs.statSync(f).size,'Content-Disposition':`attachment; filename="${entry.url.split('/').pop()}"`,'Cache-Control':'no-store','X-Content-Type-Options':'nosniff'});if(entry.url.endsWith('.apk'))s.once('finish',()=>usage.download(entry));fs.createReadStream(f).pipe(s);}
function publicHandler(r,s){try{const u=new URL(r.url,'http://localhost');if(r.method!=='GET')return json(s,405,{error:'GET only'});if(u.pathname==='/')return asset(s,'download.html','text/html; charset=utf-8');if(u.pathname==='/style.css')return asset(s,'style.css','text/css');if(u.pathname==='/download.js')return asset(s,'download.js','text/javascript');if(u.pathname==='/manifest.json')return send(s,200,manifest());if(u.pathname==='/manifest.sig')return send(s,200,crypto.sign('sha256',manifest(),key),'application/octet-stream');if(u.pathname==='/download/apk'&&state.published.apk)return stream(s,state.published.apk);for(const e of Object.values(JSON.parse(manifest())))if('/'+e.url===u.pathname)return stream(s,e);json(s,404,{error:'Not found'});}catch(e){json(s,500,{error:'Server error'});}}
function read(r,max){return new Promise((resolve,reject)=>{let n=0,parts=[];r.on('data',b=>{n+=b.length;if(n>max){reject(Error('File too large'));r.destroy();}else parts.push(b);});r.on('end',()=>resolve(Buffer.concat(parts)));r.on('error',reject);});}
function version(v){if(!/^\d{1,5}\.\d{1,5}\.\d{1,5}$/.test(v||''))throw Error('Expected version X.Y.Z');return v;}
function int(v){const n=Number(v);if(!Number.isSafeInteger(n)||n<1||n>2147483647)throw Error('Invalid version code');return n;}
function newer(a,b){const x=a.split('.').map(Number),y=b.split('.').map(Number);for(let i=0;i<3;i++)if(x[i]!==y[i])return x[i]>y[i];return false;}
async function adminHandler(r,s){try{const u=new URL(r.url,'http://localhost');if(r.method==='GET'&&u.pathname==='/admin')return asset(s,auth(r)?'admin.html':'login.html','text/html; charset=utf-8');if(r.method==='GET'&&u.pathname==='/login.js')return asset(s,'login.js','text/javascript');if(r.method==='POST'&&!originOK(r))return json(s,403,{error:'Origin rejected'});if(r.method==='POST'&&u.pathname==='/api/login')return await login(r,s);if(r.method==='POST'&&u.pathname==='/api/logout'){sessions.delete(sid(r));s.setHeader('Set-Cookie',cookie('',0));return json(s,200,{ok:true});}if(r.method==='GET'&&u.pathname==='/style.css')return asset(s,'style.css','text/css');if(r.method==='GET'&&u.pathname==='/admin.js')return asset(s,'admin.js','text/javascript');if(!auth(r))return json(s,401,{error:'Unauthorized'});
if(r.method==='POST'&&u.pathname==='/api/changelog/apk'){
 const body=JSON.parse((await read(r,16384)).toString());const slot=body?.slot;
 if(!['drafts','published'].includes(slot)||typeof body.notes!=='string'||!body.notes.trim()||body.notes.length>2000)return json(s,400,{error:'Changelog wajib diisi (maks. 2000 karakter)'});
 const e=state[slot]?.apk;if(!e||e.sha256!==body.sha256||e.versionCode!==body.versionCode||e.changelog!==body.previous)return json(s,409,{error:'Rilis berubah; refresh dahulu'});
 const next={...e,changelog:body.notes.trim()};save({...state,[slot]:{...state[slot],apk:next}});return json(s,200,next);
}
if(r.method==='GET'&&u.pathname==='/api/state')return json(s,200,{...state,allowFw});if(r.method==='GET'&&u.pathname==='/api/public-key')return send(s,200,pub,'application/octet-stream');if(u.pathname==='/api/firmware/base'){
 if(r.method==='GET'){const v=u.searchParams.get('version');const e=archive()[v];return e?json(s,200,e):json(s,404,{error:'Base version not archived'});}
 if(r.method==='POST'){const v=version(u.searchParams.get('version'));if(delta.code(v)<9003)throw Error('Base must be R10 0.9.3 or newer');const b=await read(r,0x140000);delta.image(b);const e=archiveEntry(v,b),prev=archive()[v];if(prev&&prev.sha256!==e.sha256)throw Error('Version already archived with different BIN');store(archiveFile(e.sha256),b);save({...state,firmwareArchive:{...archive(),[v]:e}});return json(s,200,e);}}
if(r.method==='POST'&&u.pathname==='/api/upload/delta'){
 if(!fs.existsSync(otaPubFile))throw Error('Install data/ota_public.der first');
 const v=version(u.searchParams.get('version')),baseVersion=version(u.searchParams.get('base')),min=int(u.searchParams.get('code'));if(min<64||delta.code(baseVersion)<9003||delta.code(v)<=delta.code(baseVersion))throw Error('Require newer firmware and APK >=64');
 const base=archive()[baseVersion];if(!base)throw Error('Base not archived');const b=await read(r,0x140000),old=fs.readFileSync(archiveFile(base.sha256));if(delta.hash(old)!==base.sha256)throw Error('Base archive hash mismatch');
 const th=r.headers['x-ota-ticket'];if(typeof th!=='string'||!/^([0-9a-f]{2}){87,151}$/.test(th))throw Error('Missing signed delta ticket');const t=Buffer.from(th,'hex');delta.ticket(old,b,v,t,otaKey());
 const target=archiveEntry(v,b),prev=archive()[v];if(prev&&prev.sha256!==target.sha256)throw Error('Target version already archived with different BIN');
 const {patch,ops,wire}=delta.make(old,b,t),sha=delta.hash(patch);store(archiveFile(target.sha256),b);store(path.join(data,sha+'.edp'),patch);
 const e={version:v,board:'ECUPRO-C3',minApkVersionCode:min,format:'EDP1',baseVersion,baseSha256:base.sha256,baseSize:base.size,targetSha256:target.sha256,targetSize:target.size,sha256:sha,patchSize:patch.length,wireBytesMax:wire,ops,url:`firmware/delta-${baseVersion}-${v}-${sha}.edp`,changelog:(u.searchParams.get('notes')||'').slice(0,2000)};
 save({...state,firmwareArchive:{...archive(),[v]:target},drafts:{...state.drafts,firmware:e}});return json(s,200,e);
}
const match=u.pathname.match(/^\/api\/(upload|publish|delete)\/(apk|firmware)$/);if(r.method!=='POST'||!match)return json(s,404,{error:'Not found'});const [,action,k]=match;if(action==='upload') {if(k==='firmware')throw Error('Use release-fw.js: signed delta upload only');const v=version(u.searchParams.get('version')), ext=k==='apk'?'apk':'bin';const e={version:v,url:'',sha256:'',changelog:(u.searchParams.get('notes')||'').slice(0,2000)};if(k==='apk')e.versionCode=int(u.searchParams.get('code'));else {e.board='ECUPRO-C3';e.minApkVersionCode=int(u.searchParams.get('code'));}const b=await read(r,k==='apk'?64*1024*1024:4*1024*1024);if(k==='apk'?(b.length<4||b.readUInt32LE(0)!==0x04034b50):(b.length<24||b[0]!==0xe9||b.readUInt16LE(12)!==5))throw Error('Invalid APK ZIP or ESP32-C3 app image header');e.sha256=crypto.createHash('sha256').update(b).digest('hex');e.url=`${k}/${k}-${v}-${e.sha256}.${ext}`;fs.writeFileSync(path.join(data,e.sha256+'.'+ext),b,{mode:0o600});save({...state,drafts:{...state.drafts,[k]:e}});return json(s,200,e);}
const e=state.drafts[k],prev=state.published[k];if(!e)throw Error('No draft');if(u.searchParams.get('sha256')!==e.sha256)throw Error('Draft changed; reload');if(action==='delete'){const drafts={...state.drafts};delete drafts[k];save({...state,drafts});return json(s,200,{ok:true});}if(k==='firmware'&&(!allowFw||e.format!=='EDP1'))throw Error('Only signed EDP1 releases enabled; check OTA public key and ALLOW_PUBLIC_FW');if(prev&&(k==='apk'?e.versionCode<=prev.versionCode:!newer(e.version,prev.version)))throw Error('Version must increase');if(k==='firmware'&&(!state.published.apk||state.published.apk.versionCode<e.minApkVersionCode))throw Error('Publish compatible APK first');const drafts={...state.drafts};delete drafts[k];save({...state,drafts,published:{...state.published,[k]:e}});json(s,200,e);
}catch(e){if(!s.headersSent)json(s,400,{error:e.message});}}
const ecuDb=require('./ecu-db')({data,key,root,auth,originOK,send,json,read});
const usage=require('./usage')({data,root,auth,originOK,send,json,read});
const server=http.createServer(async (r,s)=>{let u,p;try{u=new URL(r.url,'http://localhost');p=u.pathname;}catch{return json(s,400,{error:'Invalid URL'});}if(await ecuDb(r,s,u))return;if(await usage.route(r,s,u))return;
if(p==='/download-stats.json'&&r.method==='GET'){try{const n=usage.downloads().total;if(!Number.isSafeInteger(n)||n<0)throw Error('Invalid counter');return json(s,200,{total:n});}catch(e){return json(s,503,{error:'Counter unavailable'});}}
if(p==='/admin'||p==='/admin.js'||p==='/login.js'||p.startsWith('/api/'))return adminHandler(r,s);return publicHandler(r,s);});
server.listen(port,'127.0.0.1',()=>console.log('ECUPRO http://127.0.0.1:'+port+' | /admin'));
