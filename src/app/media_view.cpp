#include "app/media_view.h"

#include "app/web_address.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <utility>
#include <vector>

namespace app {

namespace {

std::string lowerAscii(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return s;
}

bool oneOf(const std::string& ext, std::initializer_list<const char*> list) {
    for (const char* e : list)
        if (ext == e) return true;
    return false;
}

std::string extensionOf(const std::filesystem::path& p) {
    std::string out;
    const std::filesystem::path ext = p.extension();  // 一時オブジェクトの native() を range-for に渡さない
    for (const wchar_t ch : ext.native()) {
        if (ch >= 0x80) return {};  // 非 ASCII の拡張子は対象外
        out.push_back(static_cast<char>(ch));
    }
    return lowerAscii(std::move(out));
}

}  // namespace

std::string hexColor(uint32_t rgb) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "#%06X", rgb & 0xFFFFFFu);
    return buf;
}

namespace {

std::string numberText(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

using Fill = PageFill;

}  // namespace

// %名前% を 1 回の走査で置き換える (差し込んだ文字列の中の %...% は置き換えない)
std::string substitute(std::string_view tpl, const PageFill& fill) {
    std::string out;
    out.reserve(tpl.size() + 256);
    for (size_t i = 0; i < tpl.size();) {
        bool hit = false;
        if (tpl[i] == '%') {
            for (const auto& [key, value] : fill) {
                if (tpl.substr(i).starts_with(key)) {
                    out += value;
                    i += key.size();
                    hit = true;
                    break;
                }
            }
        }
        if (!hit) out.push_back(tpl[i++]);
    }
    return out;
}

// JavaScript の文字列リテラルの中身にする (HTML の <script> に入れても閉じない形。' " どちらの引用符でも閉じない)
std::string jsString(std::string_view text) {
    std::string out;
    for (const char ch : text) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\'': out += "\\u0027"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '<': out += "\\u003C"; break;
            case '>': out += "\\u003E"; break;
            case '&': out += "\\u0026"; break;
            default: out.push_back(ch);
        }
    }
    return out;
}

namespace {

constexpr const char* kStyle = R"CSS(
html,body{margin:0;height:100%;overflow:hidden;background:%BG%;color:%TEXT%;
font-family:'Segoe UI','Yu Gothic UI',sans-serif;font-size:12px;user-select:none;}
#stage{position:absolute;left:0;right:0;top:0;bottom:28px;overflow:hidden;cursor:grab;touch-action:none;}
#stage.drag{cursor:grabbing;}
#img{position:absolute;left:0;top:0;transform-origin:0 0;max-width:none;max-height:none;
background-color:#2a2b2e;background-image:linear-gradient(45deg,#333 25%,transparent 25%,transparent 75%,#333 75%),
linear-gradient(45deg,#333 25%,transparent 25%,transparent 75%,#333 75%);background-size:16px 16px;background-position:0 0,8px 8px;}
#img.pixel{image-rendering:pixelated;}
#msg{position:absolute;left:0;right:0;top:0;bottom:28px;display:none;align-items:center;justify-content:center;
padding:24px;text-align:center;font-size:14px;color:%DIM%;}
#bar{position:absolute;left:0;right:0;bottom:0;height:27px;border-top:1px solid %BORDER%;background:%PANEL%;
display:flex;align-items:center;gap:14px;padding:0 10px;white-space:nowrap;overflow:hidden;}
#bar .name{overflow:hidden;text-overflow:ellipsis;min-width:40px;}
#bar .dim{color:%DIM%;}
#bar .sp{flex:1;}
#bar button{font:inherit;color:%TEXT%;background:transparent;border:1px solid %BORDER%;border-radius:4px;
padding:1px 8px;cursor:pointer;}
#bar button:hover{border-color:%ACCENT%;}
)CSS";

constexpr const char* kBody = R"HTML(
<div id="stage"><img id="img" alt="" draggable="false" decoding="async"></div>
<div id="msg"></div>
<div id="bar"><span class="name" id="name"></span><span class="dim" id="dims"></span><span class="dim" id="fsize"></span>
<span class="sp"></span><span id="zoomText"></span>
<button id="bOut" type="button"></button><button id="bIn" type="button"></button>
<button id="bFit" type="button"></button><button id="bActual" type="button"></button></div>
)HTML";

