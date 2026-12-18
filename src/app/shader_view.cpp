#include "app/shader_view.h"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <utility>

#include "app/media_view.h"

namespace app {

namespace {

std::string lowerShaderExt(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return s;
}

std::string asciiExtension(const std::filesystem::path& p) {
    std::string out;
    const std::filesystem::path ext = p.extension();  // 一時オブジェクトの native() を range-for に渡さない
    for (const wchar_t ch : ext.native()) {
        if (ch >= 0x80) return {};
        out.push_back(static_cast<char>(ch));
    }
    return lowerShaderExt(std::move(out));
}

std::string stageFromExtension(const std::string& ext) {
    if (ext == ".vert") return "vert";
    if (ext == ".frag") return "frag";
    if (ext == ".geom") return "geom";
    if (ext == ".comp") return "comp";
    if (ext == ".tesc") return "tesc";
    if (ext == ".tese") return "tese";
    return {};
}

// コメントを空白にする (改行は残す)。文字列リテラルの無い GLSL の、main や mainImage の探し物に使う
std::string stripComments(std::string_view s) {
    std::string out(s);
    for (size_t i = 0; i < out.size();) {
        if (out[i] == '/' && i + 1 < out.size() && out[i + 1] == '/') {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
        } else if (out[i] == '/' && i + 1 < out.size() && out[i + 1] == '*') {
            out[i++] = ' ';
            out[i++] = ' ';
            while (i < out.size() && !(out[i] == '*' && i + 1 < out.size() && out[i + 1] == '/')) {
                if (out[i] != '\n') out[i] = ' ';
                ++i;
            }
            if (i < out.size()) {
                out[i++] = ' ';
                out[i++] = ' ';
            }
        } else {
            ++i;
        }
    }
    return out;
}

bool hasMainFunction(std::string_view code) {
    static const std::regex re(R"(\bvoid\s+main\s*\()");
    const std::string s(code);
    return std::regex_search(s, re);
}

bool hasMainImage(std::string_view code) {
    static const std::regex re(R"(\bmainImage\s*\()");
    const std::string s(code);
    return std::regex_search(s, re);
}

std::string_view trimView(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

struct VersionLine {
    size_t begin = std::string::npos, end = 0;  // その行の中身 (改行は含まない)
    std::string text;                            // 例 "#version 300 es" (行末のコメントは除く)
    int es = 300;
};

// 先頭の、空行とコメントだけの行より後の 1 行目が #version か
VersionLine findVersionLine(std::string_view user) {
    VersionLine v;
    bool inBlock = false;
    size_t at = 0;
    while (at <= user.size()) {
        size_t eol = user.find('\n', at);
        if (eol == std::string_view::npos) eol = user.size();
        const std::string_view line = user.substr(at, eol - at);
        const std::string_view t = trimView(line);
        bool skip = false;
        if (inBlock) {
            skip = true;
            if (t.find("*/") != std::string_view::npos) inBlock = false;
        } else if (t.empty() || t.starts_with("//")) {
            skip = true;
        } else if (t.starts_with("/*")) {
            skip = true;
            if (t.find("*/", 2) == std::string_view::npos) inBlock = true;
        }
        if (!skip) {
            if (t.starts_with("#version")) {
                v.begin = at;
                v.end = at + line.size();
                std::string body(t);
                if (const size_t c = body.find("//"); c != std::string::npos) body.resize(c);
                while (!body.empty() && (body.back() == ' ' || body.back() == '\t' || body.back() == '\r')) body.pop_back();
                v.text = body;
                std::string rest = body.substr(8);
                size_t i = 0;
                while (i < rest.size() && std::isspace(static_cast<unsigned char>(rest[i]))) ++i;
                const int number = std::atoi(rest.c_str() + i);
                const bool es = rest.find("es") != std::string::npos;
                v.es = (number == 300 && es) ? 300 : (number == 100 ? 100 : 0);
            }
            return v;
        }
        if (eol >= user.size()) break;
        at = eol + 1;
    }
    return v;
}

int countLines(std::string_view s) {
    if (s.empty()) return 0;
    int n = static_cast<int>(std::count(s.begin(), s.end(), '\n'));
    return s.back() == '\n' ? n : n + 1;
}

constexpr const char* kMainImagePrelude =
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform vec3 iResolution;\n"
    "uniform float iTime;\n"
    "uniform float iTimeDelta;\n"
    "uniform int iFrame;\n"
    "uniform vec4 iMouse;\n"
    "out vec4 prestoFragColor;\n";

constexpr const char* kMainImageEpilogue =
    "void main() {\n"
    "  vec4 prestoColor = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "  mainImage(prestoColor, gl_FragCoord.xy);\n"
    "  prestoFragColor = prestoColor;\n"
    "}\n";

}  // namespace

// ---- ステージ ----

std::string glslStageOf(const std::filesystem::path& path, std::string_view text) {
    const std::string ext = asciiExtension(path);
    if (const std::string s = stageFromExtension(ext); !s.empty()) return s;
    if (ext != ".glsl") return {};
    // a.frag.glsl
    const std::filesystem::path stem = path.stem();
    if (const std::string s = stageFromExtension(asciiExtension(stem)); !s.empty()) return s;
    static const std::regex pragma(R"(#\s*pragma\s+shader_stage\s*\(\s*(\w+)\s*\))");
    const std::string code = stripComments(text);
    std::smatch m;
    if (std::regex_search(code, m, pragma)) {
        const std::string name = m[1].str();
        if (name == "vertex") return "vert";
        if (name == "fragment") return "frag";
        if (name == "compute") return "comp";
        if (name == "geometry") return "geom";
        if (name == "tesscontrol") return "tesc";
        if (name == "tesseval") return "tese";
    }
    return "frag";
}

bool isGlslPreviewable(const std::filesystem::path& path, std::string_view text) {
    const std::string ext = asciiExtension(path);
    if (ext != ".frag" && ext != ".glsl") return false;
    return glslStageOf(path, text) == "frag";
}

bool isGlslCheckable(std::string_view text) {
    const std::string code = stripComments(text);
    return hasMainFunction(code) || hasMainImage(code);
}

// ---- プレビュー用のソース ----

ShaderSource composeGlslPreview(std::string_view user) {
    ShaderSource r;
    r.userLines = countLines(user);
    const std::string code = stripComments(user);
    r.mode = hasMainFunction(code) || !hasMainImage(code) ? ShaderMode::Main : ShaderMode::MainImage;

    const VersionLine ver = findVersionLine(user);
    std::string body(user);
    if (ver.begin != std::string::npos) {
        body.erase(ver.begin, ver.end - ver.begin);  // 元の位置を空行にして、行数を変えない
        r.version = ver.text;
    }

    std::string out;
    if (r.mode == ShaderMode::MainImage) {
        r.esVersion = 300;
        out = "#version 300 es\n";
        out += kMainImagePrelude;
    } else if (ver.begin != std::string::npos) {
        r.esVersion = ver.es;
        out = ver.text + "\n";
    } else {
        r.esVersion = 300;
        out = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
    }
    out += "#line 1\n";
    out += body;
    if (out.back() != '\n') out += '\n';
    if (r.mode == ShaderMode::MainImage) out += kMainImageEpilogue;
    r.text = std::move(out);
    return r;
}

// ---- WGSL ----

namespace {

// WGSL のコメントを空白にする (改行は残す)。ブロックコメントは入れ子にできる
std::string stripWgslComments(std::string_view s) {
    std::string out(s);
    int depth = 0;
    for (size_t i = 0; i < out.size();) {
        const bool two = i + 1 < out.size();
        if (depth == 0 && out[i] == '/' && two && out[i + 1] == '/') {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
        } else if (out[i] == '/' && two && out[i + 1] == '*') {
            ++depth;
            out[i++] = ' ';
            out[i++] = ' ';
        } else if (depth > 0 && out[i] == '*' && two && out[i + 1] == '/') {
            --depth;
            out[i++] = ' ';
            out[i++] = ' ';
        } else {
            if (depth > 0 && out[i] != '\n') out[i] = ' ';
            ++i;
        }
    }
    return out;
}

// "@vertex" "@fragment" "@compute" に続く関数の名前。間に別の属性 (@diagnostic(...) など) があってもよい。無ければ空
std::string wgslEntry(const std::string& code, const char* stage) {
    const std::regex re(std::string(R"(@\s*)") + stage + R"(\b(?:\s*@\s*\w+(?:\s*\([^)]*\))?)*\s*fn\s+([A-Za-z_]\w*))");
    std::smatch m;
    return std::regex_search(code, m, re) ? m[1].str() : std::string();
}

bool hasWgslStage(const std::string& code, const char* stage) {
    const std::regex re(std::string(R"(@\s*)") + stage + R"(\b)");
    return std::regex_search(code, re);
}

// 利用者が @group(0) @binding(0) を自分で宣言しているか (順序はどちらでもよい)
bool declaresUniformBinding(const std::string& code) {
    static const std::regex re(R"(@\s*group\s*\(\s*0\s*\)\s*@\s*binding\s*\(\s*0\s*\)|@\s*binding\s*\(\s*0\s*\)\s*@\s*group\s*\(\s*0\s*\))");
    return std::regex_search(code, re);
}

// 利用者のコードの後ろに足す部分 (モジュール直下の宣言は順序に依らないので、後ろに置けば行番号が変わらない)。
// ユニフォームは group(0) binding(0) で、利用者が自分で宣言していないときだけ足す。頂点シェーダーも、利用者が @vertex を書かなかったときだけ足す。
// 足すユニフォームを利用者のファイルにそのまま書けば、エディターの診断 (wgsl-analyzer) にも見える
constexpr const char* kWgslUniforms =
    "struct PrestoUniforms {\n"
    "    iResolution: vec3f,\n"
    "    iTime: f32,\n"
    "    iMouse: vec4f,\n"
    "    iTimeDelta: f32,\n"
    "    iFrame: u32,\n"
    "}\n"
    "@group(0) @binding(0) var<uniform> presto: PrestoUniforms;\n";

constexpr const char* kWgslVertex =
    "struct PrestoVertexOut {\n"
    "    @builtin(position) position: vec4f,\n"
    "    @location(0) uv: vec2f,\n"
    "}\n"
    "@vertex\n"
    "fn presto_vs(@builtin(vertex_index) index: u32) -> PrestoVertexOut {\n"
    "    var corners = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));\n"
    "    let p = corners[index];\n"
    "    var out: PrestoVertexOut;\n"
    "    out.position = vec4f(p, 0.0, 1.0);\n"
    "    out.uv = vec2f((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);\n"
    "    return out;\n"
    "}\n";

}  // namespace

bool isWgslPreviewable(const std::filesystem::path& path) { return asciiExtension(path) == ".wgsl"; }

ShaderSource composeWgslPreview(std::string_view user) {
    ShaderSource r;
    r.mode = ShaderMode::Fragment;
    r.esVersion = 0;
    r.userLines = countLines(user);
    const std::string code = stripWgslComments(user);
    r.fragmentEntry = wgslEntry(code, "fragment");
    r.vertexEntry = wgslEntry(code, "vertex");
    if (r.fragmentEntry.empty()) {
        r.problem = hasWgslStage(code, "compute") && !hasWgslStage(code, "fragment") ? ShaderProblem::ComputeOnly : ShaderProblem::NoFragment;
    }
    std::string out(user);
    if (!out.empty() && out.back() != '\n') out += '\n';
    out += "\n// ---- added by the PrestoIDE preview ----\n";
    if (!declaresUniformBinding(code)) out += kWgslUniforms;
    if (r.vertexEntry.empty()) {
        r.vertexEntry = "presto_vs";
        out += kWgslVertex;
    }
    r.text = std::move(out);
    return r;
}

// ---- コンパイラの出力 ----

std::vector<ShaderMessage> parseShaderLog(std::string_view log) {
    static const std::regex located(R"(^(ERROR|WARNING):\s*([^:\s]+):(\d+):\s*(.*)$)");
    static const std::regex other(R"(^(ERROR|WARNING):\s*(.*)$)");
    std::vector<ShaderMessage> out;
    std::set<std::string> seen;
    const std::string all(log);
    size_t at = 0;
    while (at <= all.size()) {
        size_t eol = all.find('\n', at);
        if (eol == std::string::npos) eol = all.size();
        std::string line = all.substr(at, eol - at);
        at = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        std::smatch m;
        ShaderMessage msg;
        if (std::regex_match(line, m, located)) {
            msg.error = m[1].str() == "ERROR";
            msg.line = std::max(1, std::atoi(m[3].str().c_str()));
            msg.text = m[4].str();
            if (msg.text == "'' : compilation terminated") continue;  // 直前のエラーの繰り返し
        } else if (std::regex_match(line, m, other)) {
            const std::string rest = m[2].str();
            if (rest.find("compilation error") != std::string::npos || rest.find("No code generated") != std::string::npos ||
                rest.find("SPIR-V") != std::string::npos || rest.empty())
                continue;
            msg.error = m[1].str() == "ERROR";
            msg.text = rest;
        } else {
            continue;
        }
        if (seen.insert(std::to_string(msg.line) + (msg.error ? "E" : "W") + msg.text).second) out.push_back(std::move(msg));
    }
    return out;
}

// ---- プレビューのページ ----

namespace {

constexpr const char* kShaderStyle = R"CSS(
html,body{margin:0;height:100%;overflow:hidden;background:%BG%;color:%TEXT%;
font-family:'Segoe UI','Yu Gothic UI',sans-serif;font-size:12px;user-select:none;}
body{display:flex;flex-direction:column;}
#notice{flex:none;padding:5px 10px;border-bottom:1px solid %BORDER%;background:%PANEL%;color:%DIM%;line-height:1.45;}
#stage{flex:1;min-height:0;position:relative;overflow:hidden;background:#000;}
#cv{position:absolute;left:0;top:0;width:100%;height:100%;display:block;}
#errors{position:absolute;left:8px;right:8px;bottom:8px;max-height:60%;overflow:auto;padding:8px 10px;
background:rgba(24,24,26,.92);border:1px solid %ERR%;border-radius:4px;font-family:Consolas,'Cascadia Mono',monospace;font-size:12px;
user-select:text;}
#errors.hidden{display:none;}
#errors .title{color:%ERR%;font-weight:bold;margin-bottom:4px;font-family:'Segoe UI','Yu Gothic UI',sans-serif;}
#errors ul{margin:0;padding:0;list-style:none;}
#errors li{white-space:pre-wrap;word-break:break-word;margin:2px 0;}
#errors li.warn .ln{color:%WARN%;}
#errors li .ln{color:%ERR%;font-weight:bold;margin-right:8px;}
#errors li .wrap{color:%DIM%;margin-left:6px;}
#errors .hint{color:%DIM%;margin-top:6px;font-family:'Segoe UI','Yu Gothic UI',sans-serif;}
#msg{position:absolute;left:0;right:0;top:0;bottom:0;display:none;align-items:center;justify-content:center;
padding:24px;text-align:center;font-size:14px;color:%DIM%;background:%BG%;}
#bar{flex:none;height:27px;border-top:1px solid %BORDER%;background:%PANEL%;display:flex;align-items:center;gap:12px;
padding:0 10px;white-space:nowrap;overflow:hidden;}
#bar .name{overflow:hidden;text-overflow:ellipsis;min-width:40px;}
#bar .sp{flex:1;}
#bar .dim{color:%DIM%;}
#bar button{font:inherit;color:%TEXT%;background:transparent;border:1px solid %BORDER%;border-radius:4px;padding:1px 8px;cursor:pointer;}
#bar button:hover{border-color:%ACCENT%;}
)CSS";

