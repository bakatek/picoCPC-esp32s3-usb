#pragma once
#include <pgmspace.h>

// Page /files : fichiers de la PicoCPC (toute la SD, et la cle USB dans /USB) par la liaison serie.
static const char FILES_HTML[] PROGMEM = R"HTMLPAGE(<!doctype html>
<html lang="fr"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>PicoCPC · Fichiers</title>
<style>
:root{--bg:#14161a;--card:#1d2026;--line:#2c313a;--tx:#e6e8ec;--mut:#8b93a1;--ac:#4cc2ff;--ok:#4cd388;--bad:#ff6b6b}
@media(prefers-color-scheme:light){:root{--bg:#f3f4f7;--card:#fff;--line:#dcdfe5;--tx:#1b1e24;--mut:#667085;--ac:#0a7bd6;--ok:#12874f;--bad:#c53030}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--tx);font:15px/1.45 system-ui,sans-serif}
header{padding:14px 16px;display:flex;flex-wrap:wrap;gap:10px;align-items:center;border-bottom:1px solid var(--line)}
h1{font-size:18px;margin:0 8px 0 0}a{color:var(--ac)}
main{max-width:980px;margin:0 auto;padding:16px;display:grid;gap:16px}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px}
button{background:var(--ac);color:#fff;border:0;border-radius:7px;padding:6px 12px;font:inherit;cursor:pointer}
button.sec{background:transparent;color:var(--tx);border:1px solid var(--line)}
button.del{background:transparent;color:var(--bad);border:1px solid var(--line)}
button:disabled{opacity:.5;cursor:default}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
#path{font-family:ui-monospace,monospace;flex:1;min-width:200px;padding:6px 8px;border:1px solid var(--line);border-radius:7px;background:var(--bg);color:var(--tx)}
#drop{border:2px dashed var(--line);border-radius:10px;padding:16px;text-align:center;color:var(--mut);margin:10px 0;cursor:pointer}
#drop.over{border-color:var(--ac);color:var(--ac)}
table{width:100%;border-collapse:collapse}td,th{padding:6px 8px;border-bottom:1px solid var(--line);text-align:left;vertical-align:middle}
th{color:var(--mut);font-weight:500;font-size:12px}td.n{text-align:right;white-space:nowrap}td.act{text-align:right;white-space:nowrap}
td.act button{padding:3px 8px;font-size:13px}
.dir{cursor:pointer;color:var(--ac)}.mut{color:var(--mut);font-size:13px}
.msg{min-height:20px;font-size:13px}.msg.bad{color:var(--bad)}.msg.ok{color:var(--ok)}
.bar{height:8px;background:var(--line);border-radius:5px;overflow:hidden;margin:6px 0;display:none}.bar>i{display:block;height:100%;width:0;background:var(--ac)}
</style></head><body>
<header><h1>PicoCPC · Fichiers</h1><a href="/">← Pont USB</a>
<span class="mut">SD de la PicoCPC ; la clé USB est le dossier <b>/USB</b></span></header>
<main>
<section>
 <div class="row">
  <button class="sec" onclick="go('0:/')">SD /</button>
  <button class="sec" onclick="go('0:/USB')">Clé USB</button>
  <button class="sec" onclick="go('0:/Floppy')">Floppy</button>
  <button class="sec" onclick="go('0:/HDD')">HDD</button>
  <button class="sec" onclick="go('0:/SNAPSHOT')">SNAPSHOT</button>
  <button class="sec" onclick="go('0:/Cartridge')">Cartridge</button>
 </div>
 <div class="row" style="margin-top:10px">
  <button class="sec" onclick="up()" title="Dossier parent">↑</button>
  <input id="path" value="0:/" onkeydown="if(event.key=='Enter')go(this.value)">
  <button class="sec" onclick="load()">Actualiser</button>
  <button class="sec" onclick="mkdir()">Nouveau dossier</button>
 </div>
 <div id="drop">Déposer des fichiers ici, ou cliquer pour choisir : envoi dans le dossier affiché</div>
 <input type="file" id="pick" multiple hidden>
 <div class="bar" id="bar"><i></i></div>
 <div class="msg" id="msg"></div>
 <div class="row" id="selbar" style="display:none;margin:6px 0">
  <span class="mut" id="selcount"></span>
  <button class="sec" onclick="moveSel()">Déplacer vers…</button>
  <button class="del" onclick="delSel()">Effacer</button>
 </div>
 <table><thead><tr><th style="width:24px"><input type="checkbox" id="all" onchange="selAll(this.checked)"></th><th>Nom</th><th class="n">Taille</th><th></th></tr></thead>
 <tbody id="list"></tbody></table>
</section>
<section class="mut">
 Déplacer un fichier entre la SD et la clé le copie puis efface l'original (les dossiers ne passent pas d'un support à l'autre).
 Les fichiers de la clé émulée par ce pont sont aussi sur la <a href="/">page principale</a>.
 Pendant un envoi, les outils du PC qui passent par le relais (port 2323) attendent.
</section>
</main>
<script>
let cur='0:/',files=[];
const $=id=>document.getElementById(id);
function msg(t,c){const m=$('msg');m.textContent=t||'';m.className='msg '+(c||'')}
function join(d,n){return d.endsWith('/')?d+n:d+'/'+n}
function norm(p){p=p.trim();if(!p.startsWith('0:'))p='0:'+(p.startsWith('/')?'':'/')+p;if(p=='0:')p='0:/';if(p.length>3&&p.endsWith('/'))p=p.slice(0,-1);return p}
function size(n){return n<1024?n+' o':n<1048576?(n/1024).toFixed(n<10240?1:0)+' Ko':(n/1048576).toFixed(1)+' Mo'}
function go(p){cur=norm(p);$('path').value=cur;load()}
function up(){if(cur=='0:/')return;const i=cur.lastIndexOf('/');go(i<=2?'0:/':cur.slice(0,i))}
async function post(u){const r=await fetch(u,{method:'POST'});let j={};try{j=await r.json()}catch(e){}if(!r.ok||!j.ok)throw new Error(j.error||('HTTP '+r.status));return j}
async function load(){
 msg('Lecture…');
 try{
  const r=await fetch('/api/pico/ls?path='+encodeURIComponent(cur));const j=await r.json();
  if(!j.ok)throw new Error(j.error);
  files=j.files.sort((a,b)=>(b.dir-a.dir)||a.name.localeCompare(b.name,'fr',{sensitivity:'base'}));
  draw();msg(files.length+' élément(s)');
 }catch(e){files=[];draw();msg(e.message,'bad')}
}
function draw(){
 const tb=$('list');tb.innerHTML='';$('all').checked=false;
 for(const f of files){
  const tr=document.createElement('tr');
  const c0=document.createElement('td'),cb=document.createElement('input');cb.type='checkbox';cb.dataset.n=f.name;cb.onchange=selUpd;c0.appendChild(cb);
  const c1=document.createElement('td');
  if(f.dir){c1.textContent='['+f.name+']';c1.className='dir';c1.onclick=()=>go(join(cur,f.name))}
  else{const a=document.createElement('a');a.href='/api/pico/get?path='+encodeURIComponent(join(cur,f.name));a.textContent=f.name;a.download=f.name;c1.appendChild(a)}
  const c2=document.createElement('td');c2.className='n';c2.textContent=f.dir?'':size(f.size);
  const c3=document.createElement('td');c3.className='act';
  const b1=document.createElement('button');b1.className='sec';b1.textContent='Renommer';b1.onclick=()=>ren(f.name);
  const b2=document.createElement('button');b2.className='sec';b2.textContent='Déplacer';b2.onclick=()=>move([f.name]);
  const b3=document.createElement('button');b3.className='del';b3.textContent='Effacer';b3.onclick=()=>del([f.name]);
  c3.append(b1,' ',b2,' ',b3);
  tr.append(c0,c1,c2,c3);tb.appendChild(tr);
 }
 selUpd();
}
function sel(){return [...document.querySelectorAll('#list input:checked')].map(c=>c.dataset.n)}
function selUpd(){const n=sel().length;$('selbar').style.display=n?'flex':'none';$('selcount').textContent=n+' sélectionné(s)'}
function selAll(v){document.querySelectorAll('#list input').forEach(c=>c.checked=v);selUpd()}
async function ren(n){
 const t=prompt('Nouveau nom pour « '+n+' »',n);if(!t||t==n)return;
 try{await post('/api/pico/cmd?op=mv&a='+encodeURIComponent(join(cur,n))+'&b='+encodeURIComponent(join(cur,t)));msg('Renommé','ok')}catch(e){msg(e.message,'bad')}
 load();
}
async function move(names){
 let d=prompt('Déplacer '+(names.length>1?names.length+' éléments':'« '+names[0]+' »')+' vers le dossier :',cur.startsWith('0:/USB')?'0:/':'0:/USB');
 if(!d)return;d=norm(d);if(d==cur)return;
 let ok=0;
 for(const n of names){
  msg('Déplacement de '+n+'…');
  try{await post('/api/pico/cmd?op=mv&a='+encodeURIComponent(join(cur,n))+'&b='+encodeURIComponent(join(d,n)));ok++}
  catch(e){msg(n+' : '+e.message,'bad');await load();return}
 }
 await load();msg(ok+' déplacé(s) vers '+d,'ok');
}
async function del(names){
 if(!confirm('Effacer '+(names.length>1?names.length+' éléments':'« '+names[0]+' »')+' ? (un dossier doit être vide)'))return;
 let ok=0;
 for(const n of names){try{await post('/api/pico/cmd?op=del&a='+encodeURIComponent(join(cur,n)));ok++}catch(e){msg(n+' : '+e.message,'bad');await load();return}}
 await load();msg(ok+' effacé(s)','ok');
}
function moveSel(){const s=sel();if(s.length)move(s)}
function delSel(){const s=sel();if(s.length)del(s)}
async function mkdir(){
 const n=prompt('Nom du nouveau dossier');if(!n)return;
 try{await post('/api/pico/cmd?op=mkdir&a='+encodeURIComponent(join(cur,n)));msg('Dossier créé','ok')}catch(e){msg(e.message,'bad')}
 load();
}
function send(f){return new Promise((res,rej)=>{
 const x=new XMLHttpRequest(),fd=new FormData();fd.append('file',f,f.name);
 x.open('POST','/api/pico/put?path='+encodeURIComponent(cur)+'&size='+f.size);
 x.upload.onprogress=e=>{if(e.lengthComputable)$('bar').firstChild.style.width=(100*e.loaded/e.total)+'%'};
 x.onload=()=>{let j={};try{j=JSON.parse(x.responseText)}catch(e){}(x.status==200&&j.ok)?res():rej(new Error(j.error||('HTTP '+x.status)))};
 x.onerror=()=>rej(new Error('réseau'));x.send(fd);
})}
async function upload(list){
 const fs=[...list];if(!fs.length)return;
 $('bar').style.display='block';let ok=0;
 for(const f of fs){
  msg('Envoi de '+f.name+' ('+size(f.size)+')…');$('bar').firstChild.style.width='0';
  const t0=Date.now();
  try{await send(f);ok++}catch(e){msg(f.name+' : '+e.message,'bad');$('bar').style.display='none';await load();return}
 }
 $('bar').style.display='none';await load();msg(ok+' fichier(s) envoyé(s) dans '+cur,'ok');
}
const dr=$('drop');
dr.onclick=()=>$('pick').click();
$('pick').onchange=e=>{upload(e.target.files);e.target.value=''};
dr.ondragover=e=>{e.preventDefault();dr.classList.add('over')};
dr.ondragleave=()=>dr.classList.remove('over');
dr.ondrop=e=>{e.preventDefault();dr.classList.remove('over');upload(e.dataTransfer.files)};
const q=new URLSearchParams(location.search).get('path');go(q||'0:/');
</script></body></html>)HTMLPAGE";
