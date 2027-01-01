// Tests of plugins/glsl/preview/compose.js and plugins/wgsl/preview/compose.js. Run by tests/preview_js_test.cpp in WebView2.
(function(){
'use strict';
var result={cases:0,checks:0,failed:[]},current='';
function test(name,f){
  current=name;result.cases++;
  try{f();}catch(e){result.failed.push(name+': '+String(e&&e.stack||e));}
}
function check(cond,what){result.checks++;if(!cond)result.failed.push(current+': '+what);}
function eq(a,b,what){check(a===b,what+' (got '+JSON.stringify(a)+')');}
function has(s,needle){check(s.indexOf(needle)>=0,'contains '+JSON.stringify(needle));}
function hasNot(s,needle){check(s.indexOf(needle)<0,'does not contain '+JSON.stringify(needle));}

var G=PrestoGlsl,W=PrestoWgsl;

test('GLSL stage: from the extension',function(){
  eq(G.stageOf('a.vert',''),'vert','vert');
  eq(G.stageOf('A.FRAG',''),'frag','frag');
  eq(G.stageOf('a.geom',''),'geom','geom');
  eq(G.stageOf('a.comp',''),'comp','comp');
  eq(G.stageOf('a.tesc',''),'tesc','tesc');
  eq(G.stageOf('a.tese',''),'tese','tese');
  eq(G.stageOf('a.txt',''),'','txt');
  eq(G.stageOf('a',''),'','no extension');
});
test('GLSL stage: .glsl uses the double extension, the pragma, then the default',function(){
  eq(G.stageOf('a.vert.glsl',''),'vert','vert.glsl');
  eq(G.stageOf('a.comp.glsl','#pragma shader_stage(fragment)'),'comp','name wins');
  eq(G.stageOf('a.glsl','#version 450\n#pragma shader_stage(vertex)\nvoid main(){}'),'vert','pragma vertex');
  eq(G.stageOf('a.glsl','#pragma shader_stage( compute )'),'comp','compute');
  eq(G.stageOf('a.glsl','#pragma shader_stage(geometry)'),'geom','geometry');
  eq(G.stageOf('a.glsl','#pragma shader_stage(tesscontrol)'),'tesc','tesc');
  eq(G.stageOf('a.glsl','#pragma shader_stage(tesseval)'),'tese','tese');
  eq(G.stageOf('a.glsl','// #pragma shader_stage(vertex)\n'),'frag','comment');
  eq(G.stageOf('a.glsl','#pragma shader_stage(constructor)'),'frag','unknown name');
  eq(G.stageOf('a.glsl','void main(){}'),'frag','default');
});
test('GLSL: only fragment shaders can be previewed',function(){
  check(G.isPreviewable('a.frag',''),'frag');
  check(G.isPreviewable('a.glsl','void main(){}'),'glsl');
  check(G.isPreviewable('a.frag.glsl',''),'frag.glsl');
  check(!G.isPreviewable('a.vert',''),'vert');
  check(!G.isPreviewable('a.comp',''),'comp');
  check(!G.isPreviewable('a.glsl','#pragma shader_stage(vertex)'),'pragma');
  check(!G.isPreviewable('a.txt',''),'txt');
});
test('GLSL source: no #version gets 300 es and precision, lines are kept',function(){
  var s=G.compose('out vec4 c;\nvoid main() {\n  c = vec4(1.0);\n}\n');
  eq(s.mode,'main','mode');eq(s.esVersion,300,'es');eq(s.version,'','version');eq(s.userLines,4,'lines');
  check(s.text.startsWith('#version 300 es\n'),'starts');
  has(s.text,'precision highp float;');
  has(s.text,'#line 1\nout vec4 c;\nvoid main() {\n');
});
test('GLSL source: the #version of the user moves to the top and leaves an empty line',function(){
  var s=G.compose('// header\n#version 300 es\nprecision mediump float;\nout vec4 c;\nvoid main(){ c = vec4(1.0); }\n');
  eq(s.version,'#version 300 es','version');eq(s.esVersion,300,'es');
  check(s.text.startsWith('#version 300 es\n#line 1\n// header\n\nprecision mediump float;\n'),'moved: '+s.text);
  eq(s.userLines,5,'lines');
  hasNot(s.text,'precision highp');
});
test('GLSL source: #version 100, and versions WebGL2 does not take',function(){
  eq(G.compose('#version 100\nprecision mediump float;\nvoid main(){ gl_FragColor = vec4(1.0); }').esVersion,100,'100');
  var d=G.compose('#version 450\nlayout(location=0) out vec4 c;\nvoid main(){ c = vec4(1.0); }');
  eq(d.esVersion,0,'450');check(d.text.startsWith('#version 450\n'),'starts');
  eq(G.compose('#version 300 es // note\nvoid main(){}').version,'#version 300 es','comment');
  eq(G.compose('/* a\n b */\n#version 300 es\nvoid main(){}').version,'#version 300 es','block comment');
  eq(G.compose('float x;\n#version 300 es\nvoid main(){}').version,'','not first');
  eq(G.compose('\r\n#version 300 es\r\nvoid main(){}').version,'#version 300 es','CRLF');
});
test('GLSL source: Shadertoy style mainImage',function(){
  var s=G.compose('void mainImage(out vec4 fragColor, in vec2 fragCoord) {\n  fragColor = vec4(fragCoord / iResolution.xy, 0.0, 1.0);\n}');
  eq(s.mode,'mainImage','mode');eq(s.esVersion,300,'es');eq(s.userLines,3,'lines');
  check(s.text.startsWith('#version 300 es\n'),'starts');
  has(s.text,'uniform vec3 iResolution;');has(s.text,'uniform float iTime;');has(s.text,'uniform vec4 iMouse;');has(s.text,'uniform int iFrame;');
  has(s.text,'#line 1\nvoid mainImage(');
  has(s.text,'mainImage(prestoColor, gl_FragCoord.xy);');
  has(s.text,'}\nvoid main() {');
});
test('GLSL source: with a main, a mainImage in a comment is ignored',function(){
  eq(G.compose('// mainImage(\nvoid main(){}').mode,'main','comment');
  eq(G.compose('void mainImage(out vec4 c, in vec2 p){}\nvoid main(){}').mode,'main','both');
  eq(G.compose('').userLines,0,'empty');
  eq(G.compose('a\n').userLines,1,'one');
  eq(G.compose('a\nb').userLines,2,'two');
});
test('the source stays data: quotes, </script> and U+2028 are passed as they are',function(){
  var user='// a"b\'c\\d </script><script>&\u2028\u2029\r\nvoid main(){}\n';
  has(G.compose(user).text,user);
  check(W.compose(user).text.startsWith(user),'wgsl');
});
test('large and unfinished input does not hang or overflow',function(){
  var big='/*'+'x*'.repeat(500000);
  eq(G.compose(big).userLines,1,'unterminated comment');
  W.compose(big);
  var attrs='@fragment '+'@a(1) '.repeat(20000)+'fn f() {}';
  eq(W.compose(attrs).fs,'f','many attributes');
  G.compose('void '+' '.repeat(100000)+'x');
});

var fragmentOnly='@fragment\nfn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {\n    return vec4f(1.0, 0.0, 0.0, 1.0);\n}\n';

test('WGSL: @fragment only gets the uniforms and the full-screen triangle after the user code',function(){
  var s=W.compose(fragmentOnly);
  eq(s.mode,'fragment','mode');eq(s.problem,'','problem');eq(s.fs,'fs_main','fs');eq(s.vs,'presto_vs','vs');eq(s.userLines,4,'lines');
  check(s.text.startsWith(fragmentOnly),'user first');
  has(s.text,'struct PrestoUniforms {');has(s.text,'@group(0) @binding(0) var<uniform> presto: PrestoUniforms;');
  has(s.text,'@vertex\nfn presto_vs(');has(s.text,'@location(0) uv: vec2f');has(s.text,'iResolution: vec3f');
  has(s.text,'iMouse: vec4f');has(s.text,'iFrame: u32');
});
test('WGSL: without a final newline the added part starts on its own line',function(){
  var s=W.compose('@fragment fn fs_main() -> @location(0) vec4f { return vec4f(1.0); }');
  eq(s.userLines,1,'lines');
  has(s.text,'}\n\n// ---- added by the PrestoIDE preview ----\n');
  eq(W.compose('').userLines,0,'empty');
});
test('WGSL: the @vertex of the user is used as it is',function(){
  var s=W.compose('struct VsOut { @builtin(position) position: vec4f, @location(0) uv: vec2f }\n@vertex\n'+
    'fn vs_main(@builtin(vertex_index) i: u32) -> VsOut { var o: VsOut; return o; }\n@fragment\n'+
    'fn fs_main(in: VsOut) -> @location(0) vec4f { return vec4f(in.uv, 0.0, 1.0); }\n');
  eq(s.vs,'vs_main','vs');eq(s.fs,'fs_main','fs');
  hasNot(s.text,'presto_vs');
  has(s.text,'var<uniform> presto: PrestoUniforms;');
});
test('WGSL: no uniforms are added when the user declares group(0) binding(0)',function(){
  var a='struct U { iResolution: vec3f, iTime: f32 }\n@group(0) @binding(0) var<uniform> u: U;\n'+fragmentOnly;
  var b='struct U { iResolution: vec3f, iTime: f32 }\n@binding(0)\n@group( 0 ) var<uniform> u: U;\n'+fragmentOnly;
  [a,b].forEach(function(user){var s=W.compose(user);hasNot(s.text,'PrestoUniforms');has(s.text,'presto_vs');});
  has(W.compose('@group(1) @binding(0) var<uniform> u: f32;\n@group(0) @binding(1) var<uniform> v: f32;\n'+fragmentOnly).text,'PrestoUniforms');
  has(W.compose('// @group(0) @binding(0)\n'+fragmentOnly).text,'PrestoUniforms');
});
test('WGSL: function names are found past other attributes and not in comments',function(){
  eq(W.compose('// @fragment fn old() {}\n@fragment fn real() -> @location(0) vec4f { return vec4f(); }').fs,'real','line comment');
  eq(W.compose('/* outer /* @fragment fn nested() {} */ still comment @fragment fn hidden() {} */\n'+
    '@fragment\n@diagnostic(off, derivative_uniformity)\nfn main_fs() -> @location(0) vec4f { return vec4f(); }').fs,'main_fs','nested comment');
  eq(W.compose('@fragment fn first() -> @location(0) vec4f { return vec4f(); }\n@fragment fn second() -> @location(0) vec4f { return vec4f(); }').fs,'first','first');
});
test('WGSL: only @compute, or no @fragment, cannot be previewed',function(){
  var c=W.compose('@compute @workgroup_size(64)\nfn main(@builtin(global_invocation_id) id: vec3u) {}\n');
  eq(c.problem,'compute','compute');eq(c.fs,'','fs');
  eq(W.compose('fn helper(x: f32) -> f32 { return x; }\n').problem,'nofragment','helper');
  eq(W.compose('// @compute\nfn helper() {}').problem,'nofragment','comment');
  eq(W.compose('@vertex fn vs() -> @builtin(position) vec4f { return vec4f(); }').problem,'nofragment','vertex only');
  eq(W.compose('@compute @workgroup_size(1) fn c() {}\n'+fragmentOnly).problem,'','both');
});

return JSON.stringify(result);
})();