constexpr const char* kShaderBody = R"HTML(
<div id="notice">%NOTICE%</div>
<div id="stage"><canvas id="cv"></canvas><div id="errors" class="hidden"><div class="title" id="errTitle"></div><ul id="errList"></ul><div class="hint" id="errHint"></div></div><div id="msg"></div></div>
<div id="bar"><span class="name" id="name">%FILE%</span><button id="bPlay" type="button"></button><button id="bReset" type="button"></button>
<span class="sp"></span><span class="dim" id="status"></span></div>
)HTML";

// ユニフォーム、時間、マウス、状態の行、エラーの表示は backend に依らない。描画と、ソースのコンパイルだけが backend ごと
// (WebGL2 は同期、WebGPU は Promise)。ページの外側 (PrestoShader の関数) は同じ
constexpr const char* kScriptHead = R"JS(
(function(){
var L={wrapper:'%L_WRAPPER%',play:'%L_PLAY%',pause:'%L_PAUSE%',reset:'%L_RESET%',title:'%L_TITLE%',hint:'%L_HINT%',unsupported:'%L_UNSUPPORTED%',compute:'%L_COMPUTE%',noFragment:'%L_NOFRAGMENT%'};
var cv=document.getElementById('cv'),stage=document.getElementById('stage');
var S={backend:'%BACKEND%',ok:false,hasProgram:false,error:'',errors:[],time:0,frame:0,paused:false,fps:0,width:0,height:0,
  mode:'',esVersion:0,userLines:0,compiles:0,failed:false,errorsShown:false,glVersion:'',renderer:''};
var dirty=true,mouse=[0,0,0,0],down=false,last=performance.now(),fpsStart=last,fpsCount=0,delta=0,statusAt=0;
var U={iResolution:['iResolution','u_resolution'],iTime:['iTime','u_time'],iTimeDelta:['iTimeDelta'],iFrame:['iFrame'],iMouse:['iMouse','u_mouse']};

var Backends={};
)JS";

constexpr const char* kBackendWebgl2 = R"JS(
Backends.webgl2={
  gl:null,prog:null,uni:{},
  VS300:'#version 300 es\nin vec2 a_pos;\nvoid main(){gl_Position=vec4(a_pos,0.0,1.0);}\n',
  VS100:'#version 100\nattribute vec2 a_pos;\nvoid main(){gl_Position=vec4(a_pos,0.0,1.0);}\n',
  init:function(){
    var gl=cv.getContext('webgl2',{antialias:false,alpha:false,preserveDrawingBuffer:true});
    if(!gl)return false;
    this.gl=gl;
    var b=gl.createBuffer();gl.bindBuffer(gl.ARRAY_BUFFER,b);
    gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1,3,-1,-1,3]),gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);gl.vertexAttribPointer(0,2,gl.FLOAT,false,0,0);
    S.glVersion=String(gl.getParameter(gl.VERSION));
    var ext=gl.getExtension('WEBGL_debug_renderer_info');
    S.renderer=String(ext?gl.getParameter(ext.UNMASKED_RENDERER_WEBGL):gl.getParameter(gl.RENDERER));
    return true;
  },
  shader:function(type,src){var gl=this.gl,s=gl.createShader(type);gl.shaderSource(s,src);gl.compileShader(s);return s;},
  // returns {ok,log}; the current program is replaced only when the compile succeeds
  compile:function(src,es){
    var gl=this.gl;
    var vs=this.shader(gl.VERTEX_SHADER,es===100?this.VS100:this.VS300);
    var fs=this.shader(gl.FRAGMENT_SHADER,src);
    var log='';
    if(!gl.getShaderParameter(fs,gl.COMPILE_STATUS)){
      log=gl.getShaderInfoLog(fs)||'ERROR: 0:1: compile failed';
      gl.deleteShader(vs);gl.deleteShader(fs);return {ok:false,log:log};
    }
    log=gl.getShaderInfoLog(fs)||'';
    var p=gl.createProgram();gl.attachShader(p,vs);gl.attachShader(p,fs);gl.bindAttribLocation(p,0,'a_pos');gl.linkProgram(p);
    gl.deleteShader(vs);gl.deleteShader(fs);
    if(!gl.getProgramParameter(p,gl.LINK_STATUS)){
      var pl=gl.getProgramInfoLog(p)||'link failed';gl.deleteProgram(p);
      return {ok:false,log:'ERROR: 0:1: '+pl};
    }
    if(this.prog)gl.deleteProgram(this.prog);
    this.prog=p;this.uni={};
    var n=gl.getProgramParameter(p,gl.ACTIVE_UNIFORMS);
    for(var i=0;i<n;i++){
      var info=gl.getActiveUniform(p,i),name=info.name.replace(/\[0\]$/,'');
      this.uni[name]={loc:gl.getUniformLocation(p,info.name),type:info.type};
    }
    return {ok:true,log:log};
  },
  hasProgram:function(){return !!this.prog;},
  setUniform:function(names,v){
    var gl=this.gl;
    for(var k=0;k<names.length;k++){
      var u=this.uni[names[k]];if(!u)continue;
      switch(u.type){
        case gl.FLOAT:gl.uniform1f(u.loc,v[0]);break;
        case gl.INT:gl.uniform1i(u.loc,Math.floor(v[0]));break;
        case gl.UNSIGNED_INT:gl.uniform1ui(u.loc,Math.floor(v[0]));break;
        case gl.FLOAT_VEC2:gl.uniform2f(u.loc,v[0],v[1]||0);break;
        case gl.FLOAT_VEC3:gl.uniform3f(u.loc,v[0],v[1]||0,v[2]||0);break;
        case gl.FLOAT_VEC4:gl.uniform4f(u.loc,v[0],v[1]||0,v[2]||0,v[3]||0);break;
      }
    }
  },
  draw:function(u){
    var gl=this.gl;if(!this.prog)return;
    gl.viewport(0,0,cv.width,cv.height);gl.useProgram(this.prog);
    for(var key in U)this.setUniform(U[key],u[key]);
    gl.drawArrays(gl.TRIANGLES,0,3);
  },
  pixel:function(x,y){
    var gl=this.gl,b=new Uint8Array(4);gl.readPixels(x,y,1,1,gl.RGBA,gl.UNSIGNED_BYTE,b);return [b[0],b[1],b[2],b[3]];
  }
};

)JS";

