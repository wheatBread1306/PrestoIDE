// The part of the shader preview that does not depend on the shader language: time, mouse, uniforms, status line and errors.
// The plugin page loads compose.js, backend.js, this file and then page.js, which calls PrestoShaderPlayer(cfg) with
// {name: 'webgl2'|'webgpu', compose(text, fileName), reject(text, fileName, composed) -> text key or '', texts: {ja, en}}.
window.PrestoShaderPlayer=function(cfg){
var COMMON={
  ja:{wrapper:'(補った部分)',play:'再生',pause:'一時停止',reset:'時間を戻す',title:'コンパイルエラー'},
  en:{wrapper:'(added by the preview)',play:'Play',pause:'Pause',reset:'Reset time',title:'Compile error'}
};
var L={};
var cv=document.getElementById('cv'),stage=document.getElementById('stage');
var S={backend:cfg.name,ok:false,hasProgram:false,error:'',errors:[],time:0,frame:0,paused:false,fps:0,width:0,height:0,
  mode:'',esVersion:0,userLines:0,compiles:0,failed:false,errorsShown:false,glVersion:'',renderer:''};
var dirty=true,mouse=[0,0,0,0],down=false,last=performance.now(),fpsStart=last,fpsCount=0,delta=0,statusAt=0;
var U={iResolution:['iResolution','u_resolution'],iTime:['iTime','u_time'],iTimeDelta:['iTimeDelta'],iFrame:['iFrame'],iMouse:['iMouse','u_mouse']};
var B=window.PrestoShaderBackend({cv:cv,S:S,U:U,uniforms:function(){return uniforms();}});
function parseLog(log){
  var out=[],seen={};
  String(log).split(/\r?\n/).forEach(function(l){
    if(out.length>=200)return;
    var m=/^(ERROR|WARNING):\s*[^:\s]+:(\d+):\s*(.*)$/.exec(l.trimEnd());
    if(!m)return;
    var key=m[1]+m[2]+m[3];if(seen[key])return;seen[key]=1;
    out.push({line:Math.max(1,parseInt(m[2],10)),error:m[1]==='ERROR',text:m[3]});
  });
  return out;
}
function showErrors(){
  var box=document.getElementById('errors'),list=document.getElementById('errList');
  list.textContent='';
  var show=S.errors.length>0&&!S.ok;
  box.classList.toggle('hidden',!show);S.errorsShown=show;
  if(!show)return;
  document.getElementById('errTitle').textContent=L.title;
  S.errors.slice(0,200).forEach(function(e){
    var li=document.createElement('li');if(!e.error)li.className='warn';
    var ln=document.createElement('span');ln.className='ln';ln.textContent=String(e.line);li.appendChild(ln);
    li.appendChild(document.createTextNode(e.text));
    if(S.userLines>0&&e.line>S.userLines){var w=document.createElement('span');w.className='wrap';w.textContent=L.wrapper;li.appendChild(w);}
    list.appendChild(li);
  });
  document.getElementById('errHint').textContent=S.esVersion===0?L.hint:'';
}
function resize(){
  var dpr=window.devicePixelRatio||1;
  var w=Math.max(1,Math.floor(stage.clientWidth*dpr)),h=Math.max(1,Math.floor(stage.clientHeight*dpr));
  if(w!==cv.width||h!==cv.height){cv.width=w;cv.height=h;dirty=true;}
  S.width=cv.width;S.height=cv.height;
}
function uniforms(){
  return {iResolution:[cv.width,cv.height,1],iTime:[S.time],iTimeDelta:[delta],iFrame:[S.frame],iMouse:mouse};
}
function updateButtons(){
  document.getElementById('bPlay').textContent=(S.paused?L.play:L.pause)||'';
  document.getElementById('bReset').textContent=L.reset||'';
}
function fmt(n,d){return (Math.round(n*Math.pow(10,d))/Math.pow(10,d)).toFixed(d);}
function updateStatus(){
  document.getElementById('status').textContent=
    S.width+'\u00D7'+S.height+'  \u00B7  '+Math.round(S.fps)+' fps  \u00B7  t='+fmt(S.time,2)+' s  \u00B7  frame '+S.frame+'  \u00B7  '+S.backend;
}
function tick(now){
  requestAnimationFrame(tick);
  var dt=Math.min(0.25,Math.max(0,(now-last)/1000));last=now;
  resize();
  if(!S.paused||dirty){
    delta=S.paused?0:dt;
    if(B.hasProgram()){B.draw(uniforms());fpsCount++;}
    if(!S.paused){S.time+=dt;S.frame++;}
    dirty=false;
  }
  if(now-fpsStart>=500){S.fps=fpsCount*1000/(now-fpsStart);fpsStart=now;fpsCount=0;}
  if(now-statusAt>=200){statusAt=now;updateStatus();}
}
function setPaused(p){S.paused=p;last=performance.now();updateButtons();updateStatus();}
function mousePos(e){
  var r=cv.getBoundingClientRect(),sx=cv.width/Math.max(1,r.width),sy=cv.height/Math.max(1,r.height);
  return [(e.clientX-r.left)*sx,(r.bottom-e.clientY)*sy];
}
cv.addEventListener('pointerdown',function(e){down=true;var p=mousePos(e);mouse=[p[0],p[1],p[0],p[1]];try{cv.setPointerCapture(e.pointerId);}catch(x){}dirty=true;});
cv.addEventListener('pointermove',function(e){if(!down)return;var p=mousePos(e);mouse=[p[0],p[1],mouse[2],mouse[3]];dirty=true;});
function up(){if(!down)return;down=false;mouse=[mouse[0],mouse[1],-Math.abs(mouse[2]),-Math.abs(mouse[3])];dirty=true;}
cv.addEventListener('pointerup',up);cv.addEventListener('pointercancel',up);
document.getElementById('bPlay').addEventListener('click',function(){setPaused(!S.paused);});
document.getElementById('bReset').addEventListener('click',function(){S.time=0;S.frame=0;dirty=true;});

var gen=0,ready=false,queued=null;
function finish(r){
  S.compiles++;
  S.errors=r.errors||parseLog(r.log);
  S.ok=r.ok;S.hasProgram=B.hasProgram();
  S.error=r.ok?'':(S.errors.length?S.errors[0].text:String(r.log));
  showErrors();dirty=true;
}
function run(a){
  if(a.problem){finish({ok:false,errors:[{line:1,error:true,text:a.problem==='compute'?L.compute:L.noFragment}]});return;}
  var token=++gen,r=B.compile(a.text,a.esVersion,a);
  if(r&&typeof r.then==='function'){r.then(function(x){if(token===gen)finish(x);});}else finish(r);
}
function unsupported(){
  S.error=L.unsupported||'';
  var m=document.getElementById('msg');m.textContent=S.error;m.style.display='flex';
}
function boot(ok){
  if(!ok){S.failed=true;unsupported();return;}
  ready=true;
  if(queued){var q=queued;queued=null;run(q);}
}
// composed is what compose() returned: {text, userLines, mode, esVersion, vs, fs, problem}
function setSource(composed){
  S.userLines=composed.userLines;S.mode=composed.mode;S.esVersion=composed.esVersion;
  if(S.failed)return;
  if(!ready){queued=composed;return;}
  run(composed);
}
var host=window.chrome&&window.chrome.webview;
function applyUi(m){
  var lang=m.uiLanguage==='ja'?'ja':'en',t=cfg.texts[lang],k;
  L={};
  for(k in COMMON[lang])L[k]=COMMON[lang][k];
  for(k in t)L[k]=t[k];
  document.documentElement.lang=lang;
  var theme=m.theme||{};
  for(k in theme)if(/^#[0-9A-Fa-f]{6}$/.test(theme[k]))document.documentElement.style.setProperty('--'+k,theme[k]);
  document.getElementById('notice').textContent=L.notice;
  document.getElementById('name').textContent=String(m.fileName);
  document.title=String(m.fileName);
  if(S.failed)unsupported();
  updateButtons();
}
// the only message from PrestoIDE: {type:'source', opening, text, fileName, languageId, uiLanguage, theme}
if(host)host.addEventListener('message',function(e){
  var m=e.data;
  if(!m||m.type!=='source'||typeof m.text!=='string')return;
  applyUi(m);
  var composed=cfg.compose(m.text,String(m.fileName));
  // a document that cannot be previewed at all: say why, and ask PrestoIDE to close the new tab
  var why=m.opening?cfg.reject(m.text,String(m.fileName),composed):'';
  if(why){host.postMessage({type:'problem',text:String(L[why]),close:true});return;}
  setSource(composed);
});

window.PrestoShader={
  pause:function(){setPaused(true);},
  play:function(){setPaused(false);},
  resetTime:function(){S.time=0;S.frame=0;dirty=true;},
  state:function(){return JSON.stringify(S);},
  pixel:function(x,y){return JSON.stringify(B.pixel(x,y));}
};
var init=B.init();
if(init&&typeof init.then==='function'){init.then(boot,function(){boot(false);});}else boot(init);
updateButtons();resize();updateStatus();requestAnimationFrame(tick);
if(host)host.postMessage({type:'ready'});
};
