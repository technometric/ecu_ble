'use strict';
const fs=require('node:fs'),path=require('node:path'),crypto=require('node:crypto');
const MAX=512*1024, LOGMAX=64*1024;
function profiles(b){const a=JSON.parse(b.toString('utf8'));if(!Array.isArray(a)||!a.length||a.length>5000)throw Error('Invalid profile count');for(const r of a){if(!r||typeof r.ecmId!=='string'||!/^[A-F0-9]{10}$/.test(r.ecmId)||typeof r.profile!=='string'||!r.profile.trim()||r.profile.length>256)throw Error('Invalid ECM profile');}return a;}
function atomic(f,b){const t=f+'.'+crypto.randomUUID()+'.tmp';try{fs.writeFileSync(t,b,{flag:'wx',mode:0o600});fs.renameSync(t,f);}finally{if(fs.existsSync(t))fs.unlinkSync(t);}}
module.exports=function({data,key,root,auth,originOK,send,json,read}){
 const dir=path.join(data,'ecu-db'),logs=path.join(data,'ecu-discovery');for(const d of [dir,logs])fs.mkdirSync(d,{recursive:true,mode:0o700});const active=path.join(dir,'active.json');
 function publish(a,revision){const payload=Buffer.from(JSON.stringify({schema:1,revision,minApkCode:67,profiles:a}));if(payload.length>MAX)throw Error('DB too large');const envelope=Buffer.from(JSON.stringify({payload:payload.toString('base64'),signature:crypto.sign('sha256',payload,key).toString('base64')}));const file=path.join(dir,`db-${revision}.json`);if(fs.existsSync(file)){if(!fs.readFileSync(file).equals(payload))throw Error('Revision collision');}else atomic(file,payload);atomic(active,envelope);return revision;}
 function current(){const b=fs.readFileSync(active);const e=JSON.parse(b);const p=Buffer.from(e.payload,'base64');if(!crypto.verify('sha256',p,crypto.createPublicKey(key),Buffer.from(e.signature,'base64')))throw Error('DB signature invalid');return {b,p:JSON.parse(p)};}
 if(!fs.existsSync(active))publish(profiles(fs.readFileSync(path.join(root,'ecu_profiles.seed.json'))),1);
 let windowStart=0,requests=0;
 function report(x){if(!x||x.schema!==1||typeof x.id!=='string'||!/^[a-f0-9-]{36}$/.test(x.id)||typeof x.ecmId!=='string'||!/^[A-F0-9]{10}$/.test(x.ecmId)||!Array.isArray(x.events)||!x.events.length||x.events.length>256||typeof x.apk!=='string'||x.apk.length>24||typeof x.fw!=='string'||x.fw.length>24||!Number.isSafeInteger(x.dbRevision)||x.dbRevision<1)throw Error('Invalid report');let last=-1;for(const e of x.events){if(!e||!Number.isSafeInteger(e.ms)||e.ms<last||e.ms>300000||!['TX','RX'].includes(e.dir)||typeof e.hex!=='string'||!/^([0-9A-F]{2}){1,128}$/.test(e.hex))throw Error('Invalid event');last=e.ms;}return {schema:1,id:x.id,ecmId:x.ecmId,apk:x.apk,fw:x.fw,dbRevision:x.dbRevision,events:x.events.map(e=>({ms:e.ms,dir:e.dir,hex:e.hex}))};}
 return async function(r,s,u){const p=u.pathname;if(!['/ecu-db/latest','/ecu-discovery/report','/admin/ecu','/ecu-admin.js','/api/ecu-db','/api/ecu-discovery'].includes(p))return false;
 try{
 if(p==='/ecu-db/latest'&&r.method==='GET'){const c=current();return send(s,200,c.b),true;}
 if(p==='/ecu-discovery/report'&&r.method==='POST'){
   const now=Date.now();if(now-windowStart>=60000){windowStart=now;requests=0;}if(++requests>60)return json(s,429,{error:'Rate limit'}),true;
   const x=report(JSON.parse((await read(r,LOGMAX)).toString()));const f=path.join(logs,x.id+'.json');if(fs.existsSync(f)){const old=JSON.parse(fs.readFileSync(f));if(JSON.stringify(old.report)!==JSON.stringify(x))return json(s,409,{error:'Report ID conflict'}),true;return json(s,200,{ok:true,duplicate:true}),true;}
   if(fs.readdirSync(logs).filter(n=>n.endsWith('.json')).length>=1000)return json(s,507,{error:'Discovery queue full'}),true;
   atomic(f,Buffer.from(JSON.stringify({receivedAt:new Date().toISOString(),report:x})));return json(s,200,{ok:true}),true;
 }
 if(!auth(r))return json(s,401,{error:'Unauthorized'}),true;
 if(r.method==='POST'&&!originOK(r))return json(s,403,{error:'Origin rejected'}),true;
 if(p==='/admin/ecu'&&r.method==='GET')return send(s,200,fs.readFileSync(path.join(root,'ecu-admin.html')),'text/html; charset=utf-8'),true;
 if(p==='/ecu-admin.js'&&r.method==='GET')return send(s,200,fs.readFileSync(path.join(root,'ecu-admin.js')),'text/javascript'),true;
 if(p==='/api/ecu-db'){
   if(r.method==='GET'){const c=current().p;if(u.searchParams.get('download')==='1')return send(s,200,Buffer.from(JSON.stringify(c.profiles,null,2))),true;return json(s,200,{revision:c.revision,count:c.profiles.length}),true;}
   if(r.method==='POST'){const a=profiles(await read(r,MAX));const c=current().p;const expected=Number(u.searchParams.get('revision'));if(expected!==c.revision)throw Error('DB changed; refresh');return json(s,200,{revision:publish(a,c.revision+1),count:a.length}),true;}
 }
 if(p==='/api/ecu-discovery'){
   const id=u.searchParams.get('id');if(id&&!/^[a-f0-9-]{36}$/.test(id))throw Error('Invalid id');
   if(r.method==='GET'&&id){const f=path.join(logs,id+'.json');if(!fs.existsSync(f))return json(s,404,{error:'Not found'}),true;return send(s,200,fs.readFileSync(f)),true;}
   if(r.method==='POST'&&id){const f=path.join(logs,id+'.json');if(fs.existsSync(f))fs.unlinkSync(f);return json(s,200,{ok:true}),true;}
   if(r.method==='GET'){const a=fs.readdirSync(logs).filter(n=>n.endsWith('.json')).map(n=>{const x=JSON.parse(fs.readFileSync(path.join(logs,n)));return {id:x.report.id,ecmId:x.report.ecmId,receivedAt:x.receivedAt,events:x.report.events.length,apk:x.report.apk,fw:x.report.fw};});a.sort((a,b)=>b.receivedAt.localeCompare(a.receivedAt));return json(s,200,{total:a.length,reports:a}),true;}
 }
 return json(s,405,{error:'Method not allowed'}),true;
 }catch(e){if(!s.headersSent&&!s.destroyed)json(s,400,{error:e.message});return true;}
 };
};
