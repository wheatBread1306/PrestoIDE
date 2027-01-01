// Pure functions of the WGSL preview: the entry points, and the source that is handed to WebGPU.
(function(global){
'use strict';

// comments become spaces (line breaks stay). Block comments nest
function stripComments(s){
  var out=[],depth=0,i=0,n=s.length;
  while(i<n){
    var c=s[i],d=i+1<n?s[i+1]:'';
    if(depth===0&&c==='/'&&d==='/'){while(i<n&&s[i]!=='\n'){out.push(' ');i++;}}
    else if(c==='/'&&d==='*'){depth++;out.push('  ');i+=2;}
    else if(depth>0&&c==='*'&&d==='/'){depth--;out.push('  ');i+=2;}
    else{out.push(depth>0&&c!=='\n'?' ':c);i++;}
  }
  return out.join('');
}
// the function after @vertex, @fragment or @compute; other attributes may stand in between
function entry(code,stage){
  var m=new RegExp('@\\s*'+stage+'\\b(?:\\s*@\\s*\\w+(?:\\s*\\([^)]*\\))?)*\\s*fn\\s+([A-Za-z_]\\w*)').exec(code);
  return m?m[1]:'';
}
function hasStage(code,stage){return new RegExp('@\\s*'+stage+'\\b').test(code);}
// did the user declare @group(0) @binding(0) (either order)?
function declaresUniforms(code){
  return /@\s*group\s*\(\s*0\s*\)\s*@\s*binding\s*\(\s*0\s*\)|@\s*binding\s*\(\s*0\s*\)\s*@\s*group\s*\(\s*0\s*\)/.test(code);
}
function countLines(s){
  if(s==='')return 0;
  var n=0;
  for(var i=s.indexOf('\n');i>=0;i=s.indexOf('\n',i+1))n++;
  return s[s.length-1]==='\n'?n:n+1;
}

var UNIFORMS='struct PrestoUniforms {\n'+
  '    iResolution: vec3f,\n'+
  '    iTime: f32,\n'+
  '    iMouse: vec4f,\n'+
  '    iTimeDelta: f32,\n'+
  '    iFrame: u32,\n'+
  '}\n'+
  '@group(0) @binding(0) var<uniform> presto: PrestoUniforms;\n';
var VERTEX='struct PrestoVertexOut {\n'+
  '    @builtin(position) position: vec4f,\n'+
  '    @location(0) uv: vec2f,\n'+
  '}\n'+
  '@vertex\n'+
  'fn presto_vs(@builtin(vertex_index) index: u32) -> PrestoVertexOut {\n'+
  '    var corners = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));\n'+
  '    let p = corners[index];\n'+
  '    var out: PrestoVertexOut;\n'+
  '    out.position = vec4f(p, 0.0, 1.0);\n'+
  '    out.uv = vec2f((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);\n'+
  '    return out;\n'+
  '}\n';

// Added code goes after the user's code, so the line numbers WebGPU reports are the editor's.
// problem: '' or 'compute' (only @compute) or 'nofragment'
function compose(user){
  var r={text:'',mode:'fragment',esVersion:0,userLines:countLines(user),vs:'',fs:'',problem:''};
  var code=stripComments(user);
  r.fs=entry(code,'fragment');
  r.vs=entry(code,'vertex');
  if(!r.fs)r.problem=hasStage(code,'compute')&&!hasStage(code,'fragment')?'compute':'nofragment';
  var out=user;
  if(out&&out[out.length-1]!=='\n')out+='\n';
  out+='\n// ---- added by the PrestoIDE preview ----\n';
  if(!declaresUniforms(code))out+=UNIFORMS;
  if(!r.vs){r.vs='presto_vs';out+=VERTEX;}
  r.text=out;
  return r;
}

global.PrestoWgsl={compose:compose};
})(this);