// 拡大縮小の式は media_view.cpp の fitScale / zoomAt / constrainView と同じ
constexpr const char* kScript = R"JS(
(function(){
var MIN=%MINZ%,MAX=%MAXZ%,STEP=%STEP%;
var img=document.getElementById('img'),stage=document.getElementById('stage'),msg=document.getElementById('msg');
var st={w:0,h:0,s:1,x:0,y:0,mode:'fit',ok:false,error:'',loads:0};
function vw(){return stage.clientWidth;} function vh(){return stage.clientHeight;}
function clampZ(z){return Math.min(MAX,Math.max(MIN,z));}
function fitScale(){if(!st.w||!st.h)return 1;return clampZ(Math.min(1,vw()/st.w,vh()/st.h));}
function axis(p,size,view){if(size<=view)return (view-size)/2;return Math.min(0,Math.max(view-size,p));}
function constrain(){st.x=axis(st.x,st.w*st.s,vw());st.y=axis(st.y,st.h*st.s,vh());}
function apply(){
  img.style.transform='translate('+st.x+'px,'+st.y+'px) scale('+st.s+')';
  img.classList.toggle('pixel',st.s>=3);
  document.getElementById('zoomText').textContent=Math.round(st.s*100)+'%';
}
function fit(){st.mode='fit';st.s=fitScale();st.x=(vw()-st.w*st.s)/2;st.y=(vh()-st.h*st.s)/2;apply();}
function zoomTo(ns,cx,cy){
  ns=clampZ(ns);var k=ns/st.s;
  st.x=cx-(cx-st.x)*k;st.y=cy-(cy-st.y)*k;st.s=ns;st.mode='free';constrain();apply();
}
function zoomBy(steps,cx,cy){
  if(cx===undefined){cx=vw()/2;cy=vh()/2;}
  zoomTo(st.s*Math.pow(STEP,steps),cx,cy);
}
function actual(){zoomTo(1,vw()/2,vh()/2);}
function showError(){
  st.ok=false;st.error='decode';img.style.display='none';msg.textContent='%FAILED%';msg.style.display='flex';
}
function load(url){
  st.loads++;
  img.onload=function(){
    st.w=img.naturalWidth||300;st.h=img.naturalHeight||150;st.ok=true;st.error='';
    img.style.width=st.w+'px';img.style.height=st.h+'px';img.style.display='block';msg.style.display='none';
    document.getElementById('dims').textContent=st.w+' \u00d7 '+st.h+' px';
    if(st.mode==='fit')fit();else{constrain();apply();}
  };
  img.onerror=showError;
  img.src=url;
}
stage.addEventListener('wheel',function(e){
  e.preventDefault();if(!st.ok)return;
  var n=Math.max(-3,Math.min(3,-e.deltaY/120));
  var r=stage.getBoundingClientRect();zoomBy(n,e.clientX-r.left,e.clientY-r.top);
},{passive:false});
var drag=null;
stage.addEventListener('pointerdown',function(e){
  if(e.button!==0||!st.ok)return;drag={x:e.clientX,y:e.clientY,ox:st.x,oy:st.y};
  stage.setPointerCapture(e.pointerId);stage.classList.add('drag');
});
stage.addEventListener('pointermove',function(e){
  if(!drag)return;st.x=drag.ox+e.clientX-drag.x;st.y=drag.oy+e.clientY-drag.y;st.mode='free';constrain();apply();
});
function endDrag(){drag=null;stage.classList.remove('drag');}
stage.addEventListener('pointerup',endDrag);stage.addEventListener('pointercancel',endDrag);
stage.addEventListener('dblclick',function(){if(!st.ok)return;if(st.mode==='fit')actual();else fit();});
document.addEventListener('keydown',function(e){
  if(e.altKey||!st.ok)return;var k=e.key,used=true;
  if(k==='+'||k==='=')zoomBy(1);else if(k==='-'||k==='_')zoomBy(-1);
  else if(k==='0')fit();else if(k==='1')actual();else used=false;
  if(used)e.preventDefault();
});
window.addEventListener('resize',function(){if(!st.ok)return;if(st.mode==='fit')fit();else{constrain();apply();}});
document.getElementById('bIn').onclick=function(){if(st.ok)zoomBy(1);};
document.getElementById('bOut').onclick=function(){if(st.ok)zoomBy(-1);};
document.getElementById('bFit').onclick=function(){if(st.ok)fit();};
document.getElementById('bActual').onclick=function(){if(st.ok)actual();};
document.getElementById('bIn').textContent='%ZIN%';document.getElementById('bOut').textContent='%ZOUT%';
document.getElementById('bFit').textContent='%FIT%';document.getElementById('bActual').textContent='%ACTUAL%';
document.getElementById('name').textContent='%NAME%';
document.getElementById('fsize').textContent='%FSIZE%';
window.PrestoMedia={
  reload:function(url,sizeText){document.getElementById('fsize').textContent=sizeText;load(url);},
  zoomIn:function(){zoomBy(1);},zoomOut:function(){zoomBy(-1);},fit:fit,actual:actual,
  state:function(){return JSON.stringify({ok:st.ok,error:st.error,w:st.w,h:st.h,scale:st.s,x:st.x,y:st.y,mode:st.mode,loads:st.loads,
    viewW:vw(),viewH:vh(),src:img.getAttribute('src')});}
};
load('%URL%');
})();
)JS";


