// Customer portal. Plain JS, no libraries. All data comes from /api/* on the device.
const $=id=>document.getElementById(id);
const show=(id,on)=>$(id).classList.toggle('hide',!on);
const msg=(id,t,ok)=>{const e=$(id);e.textContent=t;e.className='msg '+(ok?'ok':'bad')};
document.querySelectorAll('[data-password-toggle]').forEach(button=>button.onclick=()=>{
  const input=$(button.dataset.passwordToggle),visible=input.type==='password';
  input.type=visible?'text':'password';
  button.setAttribute('aria-label',visible?'Hide password':'Show password');
  button.setAttribute('aria-pressed',String(visible));
});
async function api(url,body){
  const o=body===undefined?{}:{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)};
  try{const r=await fetch(url,o);let j={};try{j=await r.json()}catch(e){}j._ok=r.ok;return j}catch(e){return{_ok:false,_net:true}}
}
const fmt=s=>{s=Math.max(0,s|0);const h=(s/3600)|0,m=((s%3600)/60)|0;return(h?h+'h ':'')+m+'m '+(s%60)+'s'};

// ---- tabs ----
let tab='wifi';
document.querySelectorAll('#tabs button').forEach(b=>b.onclick=()=>{
  tab=b.dataset.t;
  document.querySelectorAll('#tabs button').forEach(x=>x.classList.toggle('on',x===b));
  ['wifi','user','sens'].forEach(t=>show('t-'+t,t===tab));
  if(tab==='sens')sensors();
});

// ---- header + AP timer ----
let left=0;
async function info(){const j=await api('/api/info');if(j.dev)$('dev').textContent=j.dev;if(j.left!==undefined)left=j.left}
setInterval(()=>{if(left>0)left--;$('left').textContent=String((left/60)|0).padStart(2,'0')+':'+String(left%60).padStart(2,'0')},1000);
setInterval(info,30000);

// ---- Wifi tab ----
let wifiPoll=null,sinceBase=0,sinceAt=0;
async function nets(refresh){
  const j=await api('/api/networks'+(refresh?'?refresh=1':''));
  const s=$('nets');
  if(j.list&&j.list.length){
    s.innerHTML='<option value="">Select a network…</option>'+j.list.map(n=>`<option value="${n.s.replace(/"/g,'&quot;')}">${n.s.replace(/</g,'&lt;')} (${n.r} dBm)</option>`).join('');
  }
  if(j.scanning)setTimeout(()=>nets(false),2000);
  else if(j.scanFailed)s.innerHTML='<option value="">Scan failed — tap Rescan networks</option>';
  else if(!(j.list&&j.list.length))s.innerHTML='<option value="">No networks found</option>';
}
$('nets').onchange=()=>{if($('nets').value)$('ssid').value=$('nets').value};
$('wf-rescan').onclick=()=>{$('nets').innerHTML='<option>Scanning…</option>';nets(true)};
async function wifi(){
  const j=await api('/api/wifi');
  if(j._net)return j;
  if(j.connected){
    $('v-ssid').textContent=j.ssid;$('v-rssi').textContent=j.rssi+' dBm';$('v-mac').textContent=j.mac;
    sinceBase=j.since;sinceAt=Date.now();
    if(j.state!=='connecting'&&!editingWifi){show('wf-form',false);show('wf-view',true)}
  }else if(!editingWifi){show('wf-form',true);show('wf-view',false);$('wf-cancel').classList.add('hide')}
  return j;
}
let editingWifi=false;
setInterval(()=>{if(!$('wf-view').classList.contains('hide'))$('v-since').textContent=fmt(sinceBase+(Date.now()-sinceAt)/1000)},1000);
$('wf-edit').onclick=()=>{editingWifi=true;show('wf-view',false);show('wf-form',true);show('wf-cancel',true);nets(false)};
$('wf-cancel').onclick=()=>{editingWifi=false;wifi()};
$('wf-save').onclick=async()=>{
  const ssid=$('ssid').value.trim(),pass=$('pass').value;
  if(!ssid)return msg('wf-msg','Enter the Wi-Fi name',false);
  $('wf-save').disabled=true;msg('wf-msg','Connecting… the page may reconnect for a moment.',true);
  const r=await api('/api/wifi',{ssid,pass});
  if(r._ok===false&&!r._net){$('wf-save').disabled=false;return msg('wf-msg',r.err||'Failed',false)}
  let tries=0;clearInterval(wifiPoll);
  wifiPoll=setInterval(async()=>{
    const j=await wifi();tries++;
    if(j&&!j._net&&j.state==='ok'){clearInterval(wifiPoll);editingWifi=false;$('wf-save').disabled=false;$('pass').value='';msg('wf-msg','',true);wifi()}
    else if(j&&!j._net&&j.state==='fail'){clearInterval(wifiPoll);$('wf-save').disabled=false;msg('wf-msg','Could not connect. Check the name and password.',false)}
    else if(tries>30){clearInterval(wifiPoll);$('wf-save').disabled=false;msg('wf-msg','No answer — reconnect to the device Wi-Fi and reopen this page.',false)}
  },2000);
};

// ---- User tab ----
let editingUser=false;
function userView(u){
  $('u-name').textContent=u.name;$('u-email').textContent=u.email;$('u-mobile').textContent=u.mobile;
  $('u-ts').textContent=new Date(u.ts*1000).toLocaleString();
  show('us-form',false);show('us-view',true);
}
async function user(){
  const u=await api('/api/user');
  if(u.saved&&!editingUser)userView(u);
  else if(!u.saved){show('us-form',true);show('us-view',false)}
  return u;
}
$('us-edit').onclick=async()=>{
  const u=await api('/api/user');
  $('name').value=u.name||'';$('email').value=u.email||'';$('mobile').value=u.mobile||'';
  editingUser=true;show('us-view',false);show('us-form',true);show('us-cancel',true);
};
$('us-cancel').onclick=()=>{editingUser=false;user()};
$('us-save').onclick=async()=>{
  $('us-save').disabled=true;
  const u=await api('/api/user',{name:$('name').value.trim(),email:$('email').value.trim(),mobile:$('mobile').value.trim(),ts:Math.floor(Date.now()/1000)});
  $('us-save').disabled=false;
  if(u._ok===false)return msg('us-msg',u.err||'Could not save',false);
  editingUser=false;msg('us-msg','',true);userView(u);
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

// ---- Exit from AP mode ----
$('exit').onclick=async()=>{
  if(!confirm('Close the device Wi-Fi (AP) now?'))return;
  await api('/api/exit',{});
  document.body.innerHTML='<div class="wrap"><div class="card"><h2>AP mode closed</h2><p class="t">The device is running normally. Short-press its button to open the AP again.</p></div></div>';
};

info();wifi();user();nets(false);
