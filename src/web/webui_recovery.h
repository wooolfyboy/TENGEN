// ============================================================
//  webui_recovery.h — Compact PROGMEM recovery page served on
//  /, /full, /tablet if the `webui` LittleFS partition is missing,
//  empty, or corrupted. Lets the user jump to /lite or upload
//  tengen_webui.bin via POST /update-webui.
// ============================================================
#pragma once
#include <Arduino.h>

static const char WEBUI_RECOVERY_HEAD[] PROGMEM = "<!doctype html><html lang=\"";
static const char WEBUI_RECOVERY_BODY[] PROGMEM = R"HTML("><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>TENGEN WebUI Recovery</title>
<style>
:root{--bg:#02090b;--panel:#071419;--line:#12303a;--acc:#3fd9ff;--hot:#eafcff;--steel:#7f97a3;--alert:#ff8a3d;--ok:#7dffb0}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--hot);font:14px/1.45 ui-monospace,Menlo,Consolas,monospace}
main{max-width:560px;margin:28px auto;padding:0 16px}
.card{background:var(--panel);border:1px solid var(--line);padding:16px;margin-bottom:14px}
h1{margin:0 0 8px;font-size:16px;color:var(--acc);letter-spacing:.08em}
.mut{color:var(--steel)}.al{color:var(--alert)}.ok{color:var(--ok)}
.btn{display:inline-block;background:var(--acc);color:var(--bg);border:0;padding:9px 14px;font:inherit;font-weight:700;text-decoration:none;cursor:pointer}
.btn2{display:inline-block;background:transparent;color:var(--acc);border:1px solid var(--line);padding:8px 12px;font:inherit;text-decoration:none;cursor:pointer}
.bar{height:10px;background:#0b2630;margin:12px 0 8px}.bar i{display:block;height:100%;width:0;background:var(--acc)}
input[type=file]{max-width:100%;margin:8px 0 12px;color:var(--steel)}
</style></head><body><main>
<div class="card">
 <h1 id="t0">// WEBUI PARTITION EMPTY OR CORRUPTED</h1>
 <p class="mut" id="t1">The compiled-in lightweight interface (/lite) is always available. You can also upload tengen_webui.bin below.</p>
 <a class="btn" href="/lite" id="b0">OPEN /LITE</a>
</div>
<div class="card">
 <h1 id="t2">// RESTORE WEBUI (tengen_webui.bin)</h1>
 <input type="file" id="wf" accept=".bin"><br>
 <button class="btn2" id="wgo" onclick="up()">UPLOAD WEBUI</button>
 <div class="bar"><i id="wb"></i></div>
 <div id="ws" class="mut"></div>
</div>
</main><script>
const RU=document.documentElement.lang=='ru';
if(RU){
 t0.textContent='// РАЗДЕЛ WEBUI ПУСТ ИЛИ ПОВРЕЖДЁН';
 t1.textContent='Встроенная лёгкая страница (/lite) всегда доступна. Также можно загрузить tengen_webui.bin ниже.';
 b0.textContent='ОТКРЫТЬ /LITE';
 t2.textContent='// ВОССТАНОВИТЬ WEBUI (tengen_webui.bin)';
 wgo.textContent='ЗАГРУЗИТЬ WEBUI';
}
function up(){
 const f=wf.files[0];
 if(!f){ws.textContent=RU?'Выберите файл tengen_webui.bin':'Choose tengen_webui.bin first';return;}
 wgo.disabled=true;
 const fd=new FormData();fd.append('webui',f,f.name);
 const x=new XMLHttpRequest();x.open('POST','/update-webui');
 x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);wb.style.width=p+'%';ws.textContent=(RU?'Загрузка ':'Uploading ')+p+'%';}};
 x.onload=()=>{let j={};try{j=JSON.parse(x.responseText)}catch(e){}
  if(j.ok){wb.style.width='100%';ws.innerHTML='<span class="ok">'+(RU?'Готово — нажмите «Открыть»':'Done — reload page')+'</span> <a class="btn2" href="/">'+ (RU?'ОТКРЫТЬ':'OPEN') +'</a>';}
  else{ws.innerHTML='<span class="al">'+(RU?'Ошибка: ':'Failed: ')+(j.err||x.status)+'</span>';wgo.disabled=false;}};
 x.onerror=()=>{ws.innerHTML='<span class="al">'+(RU?'Связь потеряна':'Connection lost')+'</span>';wgo.disabled=false;};
 x.send(fd);
}
</script></body></html>)HTML";
