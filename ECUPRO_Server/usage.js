'use strict';
const fs=require('node:fs'),path=require('node:path'),crypto=require('node:crypto');
const DAYS=30*86400000, LIMIT=5000, MAXEVENTS=500;
const uuid=/^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/;
const kinds=new Set(['app_open','scanner_connected','ecu_identified','ecu_error','connection_error','scan_timeout','dtc','live_started']);
const details={app_open:[''],scanner_connected:[''],ecu_identified:['known','unknown'],ecu_error:['init_failed','no_table','ecu_lost','live_timeout','no_response'],connection_error:['IDLE','CONNECT','DISCOVERY','MTU','CCCD','READY'],scan_timeout:[''],dtc:['complete','partial','timeout','interrupted','not_ready'],live_started:['']};
function atomic(f,v){const t=f+'.'+crypto.randomUUID()+'.tmp';try{fs.writeFileSync(t,JSON.stringify(v),{mode:0o600,flag:'wx'});fs.renameSync(t,f);}finally{if(fs.existsSync(t))fs.unlinkSync(t);}}
function sha(x){return crypto.createHash('sha256').update(x).digest('hex');}
function event(x,now){if(!x||!uuid.test(x.id||'')||!Number.isSafeInteger(x.at)||x.at<0||!kinds.has(x.kind)||!details[x.kind].includes(x.detail)||typeof x.apk!=='string'||!/^\d{1,5}\.\d{1,5}\.\d{1,5}$/.test(x.apk)||typeof x.fw!=='string'||! /^(--|v?\d{1,5}\.\d{1,5}\.\d{1,5})$/.test(x.fw)||!Number.isSafeInteger(x.db)||x.db<0||!(x.ecm===null||typeof x.ecm==='string'&&/^[A-F0-9]{10}$/.test(x.ecm))||!Array.isArray(x.codes)||x.codes.length>64||x.codes.some(c=>typeof c!=='string'||! /^[0-9A-Za-z._-]{1,24}$/.test(c))||!Number.isInteger(x.pages)||x.pages<0||x.pages>5)throw Error('Invalid event');
 if(x.kind!=='dtc'&&(x.codes.length||x.pages))throw Error('Unexpected DTC data');
 return {id:x.id,at:x.at,receivedAt:now,kind:x.kind,apk:x.apk,fw:x.fw,db:x.db,ecm:x.ecm,detail:x.detail,codes:x.codes,pages:x.pages};}