// 音声と動画で共通の、下の操作バー
constexpr const char* kBarStyle = R"CSS(
#msg{position:absolute;left:0;right:0;top:0;bottom:44px;display:none;align-items:center;justify-content:center;
padding:24px;text-align:center;font-size:14px;color:%DIM%;}
#bar{position:absolute;left:0;right:0;bottom:0;height:43px;border-top:1px solid %BORDER%;background:%PANEL%;
display:flex;align-items:center;gap:10px;padding:0 12px;white-space:nowrap;}
#bar.off{opacity:.45;pointer-events:none;}
#bar button{display:flex;align-items:center;justify-content:center;width:30px;height:30px;padding:0;color:%TEXT%;
background:transparent;border:1px solid %BORDER%;border-radius:15px;cursor:pointer;}
#bar button:hover{border-color:%ACCENT%;}
#bar .t{min-width:44px;text-align:center;color:%DIM%;font-variant-numeric:tabular-nums;}
#bar input[type=range]{accent-color:%ACCENT%;margin:0;cursor:pointer;}
#seek{flex:1;min-width:60px;}
#vol{width:90px;}
)CSS";

constexpr const char* kPageStyleHead = R"CSS(
html,body{margin:0;height:100%;overflow:hidden;background:%BG%;color:%TEXT%;
font-family:'Segoe UI','Yu Gothic UI',sans-serif;font-size:12px;user-select:none;}
)CSS";

constexpr const char* kAudioStyle = R"CSS(
#stage{position:absolute;left:0;right:0;top:0;bottom:44px;display:flex;align-items:center;justify-content:center;padding:24px;}
#card{text-align:center;max-width:90%;}
#title{font-size:20px;overflow-wrap:anywhere;}
#meta{margin-top:8px;color:%DIM%;font-size:13px;}
)CSS";

constexpr const char* kAudioBody = R"HTML(
<div id="stage"><div id="card"><div id="title"></div><div id="meta"></div></div></div>
<div id="msg"></div>
<div id="bar" class="off"><button id="bPlay" type="button" tabindex="-1"></button>
<span class="t" id="cur">0:00</span><input id="seek" type="range" min="0" max="1000" step="1" value="0" tabindex="-1">
<span class="t" id="dur">0:00</span><button id="bMute" type="button" tabindex="-1"></button>
<input id="vol" type="range" min="0" max="100" step="1" value="100" tabindex="-1"></div>
<audio id="a" preload="metadata"></audio>
)HTML";

// 動画: 映像を領域いっぱいに (縦横比を保つ)。ファイル名と大きさ・解像度は映像の上に出す
constexpr const char* kVideoStyle = R"CSS(
#wrap{position:absolute;left:0;right:0;top:0;bottom:0;background:#000;}
#stage{position:absolute;left:0;right:0;top:0;bottom:44px;background:#000;display:flex;align-items:center;justify-content:center;}
#a{width:100%;height:100%;object-fit:contain;background:#000;outline:none;}
#info{position:absolute;left:0;right:0;top:0;padding:6px 12px;display:flex;gap:12px;align-items:baseline;
background:linear-gradient(rgba(0,0,0,.65),rgba(0,0,0,0));color:#fff;pointer-events:none;transition:opacity .2s;}
#info.hide{opacity:0;}
#title{font-size:13px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;}
#meta{color:#ccc;font-size:12px;white-space:nowrap;}
#note{position:absolute;left:0;right:0;bottom:44px;padding:6px 12px;text-align:center;color:#fff;background:rgba(0,0,0,.7);display:none;}
#bar .sp{width:auto;min-width:44px;padding:0 8px;border-radius:15px;font-size:12px;}
body.cinema #bar{position:absolute;opacity:.0;transition:opacity .2s;}
body.cinema #bar:hover{opacity:1;}
body.cinema #stage{bottom:0;}
#wrap:fullscreen #stage{bottom:44px;}
)CSS";

