'use strict';
const $=id=>document.getElementById(id);
const kinds=['apk','firmware'];
const names={apk:'Android APK',firmware:'Scanner Firmware'};
let state=null, busy=false, refreshing=false, refreshAgain=false, revision=0;
function el(tag,cls,text){const n=document.createElement(tag);if(cls)n.className=cls;if(text!==undefined)n.textContent=text;return n;}
function notice(text,error=false){$('status').hidden=!text;$('status').textContent=text;$('status').className='notice '+(error?'error':'ok');}
async function request(url,options={}){
  const r=await fetch(url,{...options,credentials:'same-origin',cache:'no-store'});
  if(r.status===401){location.href='/admin';throw Error('Session expired');}
  const j=await r.json();if(!r.ok)throw Error(j.error||'HTTP '+r.status);return j;
}
function isPublishedDraft(d,p){return d&&p&&d.sha256===p.sha256&&d.url===p.url&&d.versionCode===p.versionCode&&d.minApkVersionCode===p.minApkVersionCode;}
function versionGreater(a,b){const x=a.split('.').map(Number),y=b.split('.').map(Number);for(let i=0;i<3;i++)if(x[i]!==y[i])return x[i]>y[i];return false;}
function addButton(parent,text,cls,fn,disabled=false){const b=el('button',cls,text);b.type='button';b.disabled=disabled;b.onclick=fn;parent.append(b);return b;}
function card(k,d,draft){const c=el('article','release-card');const h=el('div','card-heading');h.append(el('h3','',names[k]),el('span','pill '+(d?(draft?'draft':'active'):'empty'),d?(draft?'DRAFT':'PUBLISHED'):'KOSONG'));c.append(h);
  if(!d){c.append(el('p','muted empty-copy',draft?'Belum ada draft. Upload dari script build atau upload manual.':'Belum ada rilis aktif.'));return c;}
  c.append(el('div','release-version','v'+d.version),el('p','meta',k==='apk'?'Version code: '+d.versionCode:'Board: '+(d.board||'ECUPRO-C3')+' · Min APK code: '+d.minApkVersionCode));
  if(k==='firmware'&&d.format==='EDP1')c.append(el('p','meta','DELTA '+d.baseVersion+' → '+d.version+' · '+(d.patchSize/1024).toFixed(1)+' KiB / '+(d.targetSize/1024).toFixed(1)+' KiB full'));
  if(d.changelog)c.append(el('p','release-notes',d.changelog));
  const hash=el('details','hash');hash.append(el('summary','','SHA256'),el('code','',d.sha256));c.append(hash);
  if(k==='apk')addButton(c,'Edit Changelog','outline',()=>editNotes(d,draft),busy);
  if(!draft){if(k==='firmware'&&!state.allowFw)c.append(el('p','warn','Distribusi firmware publik terkunci.'));return c;}
  c.append(el('p','upload-ok','✓ Upload selesai'));
  let blocked='';const p=state.published?.[k];
  if(k==='firmware'&&!state.allowFw)blocked='Publish FW terkunci: cek OTA public key dan ALLOW_PUBLIC_FW.';
  else if(k==='firmware'&&d.format!=='EDP1')blocked='Upload signed delta melalui release-fw.js.';
  else if(p&&(k==='apk'?d.versionCode<=p.versionCode:!versionGreater(d.version,p.version)))blocked='Versi harus lebih tinggi dari rilis aktif.';
  else if(k==='firmware'&&(!state.published?.apk||state.published.apk.versionCode<d.minApkVersionCode))blocked='Publish APK yang kompatibel terlebih dahulu.';
  if(blocked)c.append(el('p','warn',blocked));
  const actions=el('div','card-actions');addButton(actions,'Hapus draft','danger-outline',()=>mutate('delete',k,d),busy);addButton(actions,'Publish','publish',()=>mutate('publish',k,d),busy||!!blocked);c.append(actions);return c;
}
function render(){if(!state)return;// unchanged polls do not rerender
  $('published').replaceChildren(...kinds.map(k=>card(k,state.published?.[k],false)));
  $('drafts').replaceChildren(...kinds.map(k=>{const d=state.drafts?.[k];return card(k,isPublishedDraft(d,state.published?.[k])?null:d,true);}));
}
async function refresh(){if(refreshing){refreshAgain=true;return;}refreshing=true;const started=revision;try{const next=await request('/api/state');if(started!==revision){refreshAgain=true;return;}const changed=JSON.stringify(next)!==JSON.stringify(state);state=next;if(changed)render();$('connection').textContent='Server online';$('connection').className='connection online';$('updated').textContent=' · '+new Date().toLocaleTimeString('id-ID');}catch(e){$('connection').textContent='Koneksi gagal';$('connection').className='connection offline';$('updated').textContent=' · data terakhir';}finally{refreshing=false;if(refreshAgain){refreshAgain=false;void refresh();}}}
function setBusy(v){busy=v;$('upload').disabled=v;$('logout').disabled=v;render();}
async function mutate(action,k,d){if(busy)return;const verb=action==='publish'?'Publish':'Hapus draft';if(!confirm(verb+' '+names[k]+' v'+d.version+'?'+(action==='publish'?' Rilis akan tersedia bagi pengguna.':'')))return;setBusy(true);revision++;try{await request('/api/'+action+'/'+k+'?sha256='+encodeURIComponent(d.sha256),{method:'POST'});notice(action==='publish'?'Berhasil publish '+names[k]+' v'+d.version:'Draft dihapus. Rilis aktif tidak berubah.');}catch(e){notice(e.message,true);}finally{revision++;setBusy(false);await refresh();}}
async function editNotes(d,draft){if(busy)return;const notes=prompt('Changelog publik APK v'+d.version,d.changelog||'');if(notes===null)return;if(!notes.trim()||notes.length>2000)return notice('Changelog wajib diisi (maks. 2000 karakter).',true);setBusy(true);revision++;try{await request('/api/changelog/apk',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({slot:draft?'drafts':'published',sha256:d.sha256,versionCode:d.versionCode,previous:d.changelog,notes})});notice('Changelog disimpan. File APK tidak berubah.');}catch(e){notice(e.message,true);}finally{revision++;setBusy(false);await refresh();}}
$('refresh').onclick=()=>refresh();
$('kind').onchange=()=>{$('file').value='';$('file').accept=$('kind').value==='apk'?'.apk':'.bin';$('code-label').textContent=$('kind').value==='apk'?'APK versionCode':'Minimum APK versionCode';};
$('upload-form').onsubmit=e=>{e.preventDefault();if(busy)return;const f=$('file').files[0];if(!f)return;const k=$('kind').value;const limit=k==='apk'?64*1024*1024:4*1024*1024;if(f.size>limit)return notice('File melebihi batas upload.',true);const q=new URLSearchParams({version:$('version').value,code:$('code').value,notes:$('notes').value});const x=new XMLHttpRequest();x.open('POST','/api/upload/'+k+'?'+q);setBusy(true);revision++;$('progress').hidden=false;$('progress').value=0;notice('Mengunggah draft…');x.upload.onprogress=e=>{if(e.lengthComputable)$('progress').value=100*e.loaded/e.total;};const finish=async()=>{revision++;setBusy(false);await refresh();};x.onload=()=>{if(x.status===401){location.href='/admin';return;}if(x.status===200){notice('Draft berhasil di-upload. Publish setelah pengujian.');$('file').value='';$('progress').value=100;}else{let m='Upload gagal: HTTP '+x.status;try{m=JSON.parse(x.responseText).error||m;}catch{}notice(m,true);}void finish();};x.onerror=()=>{notice('Upload gagal: koneksi terputus.',true);void finish();};x.send(f);};
$('logout').onclick=async()=>{try{await request('/api/logout',{method:'POST'});location.href='/admin';}catch(e){notice(e.message,true);}};
void refresh();setInterval(()=>{if(!document.hidden&&!busy)void refresh();},5000);document.addEventListener('visibilitychange',()=>{if(!document.hidden&&!busy)void refresh();});
