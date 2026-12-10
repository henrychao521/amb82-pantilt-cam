// ptcam 操作頁（板子自己提供；手機或電腦瀏覽器開 http://<任一台的 IP>/）。一頁控制同一個區網下的所有雲台。
const char PT_PAGE[] = R"HTML(<!doctype html><html lang="zh-Hant"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>雲台同步紀錄</title><style>
:root{--ink:#1c2321;--mut:#66706c;--line:#d5dbd8;--bg:#f4f5f2;--card:#fff;--acc:#0b6e5f;--bad:#b3261e}
*{box-sizing:border-box}body{margin:0;font:15px/1.6 -apple-system,"PingFang TC","Noto Sans TC",sans-serif;color:var(--ink);background:var(--bg)}
main{max-width:1080px;margin:0 auto;padding:16px}h1{font-size:20px;font-weight:600;margin:4px 0 12px}h2{font-size:15px;font-weight:600;margin:0 0 8px}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px;margin-bottom:14px}
button{font:inherit;min-height:40px;padding:6px 14px;border:1px solid var(--line);border-radius:8px;background:#fff;color:var(--ink)}
button.p{background:var(--acc);border-color:var(--acc);color:#fff}button.d{color:var(--bad);border-color:var(--bad)}button:disabled{opacity:.45}
input{font:inherit;min-height:40px;padding:6px 10px;border:1px solid var(--line);border-radius:8px;width:100%}label{display:block;font-size:13px;color:var(--mut);margin-top:8px}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:end}.row>div{flex:1 1 120px}.mut{color:var(--mut);font-size:13px}.num{font-variant-numeric:tabular-nums}
#units{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:14px}
.u{border:1px solid var(--line);border-radius:10px;padding:10px}.v{position:relative;aspect-ratio:16/9;background:#111;border-radius:6px;overflow:hidden}.v.s{aspect-ratio:9/16;max-width:320px;margin:0 auto}.r{position:absolute;top:50%;left:50%;width:100%;transform:translate(-50%,-50%)}.v.s .r{width:177.78%}.r img{width:100%;display:block}.bx{position:absolute;border:2px solid #ffd21f;display:none}select{font:inherit;min-height:40px;padding:6px 8px;border:1px solid var(--line);border-radius:8px;background:#fff}
.u h3{font-size:15px;font-weight:600;margin:0 0 6px;display:flex;justify-content:space-between;gap:8px}.pad{display:grid;grid-template-columns:repeat(3,1fr);gap:6px;margin-top:8px}
.st{font-size:13px;margin-top:6px}.bad{color:var(--bad)}.ok{color:var(--acc)}table{border-collapse:collapse;width:100%;font-size:13px}td,th{padding:4px 6px;border-bottom:1px solid var(--line);text-align:left}
</style></head><body><main>
<h1>雲台同步紀錄</h1>
<section><h2>同步錄影</h2>
<div class="row"><div><label for="sec">錄影長度（秒，5～600）</label><input id="sec" type="number" value="30" min="5" max="600"></div>
<div><label for="tag">這段的名稱（可不填）</label><input id="tag" maxlength="40"></div>
<div><button class="p" id="go">對時並同時開錄</button></div><div><button class="d" id="stop">全部停止</button></div><div><button id="sync">只對時</button></div></div>
<p class="mut" id="msg">按下後會先逐台對時，再讓每一台在 3 秒後的同一個時刻開始錄，影片存在各台的 SD 卡。</p></section>
<section><h2>定時拍攝</h2>
<div class="row"><div><label for="lev">每隔幾秒拍一張（2～3600）</label><input id="lev" type="number" value="10" min="2" max="3600"></div>
<div><label for="ln">張數（0＝拍到按停止，上限 1400）</label><input id="ln" type="number" value="0" min="0" max="1400"></div>
<div><button class="p" id="lgo">對時並開始定時拍攝</button></div><div><button class="d" id="lstop">停止定時拍攝</button></div></div>
<p class="mut" id="lmsg">照片 1280×720，存在各台 SD 卡的資料夾。對時後每台都在同一秒拍。錄影進行中那幾張會略過。</p></section>
<section><h2>各台雲台</h2><div id="units"></div><p class="mut">畫面每 1.5 秒更新一張，不是連續影像。左右每按一下轉 10 度。追蹤第一次啟動要等幾秒載入模型；黃框是板子偵測到的位置。通知：選定的對象出現時存一張照片並通知電腦（電腦要先執行 ptcam_host.py notify）。</p></section>
<section><h2>SD 卡上的影片與照片</h2><button id="lf">重新列出</button><div id="files" class="mut">還沒列出</div></section>
<section><h2>這一台的設定</h2>
<div class="row"><div><label for="cid">編號（1～9，三台要不同）</label><input id="cid" type="number" min="1" max="9"></div>
<div><label for="cname">名稱（英數字，最多 20）</label><input id="cname" maxlength="20"></div><div><button id="csave">儲存編號與名稱</button></div></div>
<label for="hs">手機熱點名稱</label><input id="hs" maxlength="32" autocomplete="off">
<label for="hp">手機熱點密碼（存在板子上，不會顯示回來）</label><input id="hp" type="password" maxlength="63" autocomplete="off">
<p><button id="hsave">儲存熱點</button> <span class="mut" id="hst"></span></p>
<p class="mut">每一台都要各自開它的頁面填一次熱點。開機時板子會輪流試家裡 Wi-Fi 與熱點。</p></section>
</main><script>
const $=id=>document.getElementById(id),U=new Map();let self=location.host;
const now=()=>performance.timeOrigin+performance.now();
async function j1(ip,p,o){const c=new AbortController(),t=setTimeout(()=>c.abort(),(o&&o.to)||4000);try{const r=await fetch('http://'+ip+p,{signal:c.signal,method:o&&o.body?'POST':'GET',body:o&&o.body,headers:o&&o.body?{'Content-Type':'application/x-www-form-urlencoded'}:undefined});return await r.json()}finally{clearTimeout(t)}}
async function j(ip,p,o){try{return await j1(ip,p,o)}catch(e){await new Promise(r=>setTimeout(r,250));return await j1(ip,p,o)}}
function card(ip){const d=document.createElement('div');d.className='u';d.innerHTML='<h3><span class="nm"></span><span class="mut num ip"></span></h3><div class="v"><div class="r"><img alt="這一台的畫面"><i class="bx"></i></div></div><div class="pad"><span></span><button data-q="dtilt=10">抬頭</button><span></span><button data-q="dpan=10">左轉</button><button data-q="home=1">回正</button><button data-q="dpan=-10">右轉</button><span></span><button data-q="dtilt=-10">低頭</button><span></span></div><p style="margin:8px 0 0;display:flex;gap:6px;flex-wrap:wrap"><button class="rt">畫面轉 90 度</button><select class="cl" aria-label="追蹤對象"><option value="0">人</option><option value="-1">任何物件</option><option value="32">球</option><option value="39">瓶子</option><option value="41">杯子</option><option value="15">貓</option><option value="16">狗</option><option value="77">泰迪熊</option></select><button class="tk">開始追蹤</button><button class="nt">開啟通知</button><button class="pa">開始巡航</button></p><p class="ps" style="margin:8px 0 0;display:flex;gap:6px;flex-wrap:wrap;align-items:center"><span class="mut">預設點</span><button data-n="1">1</button><button data-n="2">2</button><button data-n="3">3</button><button data-n="4">4</button><button class="sv">存到…</button></p><p class="im" style="margin:8px 0 0;display:flex;gap:6px;flex-wrap:wrap;align-items:center"><button data-k="rtsp">即時串流</button><button data-k="osd">時間戳</button><button data-k="ldc">變形校正</button><button data-k="wdr">寬動態</button><button data-k="gray">黑白</button><button data-k="loop">連續錄影</button><button data-k="clip">事件錄影</button><button data-b="-8">暗一點</button><button data-b="8">亮一點</button></p><div class="st num"></div>';
d.querySelectorAll('.pad button').forEach(b=>b.onclick=()=>j(ip,'/api/servo?'+b.dataset.q).catch(()=>{}));d.querySelector('.rt').onclick=()=>{const u=U.get(ip);j(ip,'/api/cfg?rot='+(((u.info&&u.info.rot_set)||0)+90)%360).catch(()=>{})};d.querySelector('.tk').onclick=async()=>{const u=U.get(ip),on=!(u.info&&u.info.trk&&u.info.trk.on),b=d.querySelector('.tk');b.disabled=true;try{const r=await j1(ip,'/api/track?on='+(on?1:0)+'&cls='+d.querySelector('.cl').value,{to:15000});if(!r.ok)alert(r.error)}catch(e){}b.disabled=false};
d.querySelector('.pa').onclick=()=>{const u=U.get(ip);j(ip,'/api/patrol?on='+(u.info&&u.info.ptz&&u.info.ptz.patrol?0:1)).catch(()=>{})};d.querySelectorAll('.ps button[data-n]').forEach(b=>b.onclick=async()=>{try{const r=await j(ip,'/api/preset?go='+b.dataset.n);if(!r.ok)alert(r.error)}catch(e){}});d.querySelector('.sv').onclick=()=>{const n=prompt('把現在的方向存成第幾個預設點？（1～8，1 號是跟丟後回去的守望點）','1');if(n)j(ip,'/api/preset?save='+encodeURIComponent(n)).then(r=>{if(!r.ok)alert(r.error)}).catch(()=>{})};
d.querySelectorAll('.im button').forEach(b=>b.onclick=async()=>{const i=U.get(ip).info||{},S=i.stream||{},M=i.img||{},k=b.dataset.k;let p;if(b.dataset.b)p='/api/image?bright='+Math.max(-64,Math.min(64,(M.bright||0)+ +b.dataset.b));else if(k==='rtsp')p='/api/stream?rtsp='+(S.rtsp?0:1);else if(k==='osd'){if(!confirm('切換時間戳會讓這一台重新開機（約一分鐘），要繼續嗎？'))return;p='/api/stream?osd='+(S.osd?0:1)}else if(k==='loop'){p='/api/rec?loop='+(i.rec&&i.rec.loop?0:1)+'&sec=300'}else if(k==='clip')p='/api/notify?clip='+(i.ev&&i.ev.clip?0:20);else if(k==='wdr')p='/api/image?wdr='+(M.wdr?0:2);else p='/api/image?'+k+'='+(M[k]?0:1);try{const r=await j1(ip,p,{to:15000});if(!r.ok)alert(r.error)}catch(e){}});
d.querySelector('.nt').onclick=async()=>{const u=U.get(ip),on=!(u.info&&u.info.ev&&u.info.ev.on),b=d.querySelector('.nt');b.disabled=true;try{const r=await j1(ip,'/api/notify?on='+(on?1:0),{to:15000});if(!r.ok)alert(r.error)}catch(e){}b.disabled=false};
d.querySelector('.cl').onchange=e=>j(ip,'/api/track?cls='+e.target.value).catch(()=>{});$('units').appendChild(d);return d}
async function poll(){let ips=[self];try{const p=await j(self,'/api/peers');p.peers.forEach(x=>ips.push(x.ip))}catch(e){}
for(const ip of ips){if(!U.has(ip))U.set(ip,{el:card(ip),off:null,rtt:null});const u=U.get(ip);try{const i=await j(ip,'/api/info');u.info=i;u.el.querySelector('.nm').textContent=(i.id?i.id+' 號　':'')+i.name;u.el.querySelector('.ip').textContent=ip;
const r=i.rec;let s='左右 '+i.pan+'°　俯仰 '+i.tilt+'°　時間來源：'+({page:'操作頁',ntp:'網路校時',none:'未對時'})[i.time_src];if(u.off!==null)s+='　誤差 '+u.off.toFixed(1)+' ms';
s+='<br>'+(r.on?'<span class="ok">錄影中 '+r.elapsed+'/'+r.sec+' 秒　'+r.file+'</span>':r.armed?'已預約，等待開錄':'待機')+(r.begin_call_ms!=='0'&&r.begin_call_ms&&r.at_ms?'　上次開錄晚 '+r.late_ms+' ms':'')+(r.error?'<br><span class="bad">'+r.error+'</span>':'');
const L=i.lapse,T=i.trk,bx=u.el.querySelector('.bx');if(L&&(L.on||L.count))s+='<br>'+(L.on?'<span class="ok">定時拍攝中</span>':'定時拍攝結束')+'　每 '+L.every+' 秒　已拍 '+L.count+' 張'+(L.skipped?'（略過 '+L.skipped+'）':'')+'　'+L.dir;
if(T&&T.nn){const D=T.det,f=D.age_ms>=0&&D.age_ms<1500;s+='<br>'+(T.on?'<span class="ok">追蹤中</span>':'偵測中（未追蹤）')+'　'+(T.fps10/10).toFixed(1)+' 次/秒　'+(f?D.name+' '+D.score+' 分':'沒看到');
bx.style.display=f?'block':'none';if(f){bx.style.left=(D.cx-D.w/2)/10+'%';bx.style.top=(D.cy-D.h/2)/10+'%';bx.style.width=D.w/10+'%';bx.style.height=D.h/10+'%'}}else bx.style.display='none';
const E=i.ev;if(E){u.el.querySelector('.nt').textContent=E.on?'關閉通知':'開啟通知';if(E.on||E.count){const l=E.last;s+='<br>通知'+(E.on?'<span class="ok">開</span>':'關')+'　'+(E.hook?'送到 '+E.hook:'尚未設定接收的電腦')+(l?'　最近：'+(l.time?l.time.slice(5,19):'')+' '+l.label+(l.file?' <a target="_blank" href="http://'+ip+'/api/get?f='+l.file+'">照片</a>':'')+(l.sent==2?' <span class="bad">沒送到</span>':''):'')}}
const Z=i.ptz;if(Z){u.el.querySelector('.pa').textContent=Z.patrol?'停止巡航':'開始巡航';const has=new Set(Z.presets.map(x=>x.n));u.el.querySelectorAll('.ps button[data-n]').forEach(b=>b.style.opacity=has.has(+b.dataset.n)?1:.4);s+='<br>雲台：'+['待命','追蹤中','巡航中','已回守望點','手動（15 秒後恢復自動）'][Z.mode]+'　預設點 '+(Z.presets.length?Z.presets.map(x=>x.n).join('、'):'尚未設定')}
const S=i.stream,M=i.img;if(S&&M){const on={loop:i.rec&&i.rec.loop,clip:i.ev&&i.ev.clip,rtsp:S.rtsp,osd:S.osd,ldc:M.ldc,wdr:M.wdr,gray:M.gray};u.el.querySelectorAll('.im button[data-k]').forEach(b=>{b.style.borderColor=on[b.dataset.k]?'var(--acc)':'';b.style.color=on[b.dataset.k]?'var(--acc)':''});if(i.rec&&i.rec.free_mb>=0)s+='<br>SD 卡剩 '+(i.rec.free_mb/1024).toFixed(1)+' GB'+(i.rec.loop?'　<span class="ok">連續錄影中</span>（每段 '+i.rec.loop_sec+' 秒）':'');if(S.ready)s+='<br>即時串流：<span class="num">'+S.url+'</span>（用 VLC 開）';if(M.bright)s+='　亮度 '+M.bright}if(i.safe)s+='<br><span class="bad">安全模式：相機沒有啟動，請更新韌體或重新開機</span>';
if(T){u.el.querySelector('.tk').textContent=T.on?'停止追蹤':'開始追蹤';if(T.error)s+='<br><span class="bad">'+T.error+'</span>'}
u.el.querySelector('.st').innerHTML=s;const v=u.el.querySelector('.v'),rr=i.rot||0;v.classList.toggle('s',rr%180===90);v.firstChild.style.transform='translate(-50%,-50%) rotate('+rr+'deg)';if(T&&document.activeElement!==u.el.querySelector('.cl'))u.el.querySelector('.cl').value=T.cls;u.el.querySelector('img').src='http://'+ip+'/jpg?'+Date.now();if(ip===self&&!$('cid').dataset.f){$('cid').value=i.id||'';$('cname').value=i.name;$('hs').value=i.hotspot_ssid;$('hst').textContent=i.hotspot_set?'已設定':'尚未設定';$('cid').dataset.f=1}}
catch(e){u.el.querySelector('.st').innerHTML='<span class="bad">連不上</span>'}}}
async function syncOne(ip){const u=U.get(ip);let best=null;const m=async()=>{const t0=now(),r=await j(ip,'/api/time'),t1=now();return{rtt:t1-t0,off:Number(r.t)-(t0+t1)/2,src:r.src}};
let a=await m();if(a.src==='none'||Math.abs(a.off)>5000){await j(ip,'/api/time?set='+Math.round(now()+a.rtt/2))}
for(let k=0;k<6;k++){a=await m();if(!best||a.rtt<best.rtt)best=a}
await j(ip,'/api/time?adj='+Math.round(-best.off)+'&n='+Date.now());best=null;for(let k=0;k<4;k++){a=await m();if(!best||a.rtt<best.rtt)best=a}u.off=best.off;u.rtt=best.rtt;return best}
async function syncAll(){const out=[];for(const ip of U.keys()){try{const b=await syncOne(ip);out.push(ip+'：誤差 '+b.off.toFixed(1)+' ms（來回 '+b.rtt.toFixed(0)+' ms）')}catch(e){out.push(ip+'：對時失敗')}}return out}
$('sync').onclick=async()=>{$('msg').textContent='對時中';$('msg').textContent=(await syncAll()).join('　')};
$('go').onclick=async()=>{$('go').disabled=true;try{$('msg').textContent='對時中';const s=await syncAll();const at=Math.round(now()+3000),sec=Math.min(600,Math.max(5,+$('sec').value||30)),tag=encodeURIComponent($('tag').value);
const rs=await Promise.all([...U.keys()].map(ip=>j(ip,'/api/rec?at='+at+'&sec='+sec+'&tag='+tag,{to:9000}).then(r=>ip+'：'+(r.ok?'已預約':r.error)).catch(()=>ip+'：沒有回應')));
$('msg').textContent='開錄時刻 '+new Date(at).toLocaleTimeString('zh-TW',{hour12:false})+'.'+String(at%1000).padStart(3,'0')+'　'+rs.join('　')+'　｜　'+s.join('　')}finally{$('go').disabled=false}};
$('stop').onclick=()=>Promise.all([...U.keys()].map(ip=>j(ip,'/api/rec?stop=1').catch(()=>{}))).then(()=>$('msg').textContent='已送出停止');
$('lf').onclick=async()=>{let h='<table><tr><th>雲台</th><th>檔名</th><th>大小</th><th></th></tr>';for(const ip of U.keys()){try{const r=await j(ip,'/api/files',{to:8000});if(!r.ok){h+='<tr><td>'+ip+'</td><td colspan="3">'+r.error+'</td></tr>';continue}
r.files.sort((a,b)=>a.n<b.n?1:-1).forEach(f=>h+=f.d?'<tr><td>'+ip+'</td><td class="num">'+f.n+'</td><td>'+(f.n[0]=='E'?'事件照片':'定時拍攝')+'</td><td><button data-ip="'+ip+'" data-d="'+f.n+'" class="ld">列出照片</button></td></tr>':'<tr><td>'+ip+'</td><td class="num">'+f.n+'</td><td class="num">'+(f.b/1048576).toFixed(1)+' MB</td><td><a href="http://'+ip+'/api/get?f='+f.n+'">下載</a></td></tr>');
if(!r.files.length)h+='<tr><td>'+ip+'</td><td colspan="3">沒有影片（剩 '+(r.free_mb||0)+' MB）</td></tr>'}catch(e){h+='<tr><td>'+ip+'</td><td colspan="3">連不上</td></tr>'}}$('files').innerHTML=h+'</table>';
document.querySelectorAll('.ld').forEach(b=>b.onclick=async()=>{try{const r=await j(b.dataset.ip,'/api/files?d='+b.dataset.d,{to:15000}),p=r.files.filter(n=>n.endsWith('.jpg')).sort(),u='http://'+b.dataset.ip+'/api/get?f='+b.dataset.d+'/';
b.parentNode.innerHTML=p.length+' 張　'+(p.length?'<a target="_blank" href="'+u+p[0]+'">第一張</a>　<a target="_blank" href="'+u+p[p.length-1]+'">最後一張</a>':'')}catch(e){b.textContent='列不出來'}})};
$('lgo').onclick=async()=>{$('lmsg').textContent='對時中';await syncAll();const ev=Math.min(3600,Math.max(2,+$('lev').value||10)),n=Math.max(0,+$('ln').value||0);
const rs=await Promise.all([...U.keys()].map(ip=>j(ip,'/api/lapse?every='+ev+'&n='+n,{to:9000}).then(r=>ip+'：'+(r.ok?'開始，資料夾 '+r.lapse.dir:r.error)).catch(()=>ip+'：沒有回應')));$('lmsg').textContent=rs.join('　')};
$('lstop').onclick=()=>Promise.all([...U.keys()].map(ip=>j(ip,'/api/lapse?stop=1').catch(()=>{}))).then(()=>$('lmsg').textContent='已送出停止');
$('csave').onclick=()=>j(self,'/api/cfg?id='+(+$('cid').value||0)+'&name='+encodeURIComponent($('cname').value)).then(()=>{$('hst').textContent='編號與名稱已儲存'});
$('hsave').onclick=()=>j(self,'/api/wifi',{body:'ssid='+encodeURIComponent($('hs').value)+'&pass='+encodeURIComponent($('hp').value)}).then(r=>{$('hst').textContent=r.ok?'熱點已儲存':r.error;$('hp').value=''}).catch(()=>{$('hst').textContent='儲存失敗'});
poll();setInterval(poll,1500);
</script></body></html>)HTML";