constexpr const char* kVideoBody = R"HTML(
<div id="wrap"><div id="stage"><video id="a" preload="metadata" playsinline></video></div>
<div id="info"><span id="title"></span><span id="meta"></span></div>
<div id="note"></div>
<div id="msg"></div>
<div id="bar" class="off"><button id="bPlay" type="button" tabindex="-1"></button>
<span class="t" id="cur">0:00</span><input id="seek" type="range" min="0" max="1000" step="1" value="0" tabindex="-1">
<span class="t" id="dur">0:00</span><button id="bMute" type="button" tabindex="-1"></button>
<input id="vol" type="range" min="0" max="100" step="1" value="100" tabindex="-1">
<button id="bSpeed" class="sp" type="button" tabindex="-1">1x</button><button id="bFs" type="button" tabindex="-1"></button></div></div>
)HTML";

// 動画だけの動作。共通スクリプトの hooks に足す。映像が出ない・音が出ない・止まったままのときも、黙ってはいない
constexpr const char* kVideoExtra = R"JS(
var SPEEDS=[0.5,1,1.25,1.5,2],speedIx=1,hideT=0,watchT=0,fsFallback=false;
var ICON_FS='<svg viewBox="0 0 24 24" width="16" height="16"><path d="M5 5h5v2H7v3H5zM14 5h5v5h-2V7h-3zM5 14h2v3h3v2H5zM17 14h2v5h-5v-2h3z" fill="currentColor"/></svg>';
var bSpeed=document.getElementById('bSpeed'),bFs=document.getElementById('bFs'),note=document.getElementById('note'),info=document.getElementById('info');
bFs.innerHTML=ICON_FS;bFs.title='%FULLSCREEN%';bSpeed.title='%SPEED%';
function isFs(){return !!document.fullscreenElement||fsFallback;}
function toggleFs(){
  if(!st.ok)return;
  if(document.fullscreenElement){document.exitFullscreen();return;}
  if(fsFallback){fsFallback=false;document.body.classList.remove('cinema');return;}
  var w=document.getElementById('wrap'),p=null;
  try{if(document.fullscreenEnabled&&w.requestFullscreen)p=w.requestFullscreen();}catch(e){p=null;}
  if(p&&p.catch)p.catch(function(){fsFallback=true;document.body.classList.add('cinema');});
  else if(!p){fsFallback=true;document.body.classList.add('cinema');}
}
function setSpeed(i){speedIx=(i+SPEEDS.length)%SPEEDS.length;a.playbackRate=SPEEDS[speedIx];bSpeed.textContent=SPEEDS[speedIx]+'x';}
function wake(){info.classList.remove('hide');clearTimeout(hideT);hideT=setTimeout(function(){if(!a.paused)info.classList.add('hide');},2500);}
document.addEventListener('mousemove',wake);
a.addEventListener('pause',function(){info.classList.remove('hide');});
a.addEventListener('play',wake);
bSpeed.onclick=function(){setSpeed(speedIx+1);bSpeed.blur();};
bFs.onclick=function(){toggleFs();bFs.blur();};
document.getElementById('stage').addEventListener('click',function(){toggle();});
document.getElementById('stage').addEventListener('dblclick',function(){toggleFs();});
document.addEventListener('fullscreenchange',function(){refresh();});
hooks.key=function(k){
  if(k==='f'||k==='F'){toggleFs();return true;}
  if(k==='Escape'&&fsFallback){toggleFs();return true;}
  return false;
};
hooks.fail=function(){
  var c=a.error?a.error.code:0;
  st.error=c===4?'unsupported':'decode';
  return c===4?'%UNSUPPORTED%':'%FAILED%';
};
// videoWidth stays 0 when the picture track cannot be decoded (audio still plays)
hooks.meta=function(){
  clearTimeout(watchT);
  var d=document.getElementById('meta'),w=a.videoWidth,h=a.videoHeight;
  d.textContent=st.size+(w>0?'  '+w+' \u00d7 '+h+' px':'');
  if(w===0){st.novideo=true;note.textContent='%NOVIDEO%';note.style.display='block';}
  else{st.novideo=false;note.style.display='none';}
  setSpeed(speedIx);
};
hooks.loading=function(){
  clearTimeout(watchT);note.style.display='none';
  // no metadata for a long time: report a failure instead of waiting forever
  watchT=setTimeout(function(){if(!st.ok&&!st.error){st.stalled=true;a.dispatchEvent(new Event('error'));}},12000);
};
hooks.state=function(){return {width:a.videoWidth,height:a.videoHeight,novideo:!!st.novideo,speed:a.playbackRate,
  fullscreen:isFs(),stalled:!!st.stalled,metaText:document.getElementById('meta').textContent};};
