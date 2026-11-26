// System Admin portal. Needs the device to have been double-reset (server enforces it) + login.
const $=id=>document.getElementById(id);
const show=(id,on)=>$(id).classList.toggle('hide',!on);
const msg=(id,t,ok)=>{const e=$(id);e.textContent=t;e.className='msg '+(ok?'ok':'bad')};
document.querySelectorAll('[data-password-toggle]').forEach(button=>button.onclick=()=>{
  const input=$(button.dataset.passwordToggle),visible=input.type==='password';
  input.type=visible?'text':'password';
  button.setAttribute('aria-label',visible?'Hide password':'Show password');
  button.setAttribute('aria-pressed',String(visible));
});
let tk='';try{tk=sessionStorage.getItem('tk')||''}catch(e){}
async function api(url,body){
  const o={headers:{'X-Token':tk}};
  if(body!==undefined){o.method='POST';o.headers['Content-Type']='application/json';o.body=JSON.stringify(body)}
  try{const r=await fetch(url,o);let j={};try{j=await r.json()}catch(e){}j._ok=r.ok;j._code=r.status;
    if(r.status===401||r.status===403)lock();return j}catch(e){return{_ok:false,_net:true}}
}
function lock(){show('main',false);show('login',true)}
let tab='mqtt';
document.querySelectorAll('#tabs button').forEach(b=>b.onclick=()=>{
  tab=b.dataset.t;
  document.querySelectorAll('#tabs button').forEach(x=>x.classList.toggle('on',x===b));
  ['mqtt','sens','fw','reset'].forEach(t=>show('t-'+t,t===tab));
  if(tab==='sens'){sensors();cfg()}
  if(tab==='fw')fw();
});
let left=0;
async function info(){const j=await fetch('/api/info').then(r=>r.json()).catch(()=>({}));if(j.left!==undefined)left=j.left}
setInterval(()=>{if(left>0)left--;$('left').textContent=String((left/60)|0).padStart(2,'0')+':'+String(left%60).padStart(2,'0')},1000);
setInterval(info,30000);

// ---- login ----
$('lgo').onclick=async()=>{
  const r=await api('/api/admin/login',{user:$('lu').value,pass:$('lp').value});
  if(!r.token)return msg('lmsg',r.err||'Login failed',false);
  tk=r.token;try{sessionStorage.setItem('tk',tk)}catch(e){}
  $('lp').value='';enter();
};
async function enter(){show('login',false);show('main',true);await mqtt();await cfg()}

// ---- MQTT tab ----
async function mqtt(){
  const j=await api('/api/admin/mqtt');if(j._ok===false)return;
  $('dh').textContent=j.defHost;$('dp').textContent=j.defPort;
  $('ch').textContent=j.host;$('cp').textContent=j.port;$('cs').textContent=j.custom?'Custom':'Default';
  $('mh').value=j.custom?j.host:'';$('mp').value=j.custom?j.port:'';
}
$('m-save').onclick=async()=>{
  const h=$('mh').value.trim(),p=parseInt($('mp').value,10)||0;
  if(!h)return msg('m-msg','Enter the base URL (or press Use defaults)',false);
  const r=await api('/api/admin/mqtt',{host:h,port:p});
  if(r._ok===false)return msg('m-msg',r.err||'Failed',false);
  msg('m-msg','Saved. The device is reconnecting to the broker.',true);mqtt();
};
$('m-def').onclick=async()=>{
  const r=await api('/api/admin/mqtt',{host:'',port:0});
  if(r._ok===false)return msg('m-msg',r.err||'Failed',false);
  msg('m-msg','Defaults restored.',true);mqtt();
};