constexpr const char* kBackendWebgpu = R"JS(
Backends.webgpu={
  dev:null,ctx:null,fmt:'',pipe:null,bg:null,ub:null,layout:null,rd:null,ab:new ArrayBuffer(48),
  init:function(){
    var self=this;
    if(!navigator.gpu)return Promise.resolve(false);
    return navigator.gpu.requestAdapter().then(function(a){
      if(!a)return false;
      return a.requestDevice().then(function(d){
        var ctx=cv.getContext('webgpu');
        if(!ctx)return false;
        self.dev=d;self.ctx=ctx;self.fmt=navigator.gpu.getPreferredCanvasFormat();
        ctx.configure({device:d,format:self.fmt,alphaMode:'opaque'});
        self.f32=new Float32Array(self.ab);self.u32=new Uint32Array(self.ab);
        self.ub=d.createBuffer({size:48,usage:GPUBufferUsage.UNIFORM|GPUBufferUsage.COPY_DST});
        var bgl=d.createBindGroupLayout({entries:[{binding:0,visibility:GPUShaderStage.VERTEX|GPUShaderStage.FRAGMENT,buffer:{type:'uniform'}}]});
        self.layout=d.createPipelineLayout({bindGroupLayouts:[bgl]});
        self.bg=d.createBindGroup({layout:bgl,entries:[{binding:0,resource:{buffer:self.ub}}]});
        var info=a.info||{};
        S.renderer=[info.vendor,info.architecture,info.description].filter(Boolean).join(' ')||'WebGPU';
        S.glVersion=self.fmt;
        d.onuncapturederror=function(e){e.preventDefault();};
        d.lost.then(function(i){
          self.pipe=null;S.hasProgram=false;S.ok=false;S.failed=true;S.error=String(i&&i.message||'device lost');
          var m=document.getElementById('msg');m.textContent=S.error;m.style.display='flex';
        });
        return true;
      });
    }).catch(function(){return false;});
  },
  // returns a Promise of {ok,errors}; the current pipeline is replaced only when everything succeeds
  compile:function(src,es,opts){
    var self=this,d=this.dev,mod=d.createShaderModule({code:src});
    return mod.getCompilationInfo().then(function(info){
      var errors=[],bad=false;
      info.messages.forEach(function(m){
        if(m.type==='info')return;
        var e=m.type==='error';if(e)bad=true;
        errors.push({line:Math.max(1,m.lineNum||1),error:e,text:m.message});
      });
      if(bad)return {ok:false,errors:errors};
      d.pushErrorScope('validation');
      var pipe=d.createRenderPipeline({layout:self.layout,
        vertex:{module:mod,entryPoint:opts.vs||'presto_vs'},
        fragment:{module:mod,entryPoint:opts.fs||'fs_main',targets:[{format:self.fmt}]},
        primitive:{topology:'triangle-list'}});
      return d.popErrorScope().then(function(err){
        if(err){errors.push({line:1,error:true,text:String(err.message||err)});return {ok:false,errors:errors};}
        self.pipe=pipe;
        return {ok:true,errors:errors};
      });
    });
  },
  hasProgram:function(){return !!this.pipe;},
  draw:function(u){
    var d=this.dev,f=this.f32;if(!this.pipe)return;
    f[0]=u.iResolution[0];f[1]=u.iResolution[1];f[2]=u.iResolution[2];f[3]=u.iTime[0];
    // the page keeps iMouse with the origin at the bottom left (Shadertoy); WGSL uses the top left like @builtin(position). The sign of z and w is kept
    var h=u.iResolution[1],m=u.iMouse;
    f[4]=m[0];f[5]=h-m[1];f[6]=m[2];f[7]=(m[3]<0?-1:1)*(h-Math.abs(m[3]));
    f[8]=u.iTimeDelta[0];this.u32[9]=Math.floor(u.iFrame[0])>>>0;
    d.queue.writeBuffer(this.ub,0,this.ab);
    var enc=d.createCommandEncoder();
    var pass=enc.beginRenderPass({colorAttachments:[{view:this.ctx.getCurrentTexture().createView(),
      clearValue:{r:0,g:0,b:0,a:1},loadOp:'clear',storeOp:'store'}]});
    pass.setPipeline(this.pipe);pass.setBindGroup(0,this.bg);pass.draw(3);pass.end();
    d.queue.submit([enc.finish()]);
  },
  // x, y are device pixels with the origin at the top left (the same as @builtin(position))
  pixel:function(x,y){
    if(!this.rd)this.rd=document.createElement('canvas').getContext('2d',{willReadFrequently:true});
    // a WebGPU canvas is only readable in the task that rendered it, so render once more right here
    this.draw(uniforms());
    var c=this.rd;c.canvas.width=cv.width;c.canvas.height=cv.height;c.drawImage(cv,0,0);
    var b=c.getImageData(x,y,1,1).data;return [b[0],b[1],b[2],b[3]];
  }
};

)JS";