hooks.sizeText=function(t){st.size=t;};
st.size='%FSIZE%';
document.getElementById('bar').addEventListener('mousedown',function(){wake();});
)JS";

// 時間の書き方は formatMediaTime と同じ
constexpr const char* kMediaScript = R"JS(
(function(){
var a=document.getElementById('a'),bar=document.getElementById('bar'),msg=document.getElementById('msg');
var seek=document.getElementById('seek'),vol=document.getElementById('vol');
var bPlay=document.getElementById('bPlay'),bMute=document.getElementById('bMute');
var st={ok:false,error:'',loads:0,drag:false,resume:0};
// what the video page overrides (audio keeps the defaults)
var hooks={meta:function(){},loading:function(){},key:function(){return false;},state:function(){return {};},sizeText:function(t){},
  fail:function(){st.error='decode';return '%FAILED%';}};
var ICON_PLAY='<svg viewBox="0 0 24 24" width="16" height="16"><path d="M8 5v14l11-7z" fill="currentColor"/></svg>';
var ICON_PAUSE='<svg viewBox="0 0 24 24" width="16" height="16"><path d="M7 5h4v14H7zM13 5h4v14h-4z" fill="currentColor"/></svg>';
var ICON_VOL='<svg viewBox="0 0 24 24" width="16" height="16"><path d="M4 9v6h4l5 4V5L8 9z M16 8.5a5 5 0 0 1 0 7M18.5 6a8.5 8.5 0 0 1 0 12" fill="currentColor" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"/></svg>';
var ICON_MUTE='<svg viewBox="0 0 24 24" width="16" height="16"><path d="M4 9v6h4l5 4V5L8 9z" fill="currentColor"/><path d="M16 9l5 6M21 9l-5 6" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/></svg>';
function pad(n){return n<10?'0'+n:''+n;}
function fmt(t){
  if(!isFinite(t)||t<0)t=0;t=Math.floor(t);
  var h=Math.floor(t/3600),m=Math.floor((t-h*3600)/60),s=t-h*3600-m*60;
  return h>0?h+':'+pad(m)+':'+pad(s):m+':'+pad(s);
}
function dur(){return isFinite(a.duration)?a.duration:0;}
function refresh(){
  document.getElementById('cur').textContent=fmt(a.currentTime);
  document.getElementById('dur').textContent=fmt(dur());
  if(!st.drag)seek.value=dur()>0?Math.round(a.currentTime/dur()*1000):0;
  bPlay.innerHTML=a.paused?ICON_PLAY:ICON_PAUSE;
  bPlay.title=a.paused?'%PLAY%':'%PAUSE%';
  bMute.innerHTML=(a.muted||a.volume===0)?ICON_MUTE:ICON_VOL;
  bMute.title=(a.muted||a.volume===0)?'%UNMUTE%':'%MUTE%';
  vol.value=a.muted?0:Math.round(a.volume*100);
}
function showError(){
  st.ok=false;bar.classList.add('off');a.pause();
  document.getElementById('stage').style.display='none';msg.textContent=hooks.fail();msg.style.display='flex';
}
function load(url){
  st.loads++;st.error='';st.ok=false;
  document.getElementById('stage').style.display='flex';msg.style.display='none';
  hooks.loading();a.src=url;a.load();
}
a.addEventListener('loadedmetadata',function(){
  st.ok=true;st.error='';bar.classList.remove('off');
  if(st.resume>0&&st.resume<dur()){a.currentTime=st.resume;}
  st.resume=0;hooks.meta();refresh();
});
['durationchange','timeupdate','play','pause','ended','volumechange','seeked'].forEach(function(n){a.addEventListener(n,refresh);});
a.addEventListener('error',showError);
function toggle(){if(!st.ok)return;if(a.paused){var p=a.play();if(p&&p.catch)p.catch(function(){});}else a.pause();}
function seekBy(d){if(!st.ok)return;a.currentTime=Math.max(0,Math.min(dur(),a.currentTime+d));}
function volBy(d){a.muted=false;a.volume=Math.max(0,Math.min(1,a.volume+d));}
bPlay.onclick=function(){toggle();bPlay.blur();};
bMute.onclick=function(){a.muted=!a.muted;bMute.blur();};
seek.addEventListener('input',function(){st.drag=true;if(st.ok)a.currentTime=seek.value/1000*dur();});
seek.addEventListener('change',function(){st.drag=false;seek.blur();});
vol.addEventListener('input',function(){a.muted=false;a.volume=vol.value/100;});
vol.addEventListener('change',function(){vol.blur();});
document.addEventListener('keydown',function(e){
  if(e.altKey||e.ctrlKey||e.metaKey||!st.ok)return;var k=e.key,used=true;
  if(hooks.key(k)){e.preventDefault();e.stopPropagation();return;}
  if(k===' ')toggle();else if(k==='ArrowLeft')seekBy(-5);else if(k==='ArrowRight')seekBy(5);
  else if(k==='ArrowUp')volBy(0.1);else if(k==='ArrowDown')volBy(-0.1);else if(k==='m'||k==='M')a.muted=!a.muted;
  else used=false;
  if(used){e.preventDefault();e.stopPropagation();}
},true);
document.getElementById('title').textContent='%NAME%';
document.getElementById('meta').textContent='%FSIZE%';
seek.title='%SEEK%';vol.title='%VOLUME%';
%EXTRA%
window.PrestoMedia={
  reload:function(url,sizeText){document.getElementById('meta').textContent=sizeText;hooks.sizeText(sizeText);if(a.readyState>0)st.resume=a.currentTime;a.pause();load(url);},
  play:function(){toggle();},pause:function(){a.pause();},
  seek:function(t){if(st.ok)a.currentTime=t;},setVolume:function(v){a.muted=false;a.volume=Math.max(0,Math.min(1,v));},
  state:function(){return JSON.stringify({ok:st.ok,error:st.error,duration:dur(),readyState:a.readyState,paused:a.paused,
    ended:a.ended,currentTime:a.currentTime,volume:a.volume,muted:a.muted,loads:st.loads,
    seekableEnd:a.seekable.length?a.seekable.end(a.seekable.length-1):0,curText:document.getElementById('cur').textContent,
    durText:document.getElementById('dur').textContent,src:a.getAttribute('src'),extra:hooks.state()});}
};
refresh();load('%URL%');
})();
)JS";

}  // namespace