// ---- Sensor tab ----
async function sensors(){
  if(tab!=='sens')return;
  const j=await api('/api/sensors');if(j._net)return;
  $('s1').textContent=j.sensor1;$('s2').textContent=j.sensor2;$('s3').textContent=j.sensor3;
  $('s4').textContent=j.sensor4;$('s5').textContent=j.sensor5;$('act').textContent=j.act?'ON':'OFF';
}
setInterval(sensors,3000);
const act=async on=>{const r=await api('/api/actuator',{on});if(r.act!==undefined)$('act').textContent=r.act?'ON':'OFF'};
$('act-on').onclick=()=>act(1);$('act-off').onclick=()=>act(0);
async function cfg(){const j=await api('/api/admin/sensor');if(j.interval){$('ivc').textContent=j.interval+' s';$('iv').value=j.interval}}
$('iv-save').onclick=async()=>{
  const r=await api('/api/admin/sensor',{interval:parseInt($('iv').value,10)||0});
  if(r._ok===false)return msg('iv-msg',r.err||'Failed',false);
  msg('iv-msg','Saved.',true);$('ivc').textContent=r.interval+' s';
};

// ---- Firmware tab ----
async function fw(){const j=await api('/api/admin/fw');if(j.ver)$('fv').textContent=j.ver}
$('fw-check').onclick=async()=>{
  const r=await api('/api/admin/fw/check',{});
  if(r._ok===false)return msg('fw-msg',r.err||'Failed',false);
  msg('fw-msg','Check started. If an update is found the device flashes and restarts.',true);
};
$('fw-up').onclick=()=>{
  const f=$('fw-file').files[0],v=$('fw-ver').value.trim();
  if(!/^[0-9A-Za-z._-]{1,15}$/.test(v))return msg('up-msg','Enter a version label (max 15 characters)',false);
  if(!f)return msg('up-msg','Choose a .bin file',false);
  if(!/\.bin$/i.test(f.name))return msg('up-msg','File must be a .bin',false);
  if(!confirm('Flash '+f.name+' as version '+v+'? The device will restart.'))return;
  const x=new XMLHttpRequest(),fd=new FormData();let full=false;
  fd.append('fw',f,f.name);
  x.open('POST','/api/admin/fw/upload?v='+encodeURIComponent(v));
  x.setRequestHeader('X-Token',tk);
  $('fw-up').disabled=true;
  x.upload.onprogress=e=>{if(e.lengthComputable){full=e.loaded>=e.total;msg('up-msg','Uploading '+((e.loaded*100/e.total)|0)+'%',true)}};
  x.onload=()=>{
    $('fw-up').disabled=false;
    if(x.status===401||x.status===403)return lock();
    if(x.status===200){
      document.body.innerHTML='<div class="wrap"><div class="card"><h2>Firmware flashed</h2><p class="t">The device is restarting with version '+v.replace(/[<>&]/g,'')+'.</p></div></div>';
      return;
    }
    let e='Flash failed';try{e=JSON.parse(x.responseText).err||e}catch(_){}
    msg('up-msg',e,false);
  };
  x.onerror=()=>{
    $('fw-up').disabled=false;
    msg('up-msg',full?'Connection lost after upload. The device may be restarting; reconnect and check the version.':'Upload request failed.',false);
  };
  x.send(fd);
};

// ---- Reset tab ----
$('reset').onclick=async()=>{
  if(!confirm('Erase ALL saved settings and restart the device?'))return;
  const r=await api('/api/admin/reset',{});
  if(r._ok===false)return msg('r-msg',r.err||'Failed',false);
  document.body.innerHTML='<div class="wrap"><div class="card"><h2>Resetting…</h2><p class="t">The device is restarting. The AP will open again if no Wi-Fi is saved.</p></div></div>';
};

// ---- Exit ----
$('exit').onclick=async()=>{
  if(!confirm('Close the device Wi-Fi (AP) now?'))return;
  await api('/api/exit',{});
  document.body.innerHTML='<div class="wrap"><div class="card"><h2>AP mode closed</h2><p class="t">Double-reset the device to unlock System Admin again.</p></div></div>';
};

info();
if(tk){api('/api/admin/mqtt').then(j=>{if(j._ok!==false)enter()})}