constexpr const char* kScriptTail = R"JS(
var B=Backends[S.backend];
function parseLog(log){
  var out=[],seen={};
  String(log).split(/\r?\n/).forEach(function(l){
    var m=/^(ERROR|WARNING):\s*[^:\s]+:(\d+):\s*(.*)$/.exec(l.replace(/\s+$/,''));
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
  S.errors.forEach(function(e){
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
  document.getElementById('bPlay').textContent=S.paused?L.play:L.pause;
  document.getElementById('bReset').textContent=L.reset;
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
  var opts=a[4]||{};
  if(opts.problem){finish({ok:false,errors:[{line:1,error:true,text:opts.problem==='compute'?L.compute:L.noFragment}]});return;}
  var token=++gen,r=B.compile(a[0],a[3],opts);
  if(r&&typeof r.then==='function'){r.then(function(x){if(token===gen)finish(x);});}else finish(r);
}
function boot(ok){
  if(!ok){
    S.failed=true;S.error=L.unsupported;
    var m=document.getElementById('msg');m.textContent=L.unsupported;m.style.display='flex';
    return;
  }
  ready=true;
  if(queued){var q=queued;queued=null;run(q);}
}

var P=window.PrestoShader={
  // text is the full source; mode is 'main' or 'mainImage' (GLSL) or 'fragment' (WGSL); opts is WGSL only: {vs, fs, problem}.
  // GLSL: #line 1 puts the user's first line at line 1. WGSL: the wrapper goes after the user's code, so the lines are the user's too
  setSource:function(text,userLines,mode,es,opts){
    S.userLines=userLines;S.mode=mode;S.esVersion=es;
    if(S.failed)return;
    var a=[text,userLines,mode,es,opts];
    if(!ready){queued=a;return;}
    run(a);
  },
  pause:function(){setPaused(true);},
  play:function(){setPaused(false);},
  resetTime:function(){S.time=0;S.frame=0;dirty=true;},
  state:function(){return JSON.stringify(S);},
  pixel:function(x,y){return JSON.stringify(B.pixel(x,y));}
};
var init=B.init();
if(init&&typeof init.then==='function'){init.then(boot,function(){boot(false);});}else boot(init);
updateButtons();resize();updateStatus();requestAnimationFrame(tick);
})();
)JS";


}  // namespace