MediaKind mediaKindOf(const std::filesystem::path& path) {
    const std::string ext = extensionOf(path);
    if (ext.empty()) return MediaKind::None;
    if (oneOf(ext, {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".svg", ".ico"})) return MediaKind::Image;
    if (oneOf(ext, {".mp3", ".wav", ".ogg", ".oga", ".flac", ".m4a", ".aac", ".opus"})) return MediaKind::Audio;
    if (oneOf(ext, {".mp4", ".webm", ".mkv", ".mov", ".m4v", ".ogv"})) return MediaKind::Video;
    return MediaKind::None;
}

bool hasMediaViewer(MediaKind kind) { return kind != MediaKind::None; }

const char* mediaMime(const std::filesystem::path& path) {
    const std::string ext = extensionOf(path);
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif") return "image/gif";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".webp") return "image/webp";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".mp3") return "audio/mpeg";
    if (ext == ".wav") return "audio/wav";
    if (ext == ".ogg" || ext == ".oga" || ext == ".opus") return "audio/ogg";
    if (ext == ".flac") return "audio/flac";
    if (ext == ".m4a") return "audio/mp4";
    if (ext == ".aac") return "audio/aac";
    if (ext == ".mp4" || ext == ".m4v") return "video/mp4";
    if (ext == ".webm") return "video/webm";
    if (ext == ".ogv") return "video/ogg";
    if (ext == ".mov") return "video/quicktime";
    if (ext == ".mkv") return "video/x-matroska";
    return "application/octet-stream";
}

std::string htmlEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(ch);
        }
    }
    return out;
}