module.exports=function({data,root,auth,originOK,send,json,read}){
 const dir=path.join(data,'usage-v1'),inst=path.join(dir,'installs'),downloadFile=path.join(dir,'downloads.json');fs.mkdirSync(inst,{recursive:true,mode:0o700});
 const files=()=>fs.readdirSync(inst).filter(n=>n.endsWith('.json')&&uuid.test(n.slice(0,-5)));
 function load(f){return JSON.parse(fs.readFileSync(f,'utf8'));}
 function downloads(){return fs.existsSync(downloadFile)?load(downloadFile):{total:0,versions:{}};}
 function download(entry){try{if(!entry||!/^\d{1,5}\.\d{1,5}\.\d{1,5}$/.test(entry.version))return;const d=downloads();d.total++;if(!Object.hasOwn(d.versions,entry.version)&&Object.keys(d.versions).length>=1000)delete d.versions[Object.keys(d.versions)[0]];d.versions[entry.version]=(d.versions[entry.version]||0)+1;atomic(downloadFile,d);}catch(e){console.error('Usage download counter:',e.message);}}
 function prune(now=Date.now()){for(const n of files()){const f=path.join(inst,n);const x=load(f);if(x.lastSeen<now-DAYS){fs.unlinkSync(f);continue;}const events=x.events.filter(e=>e.receivedAt>=now-DAYS);if(events.length!==x.events.length){x.events=events;atomic(f,x);}}}
 try{prune();}catch(e){console.error('Usage retention:',e.message);}const timer=setInterval(()=>{try{prune();}catch(e){console.error('Usage retention:',e.message);}},3600000);timer.unref();
 let windowStart=0,requests=0;
 async function route(r,s,u){const p=u.pathname;if(!['/usage/report','/admin/usage','/usage-admin.js','/api/usage'].includes(p))return false;
 try{
 if(p==='/usage/report'&&r.method==='POST'){
  const now=Date.now();if(now-windowStart>=60000){windowStart=now;requests=0;}if(++requests>300){json(s,429,{error:'Rate limit'});return true;}
  const x=JSON.parse((await read(r,64*1024)).toString());if(!x||x.schema!==1||typeof x.install!=='string'||!uuid.test(x.install)||typeof x.token!=='string'||x.token.length!==72||!uuid.test(x.token.slice(0,36))||!uuid.test(x.token.slice(36))||!Array.isArray(x.events)||x.events.length<1||x.events.length>40)throw Error('Invalid report');
  const events=x.events.map(e=>event(e,now));const f=path.join(inst,x.install+'.json');let old;if(fs.existsSync(f)){old=load(f);if(old.tokenHash!==sha(x.token)){json(s,403,{error:'Installation token mismatch'});return true;}}else{if(files().length>=LIMIT){json(s,507,{error:'Installation limit'});return true;}old={install:x.install,tokenHash:sha(x.token),firstSeen:now,lastSeen:now,events:[]};}
  // Keep IDs for retained events. Retries of an acknowledged batch do not duplicate it.
  const retained=old.events.filter(e=>e.receivedAt>=now-DAYS), seen=new Set(retained.map(e=>e.id));
  for(const e of events){if(seen.has(e.id))continue;seen.add(e.id);retained.push(e);}
  old.events=retained.slice(-MAXEVENTS);old.lastSeen=now;atomic(f,old);json(s,200,{ok:true});return true;
 }
 if(!auth(r)){json(s,401,{error:'Unauthorized'});return true;}
 if(r.method==='POST'&&!originOK(r)){json(s,403,{error:'Origin rejected'});return true;}
 if(p==='/admin/usage'&&r.method==='GET'){send(s,200,fs.readFileSync(path.join(root,'usage-admin.html')),'text/html; charset=utf-8');return true;}
 if(p==='/usage-admin.js'&&r.method==='GET'){send(s,200,fs.readFileSync(path.join(root,'usage-admin.js')),'text/javascript');return true;}
 if(p==='/api/usage'){
  const id=u.searchParams.get('id');if(id&&!uuid.test(id))throw Error('Invalid installation');
  if(id){const f=path.join(inst,id+'.json');if(r.method==='POST'){if(fs.existsSync(f))fs.unlinkSync(f);json(s,200,{ok:true});return true;}
   if(r.method==='GET'){if(!fs.existsSync(f)){json(s,404,{error:'Not found'});return true;}const {tokenHash,...v}=load(f);v.events=v.events.filter(e=>e.receivedAt>=Date.now()-DAYS).reverse();json(s,200,v);return true;}}
  if(r.method==='GET'&&!id){const now=Date.now(),a=[];for(const n of files()){const x=load(path.join(inst,n));if(x.lastSeen<now-DAYS)continue;const ev=x.events.filter(e=>e.receivedAt>=now-DAYS);a.push({install:x.install,firstSeen:x.firstSeen,lastSeen:x.lastSeen,events:ev.length,ecu:[...new Set(ev.map(e=>e.ecm).filter(Boolean))].length,errors:ev.filter(e=>e.kind==='ecu_error'||e.kind==='connection_error'||e.kind==='scan_timeout').length,dtc:ev.filter(e=>e.kind==='dtc'&&e.codes.length).length});}a.sort((a,b)=>b.lastSeen-a.lastSeen);const offset=Math.max(0,Math.min(LIMIT,Number(u.searchParams.get('offset'))||0));json(s,200,{downloads:downloads(),installations:a.length,active24h:a.filter(x=>x.lastSeen>=now-86400000).length,offset,users:a.slice(offset,offset+100)});return true;}
 }
 json(s,405,{error:'Method not allowed'});return true;
 }catch(e){if(!s.headersSent&&!s.destroyed)json(s,400,{error:'Invalid request or storage unavailable'});return true;}}
 return {route,download,downloads};
};