std::string buildShaderPageHtml(const ShaderPage& page) {
    const bool wgsl = page.lang == ShaderLang::Wgsl;
    const PageFill fill = {
        {"%BG%", hexColor(page.background)},
        {"%PANEL%", hexColor(page.panel)},
        {"%TEXT%", hexColor(page.text)},
        {"%DIM%", hexColor(page.dim)},
        {"%BORDER%", hexColor(page.border)},
        {"%ACCENT%", hexColor(page.accent)},
        {"%ERR%", hexColor(page.error)},
        {"%WARN%", hexColor(page.warning)},
        {"%NOTICE%", htmlEscape(page.noticeText)},
        {"%FILE%", htmlEscape(page.fileName)},
        {"%L_WRAPPER%", jsString(page.wrapperLabel)},
        {"%L_PLAY%", jsString(page.playLabel)},
        {"%L_PAUSE%", jsString(page.pauseLabel)},
        {"%L_RESET%", jsString(page.resetLabel)},
        {"%L_TITLE%", jsString(page.errorTitle)},
        {"%L_HINT%", jsString(page.versionHint)},
        {"%L_UNSUPPORTED%", jsString(page.unsupportedText)},
        {"%L_COMPUTE%", jsString(page.computeText)},
        {"%L_NOFRAGMENT%", jsString(page.noFragmentText)},
        {"%BACKEND%", wgsl ? "webgpu" : "webgl2"},
    };
    std::string html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>";
    html += htmlEscape(page.fileName);
    html += "</title><style>";
    html += substitute(kShaderStyle, fill);
    html += "</style></head><body>";
    html += substitute(kShaderBody, fill);
    html += "<script>";
    html += substitute(std::string(kScriptHead) + (wgsl ? kBackendWebgpu : kBackendWebgl2) + kScriptTail, fill);
    html += "</script></body></html>";
    return html;
}

std::string shaderSetSourceScript(const ShaderSource& src) {
    std::string script = "PrestoShader.setSource(\"" + jsString(src.text) + "\"," + std::to_string(src.userLines) + ",\"" +
                         (src.mode == ShaderMode::Fragment ? "fragment" : src.mode == ShaderMode::MainImage ? "mainImage" : "main") + "\"," +
                         std::to_string(src.esVersion);
    if (src.mode == ShaderMode::Fragment) {
        const char* problem = src.problem == ShaderProblem::ComputeOnly ? "compute" : src.problem == ShaderProblem::NoFragment ? "nofragment" : "";
        script += ",{vs:\"" + jsString(src.vertexEntry) + "\",fs:\"" + jsString(src.fragmentEntry) + "\",problem:\"" + problem + "\"}";
    }
    return script + ")";
}

}  // namespace app