std::string formatFileSize(uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    static constexpr const char* kUnits[] = {"KB", "MB", "GB", "TB"};
    double v = static_cast<double>(bytes) / 1024.0;
    size_t unit = 0;
    while (v >= 1024.0 && unit + 1 < std::size(kUnits)) {
        v /= 1024.0;
        ++unit;
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f %s", v, kUnits[unit]);
    return buf;
}

double clampZoom(double zoom) { return std::clamp(zoom, kMinZoom, kMaxZoom); }

double fitScale(double imageW, double imageH, double viewW, double viewH) {
    if (imageW <= 0 || imageH <= 0) return 1.0;
    return clampZoom(std::min({1.0, viewW / imageW, viewH / imageH}));
}

double stepZoom(double zoom, double steps) { return clampZoom(zoom * std::pow(kZoomStep, steps)); }

namespace {
double constrainAxis(double pos, double size, double view) {
    if (size <= view) return (view - size) / 2.0;
    return std::min(0.0, std::max(view - size, pos));
}
}  // namespace

ImageView constrainView(ImageView v, double imageW, double imageH, double viewW, double viewH) {
    v.x = constrainAxis(v.x, imageW * v.scale, viewW);
    v.y = constrainAxis(v.y, imageH * v.scale, viewH);
    return v;
}

ImageView zoomAt(ImageView v, double newScale, double cx, double cy, double imageW, double imageH, double viewW, double viewH) {
    newScale = clampZoom(newScale);
    const double k = newScale / v.scale;
    v.x = cx - (cx - v.x) * k;
    v.y = cy - (cy - v.y) * k;
    v.scale = newScale;
    return constrainView(v, imageW, imageH, viewW, viewH);
}

ImageView fitView(double imageW, double imageH, double viewW, double viewH) {
    ImageView v;
    v.scale = fitScale(imageW, imageH, viewW, viewH);
    v.x = (viewW - imageW * v.scale) / 2.0;
    v.y = (viewH - imageH * v.scale) / 2.0;
    return v;
}

std::string mediaUrl(std::string_view host, std::string_view fileName, uint64_t version) {
    return "https://" + std::string(host) + "/" + percentEncodePathSegment(fileName) + "?v=" + std::to_string(version);
}

std::string buildImagePageHtml(const ImagePage& page) {
    const std::string style = substitute(kStyle, {{"%BG%", hexColor(page.background)},
                                                   {"%PANEL%", hexColor(page.panel)},
                                                   {"%TEXT%", hexColor(page.text)},
                                                   {"%DIM%", hexColor(page.dim)},
                                                   {"%BORDER%", hexColor(page.border)},
                                                   {"%ACCENT%", hexColor(page.accent)}});
    const std::string script = substitute(kScript, {{"%MINZ%", numberText(kMinZoom)},
                                                     {"%MAXZ%", numberText(kMaxZoom)},
                                                     {"%STEP%", numberText(kZoomStep)},
                                                     {"%FAILED%", jsString(page.failedText)},
                                                     {"%ZIN%", jsString(page.zoomInLabel)},
                                                     {"%ZOUT%", jsString(page.zoomOutLabel)},
                                                     {"%FIT%", jsString(page.fitLabel)},
                                                     {"%ACTUAL%", jsString(page.actualLabel)},
                                                     {"%NAME%", jsString(page.fileName)},
                                                     {"%FSIZE%", jsString(formatFileSize(page.fileBytes))},
                                                     {"%URL%", jsString(page.url)}});

    std::string out = "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"color-scheme\" content=\"dark\">";
    out += "<title>" + htmlEscape(page.fileName) + "</title><style>" + style + "</style></head><body>";
    out += kBody;
    out += "<script>" + script + "</script></body></html>";
    return out;
}

std::string formatMediaTime(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) seconds = 0;
    const uint64_t t = static_cast<uint64_t>(std::floor(seconds));
    const uint64_t h = t / 3600, m = (t - h * 3600) / 60, s = t - h * 3600 - m * 60;
    char buf[40];
    if (h > 0) std::snprintf(buf, sizeof buf, "%llu:%02llu:%02llu", static_cast<unsigned long long>(h), static_cast<unsigned long long>(m), static_cast<unsigned long long>(s));
    else std::snprintf(buf, sizeof buf, "%llu:%02llu", static_cast<unsigned long long>(m), static_cast<unsigned long long>(s));
    return buf;
}

namespace {

Fill colorFill(const uint32_t bg, uint32_t panel, uint32_t text, uint32_t dim, uint32_t border, uint32_t accent) {
    return {{"%BG%", hexColor(bg)},         {"%PANEL%", hexColor(panel)},   {"%TEXT%", hexColor(text)},
            {"%DIM%", hexColor(dim)},       {"%BORDER%", hexColor(border)}, {"%ACCENT%", hexColor(accent)}};
}

// 音声と動画の共通のページ。extraScript は動画だけの追加 (空なら音声)
std::string buildPlayerPage(const std::string& style, const char* body, const char* extraScript, const std::string& fileName, const Fill& textFill) {
    Fill fill = textFill;
    const std::string extra = substitute(extraScript, fill);
    fill.emplace_back("%EXTRA%", extra);
    const std::string script = substitute(kMediaScript, fill);
    std::string out = "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"color-scheme\" content=\"dark\">";
    out += "<title>" + htmlEscape(fileName) + "</title><style>" + style + "</style></head><body>";
    out += body;
    out += "<script>" + script + "</script></body></html>";
    return out;
}

}  // namespace

