#pragma once
#include <Arduino.h>
const char DASHBOARD[] PROGMEM = R"HTML(
<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Smart Desk — Focus Beacon</title>
<style>
:root{color-scheme:dark;font-family:system-ui,sans-serif;background:#101915;color:#edf7f0}
*{box-sizing:border-box}body{margin:0}main{max-width:960px;margin:auto;padding:32px 20px}
header{display:flex;justify-content:space-between;align-items:center;gap:16px;flex-wrap:wrap}h1{font-size:24px;margin:0}
.muted,small{color:#a9bbb0}.badge{font-size:13px;border:1px solid #506458;padding:7px 12px;border-radius:20px}
.hero{margin-top:26px;padding:28px;border:1px solid #385044;border-radius:24px;background:#192a21;display:flex;justify-content:space-between;align-items:center;gap:20px;flex-wrap:wrap}
.mode{display:flex;gap:12px;align-items:center;font-size:24px}.dot{width:16px;height:16px;background:#ff7777;border-radius:50%}
#timer{font-size:clamp(48px,10vw,82px);font-variant-numeric:tabular-nums;letter-spacing:-3px;margin:10px 0}
.sub{font-size:13px;color:#a9bbb0;margin-bottom:8px;font-variant-numeric:tabular-nums}
.btn{background:#213a2d;color:#edf7f0;border:1px solid #52695a;border-radius:12px;padding:10px 16px;font-size:14px;cursor:pointer}
.btn:hover{border-color:#7dea9c}
.cards{display:grid;grid-template-columns:repeat(3,1fr);gap:14px;margin:20px 0 24px}.card{padding:20px;background:#1b2922;border-radius:16px}.value{font-size:26px;margin-top:10px;font-variant-numeric:tabular-nums}
.wifi-box{margin-bottom:28px;padding:18px;background:#17251e;border:1px solid #334a3d;border-radius:16px;display:flex;flex-wrap:wrap;gap:10px;align-items:center;justify-content:space-between}
.wifi-form{display:flex;flex-wrap:wrap;gap:8px;align-items:center}
input{background:#0f1813;color:#edf7f0;border:1px solid #486153;border-radius:10px;padding:9px 12px;font-size:14px}
.section-top{display:flex;justify-content:space-between;align-items:center;gap:12px}h2{font-size:20px}a{color:#baf5c8;text-decoration:none;border:1px solid #52695a;border-radius:10px;padding:10px 14px}
.scroll{overflow-x:auto}table{width:100%;border-collapse:collapse;white-space:nowrap}th,td{text-align:left;padding:14px 10px;border-bottom:1px solid #304338}th{color:#a9bbb0;font-weight:500;font-size:13px}
footer{margin-top:26px;font-size:13px;line-height:1.7}.warn{color:#ffc77e}@media(max-width:560px){.cards{grid-template-columns:1fr}.hero{padding:22px}.card{display:flex;justify-content:space-between;align-items:center}.value{margin:0}}
</style></head><body><main>
<header><div><h1>Smart Desk</h1><p class="muted">A little signal. A more intentional day.</p></div><span class="badge" id="connection" role="status">Connecting…</span></header>
<section class="hero">
 <div>
  <div class="mode"><span class="dot" id="dot"></span><strong id="mode">Waiting for device</strong></div>
  <div id="timer">25:00</div>
  <div class="sub" id="sub">Elapsed: 00:00:00 · Pomodoro</div>
  <div class="muted" id="hint">Tap the desk sensor to begin.</div>
 </div>
 <button class="btn" id="cycle" type="button" onclick="cycleMode()">Cycle Mode</button>
</section>
<section class="cards"><div class="card"><span class="muted">Completed focus sessions</span><div class="value" id="count">—</div></div><div class="card"><span class="muted">Completed focus time</span><div class="value" id="focus">—</div></div><div class="card"><span class="muted">Completed break time</span><div class="value" id="break">—</div></div></section>
<section class="wifi-box">
 <div><strong>Cloud Sync Wi-Fi</strong><div class="muted" id="wifistatus">Not connected to 2.4 GHz Wi-Fi</div></div>
 <form class="wifi-form" onsubmit="saveWifi(event)">
  <input id="ssid" placeholder="2.4 GHz Wi-Fi SSID" required>
  <input id="pass" type="password" placeholder="Wi-Fi Password">
  <button class="btn" type="submit">Save &amp; Sync</button>
 </form>
</section>
<div class="section-top"><h2>Session history</h2><a href="/sessions.csv">Export CSV ↓</a></div>
<p class="muted">Start and end times are measured since the device powered on.</p>
<div class="scroll"><table><thead><tr><th>Status</th><th>Start</th><th>End</th><th>Duration</th></tr></thead><tbody id="history"><tr><td colspan="4">Your completed sessions will appear here.</td></tr></tbody></table></div>
<footer class="muted">Tap cycle: red / idle → green / focus → yellow / break → red / idle.<br>Latest 64 completed sessions retained locally. <span id="sync"></span> <span id="uptime"></span></footer>
</main><script>
const el=id=>document.getElementById(id);
function duration(seconds){const s=Math.max(0,Math.floor(seconds));return [Math.floor(s/3600),Math.floor(s/60)%60,s%60].map(v=>String(v).padStart(2,'0')).join(':');}
function mmss(seconds){const s=Math.max(0,Math.floor(seconds));return [Math.floor(s/60),s%60].map(v=>String(v).padStart(2,'0')).join(':');}
function render(data){
 el('connection').textContent='Live · connected';el('connection').classList.remove('warn');
 el('mode').textContent=data.mode;
 el('timer').textContent=mmss(data.pomodoroRemaining??0);
 const target=data.mode==='Break'?(data.breakTargetSeconds||300):(data.focusTargetSeconds||1500);
 el('sub').textContent='Elapsed: '+duration(data.elapsed)+' · Target: '+mmss(target);
 el('dot').style.background={Idle:'#ff7777',Focus:'#7dea9c',Break:'#f5cc69'}[data.mode];
 el('hint').textContent={Idle:'Ready when you are. Tap to start Pomodoro focus.',Focus:'One thing at a time. Tap when you need a break.',Break:'Take a breath. Tap to wrap up this cycle.'}[data.mode];
 el('count').textContent=data.focusCount;el('focus').textContent=duration(data.focusSeconds);el('break').textContent=duration(data.breakSeconds);
 el('wifistatus').textContent=data.wifiConnected?('Connected ('+(data.wifiSsid||'Wi-Fi')+' · '+(data.localIp||'')+')'):'AP only (set Wi-Fi here for Vercel/Supabase sync)';
 el('sync').textContent=data.supabaseSynced?'Cloud sync: active.':'Cloud sync: offline.';
 el('uptime').textContent='Device uptime: '+duration(data.uptime);
 const body=el('history');body.replaceChildren();
 if(!data.history.length){const row=body.insertRow();const cell=row.insertCell();cell.colSpan=4;cell.textContent='No completed sessions yet. Tap to start your first focus session.';}
 for(const session of data.history){const row=body.insertRow();for(const value of [session.mode,duration(session.start),duration(session.end),duration(session.duration)])row.insertCell().textContent=value;}
}
async function cycleMode(){try{const r=await fetch('/api/mode',{method:'POST'});if(r.ok)render(await r.json());}catch(e){}}
async function saveWifi(e){
 e.preventDefault();
 const b=new URLSearchParams({ssid:el('ssid').value,pass:el('pass').value});
 el('wifistatus').textContent='Connecting to Wi-Fi…';
 try{const r=await fetch('/api/wifi',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:b});if(r.ok)render(await r.json());}catch(err){}
}
async function refresh(){
 const controller=new AbortController();const timeout=setTimeout(()=>controller.abort(),3000);
 try{
  const response=await fetch('/api/status',{cache:'no-store',signal:controller.signal});
  if(!response.ok)throw new Error('Device unavailable');
  render(await response.json());
 }catch(error){el('connection').textContent='Disconnected · retrying';el('connection').classList.add('warn');el('hint').textContent='Showing last received data. Reconnect to SmartDesk-Focus Wi-Fi.';}
 finally{clearTimeout(timeout);setTimeout(refresh,1000);}
}
refresh();
</script></body></html>
)HTML";
