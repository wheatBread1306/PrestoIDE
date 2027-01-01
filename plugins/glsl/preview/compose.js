// Pure functions of the GLSL preview: the shader stage, and the source that is handed to WebGL2.
(function(global){
'use strict';

function asciiExtension(name){
  var i=name.lastIndexOf('.');
  if(i<=0)return '';
  var ext=name.slice(i);
  return /^[\x00-\x7f]*$/.test(ext)?ext.toLowerCase():'';
}
var STAGE_EXT={'.vert':'vert','.frag':'frag','.geom':'geom','.comp':'comp','.tesc':'tesc','.tese':'tese'};
var PRAGMA={vertex:'vert',fragment:'frag',compute:'comp',geometry:'geom',tesscontrol:'tesc',tesseval:'tese'};
function stageFromExtension(ext){return Object.prototype.hasOwnProperty.call(STAGE_EXT,ext)?STAGE_EXT[ext]:'';}

// comments become spaces (line breaks stay)
function stripComments(s){
  return s.replace(/\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$)/g,function(c){return c.replace(/[^\n]/g,' ');});
}

// 'vert' 'frag' 'geom' 'comp' 'tesc' 'tese', or '' if unknown. extension, then a.frag.glsl, then #pragma shader_stage, then frag
function stageOf(name,text){
  var ext=asciiExtension(name),s=stageFromExtension(ext);
  if(s)return s;
  if(ext!=='.glsl')return '';
  s=stageFromExtension(asciiExtension(name.slice(0,name.length-ext.length)));
  if(s)return s;
  var m=/#\s*pragma\s+shader_stage\s*\(\s*(\w+)\s*\)/.exec(stripComments(text));
  if(m&&Object.prototype.hasOwnProperty.call(PRAGMA,m[1]))return PRAGMA[m[1]];
  return 'frag';
}
function isPreviewable(name,text){
  var ext=asciiExtension(name);
  if(ext!=='.frag'&&ext!=='.glsl')return false;
  return stageOf(name,text)==='frag';
}

function trimLine(s){
  var a=0,b=s.length;
  while(a<b&&(s[a]===' '||s[a]==='\t'||s[a]==='\r'))a++;
  while(b>a&&(s[b-1]===' '||s[b-1]==='\t'||s[b-1]==='\r'))b--;
  return s.slice(a,b);
}
// is the first line after the blank and comment-only lines a #version?
function findVersionLine(user){
  var v={begin:-1,end:0,text:'',es:300},inBlock=false,at=0;
  while(at<=user.length){
    var eol=user.indexOf('\n',at);
    if(eol<0)eol=user.length;
    var line=user.slice(at,eol),t=trimLine(line),skip=false;
    if(inBlock){skip=true;if(t.indexOf('*/')>=0)inBlock=false;}
    else if(t===''||t.startsWith('//'))skip=true;
    else if(t.startsWith('/*')){skip=true;if(t.indexOf('*/',2)<0)inBlock=true;}
    if(!skip){
      if(t.startsWith('#version')){
        v.begin=at;v.end=at+line.length;
        var body=t,c=body.indexOf('//');
        if(c>=0)body=body.slice(0,c);
        v.text=trimLine(body);
        var rest=v.text.slice(8),number=parseInt(rest.trimStart(),10),es=rest.indexOf('es')>=0;
        v.es=number===300&&es?300:(number===100?100:0);
      }
      return v;
    }
    if(eol>=user.length)break;
    at=eol+1;
  }
  return v;
}
function countLines(s){
  if(s==='')return 0;
  var n=0;
  for(var i=s.indexOf('\n');i>=0;i=s.indexOf('\n',i+1))n++;
  return s[s.length-1]==='\n'?n:n+1;
}

var PRELUDE='precision highp float;\n'+
  'precision highp int;\n'+
  'uniform vec3 iResolution;\n'+
  'uniform float iTime;\n'+
  'uniform float iTimeDelta;\n'+
  'uniform int iFrame;\n'+
  'uniform vec4 iMouse;\n'+
  'out vec4 prestoFragColor;\n';
var EPILOGUE='void main() {\n'+
  '  vec4 prestoColor = vec4(0.0, 0.0, 0.0, 1.0);\n'+
  '  mainImage(prestoColor, gl_FragCoord.xy);\n'+
  '  prestoFragColor = prestoColor;\n'+
  '}\n';

// mode 'main': the user writes void main(). 'mainImage': Shadertoy style, uniforms and the output are added.
// #line 1 keeps the user's line numbers. The user's #version line moves to the top and leaves an empty line.
function compose(user){
  var r={text:'',mode:'main',esVersion:300,version:'',userLines:countLines(user),vs:'',fs:'',problem:''};
  var code=stripComments(user);
  r.mode=/\bvoid\s+main\s*\(/.test(code)||!/\bmainImage\s*\(/.test(code)?'main':'mainImage';
  var ver=findVersionLine(user),body=user;
  if(ver.begin>=0){body=user.slice(0,ver.begin)+user.slice(ver.end);r.version=ver.text;}
  var out;
  if(r.mode==='mainImage')out='#version 300 es\n'+PRELUDE;
  else if(ver.begin>=0){r.esVersion=ver.es;out=ver.text+'\n';}
  else out='#version 300 es\nprecision highp float;\nprecision highp int;\n';
  out+='#line 1\n'+body;
  if(out[out.length-1]!=='\n')out+='\n';
  if(r.mode==='mainImage')out+=EPILOGUE;
  r.text=out;
  return r;
}

global.PrestoGlsl={stageOf:stageOf,isPreviewable:isPreviewable,compose:compose};
})(this);