std::string buildAudioPageHtml(const AudioPage& page) {
    const std::string style = substitute(std::string(kPageStyleHead) + kBarStyle + kAudioStyle,
                                         colorFill(page.background, page.panel, page.text, page.dim, page.border, page.accent));
    return buildPlayerPage(style, kAudioBody, "", page.fileName,
                           {{"%FAILED%", jsString(page.failedText)},
                            {"%PLAY%", jsString(page.playLabel)},
                            {"%PAUSE%", jsString(page.pauseLabel)},
                            {"%UNMUTE%", jsString(page.unmuteLabel)},
                            {"%MUTE%", jsString(page.muteLabel)},
                            {"%SEEK%", jsString(page.seekLabel)},
                            {"%VOLUME%", jsString(page.volumeLabel)},
                            {"%NAME%", jsString(page.fileName)},
                            {"%FSIZE%", jsString(formatFileSize(page.fileBytes))},
                            {"%URL%", jsString(page.url)}});
}

std::string buildVideoPageHtml(const VideoPage& page) {
    const std::string style = substitute(std::string(kPageStyleHead) + kBarStyle + kVideoStyle,
                                         colorFill(page.background, page.panel, page.text, page.dim, page.border, page.accent));
    return buildPlayerPage(style, kVideoBody, kVideoExtra, page.fileName,
                           {{"%FAILED%", jsString(page.failedText)},
                            {"%UNSUPPORTED%", jsString(page.unsupportedText)},
                            {"%NOVIDEO%", jsString(page.noVideoText)},
                            {"%FULLSCREEN%", jsString(page.fullscreenLabel)},
                            {"%SPEED%", jsString(page.speedLabel)},
                            {"%PLAY%", jsString(page.playLabel)},
                            {"%PAUSE%", jsString(page.pauseLabel)},
                            {"%UNMUTE%", jsString(page.unmuteLabel)},
                            {"%MUTE%", jsString(page.muteLabel)},
                            {"%SEEK%", jsString(page.seekLabel)},
                            {"%VOLUME%", jsString(page.volumeLabel)},
                            {"%NAME%", jsString(page.fileName)},
                            {"%FSIZE%", jsString(formatFileSize(page.fileBytes))},
                            {"%URL%", jsString(page.url)}});
}

RangeKind parseByteRange(std::string_view header, uint64_t fileSize, ByteRange& out) {
    while (!header.empty() && (header.front() == ' ' || header.front() == '\t')) header.remove_prefix(1);
    while (!header.empty() && (header.back() == ' ' || header.back() == '\t')) header.remove_suffix(1);
    if (!header.starts_with("bytes=")) return RangeKind::None;
    header.remove_prefix(6);
    if (header.empty() || header.find(',') != std::string_view::npos) return RangeKind::None;
    const size_t dash = header.find('-');
    if (dash == std::string_view::npos) return RangeKind::None;
    auto number = [](std::string_view s, uint64_t& v) {
        if (s.empty() || s.size() > 18) return false;  // 18 桁までなら溢れない
        v = 0;
        for (const char ch : s) {
            if (ch < '0' || ch > '9') return false;
            v = v * 10 + static_cast<uint64_t>(ch - '0');
        }
        return true;
    };
    const std::string_view a = header.substr(0, dash), b = header.substr(dash + 1);
    uint64_t first = 0, last = 0;
    if (a.empty()) {  // 末尾から n バイト
        uint64_t n = 0;
        if (!number(b, n)) return RangeKind::None;
        if (n == 0 || fileSize == 0) return RangeKind::Unsatisfiable;
        first = n >= fileSize ? 0 : fileSize - n;
        last = fileSize - 1;
    } else {
        if (!number(a, first)) return RangeKind::None;
        if (b.empty()) last = fileSize ? fileSize - 1 : 0;
        else if (!number(b, last) || last < first) return RangeKind::None;  // 逆順は無効 = 無視
        if (first >= fileSize) return RangeKind::Unsatisfiable;
        last = std::min(last, fileSize - 1);
    }
    out = {first, last};
    return RangeKind::Satisfiable;
}

}  // namespace app
