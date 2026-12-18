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

std::string hexColor(uint32_t rgb) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "#%06X", rgb & 0xFFFFFFu);
    return buf;
}

std::string numberText(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

using Fill = std::vector<std::pair<std::string_view, std::string>>;

// %名前% を 1 回の走査で置き換える (差し込んだ文字列の中の %...% は置き換えない)
std::string substitute(std::string_view tpl, const Fill& fill) {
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

}  // namespace

MediaKind mediaKindOf(const std::filesystem::path& path) {
    const std::string ext = extensionOf(path);
    if (ext.empty()) return MediaKind::None;
    if (oneOf(ext, {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".svg", ".ico"})) return MediaKind::Image;
    if (oneOf(ext, {".mp3", ".wav", ".ogg", ".oga", ".flac", ".m4a", ".aac", ".opus"})) return MediaKind::Audio;
    if (oneOf(ext, {".mp4", ".webm", ".mkv", ".mov", ".m4v", ".ogv"})) return MediaKind::Video;
    return MediaKind::None;
}

bool hasMediaViewer(MediaKind kind) { return kind == MediaKind::Image; }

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

}  // namespace app
