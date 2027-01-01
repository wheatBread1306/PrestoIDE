// WGSL preview page (WebGPU)
PrestoShaderPlayer({
name:'webgpu',
compose:function(text){return PrestoWgsl.compose(text);},
reject:function(text,fileName,composed){return composed.problem==='compute'?'compute':composed.problem?'noFragment':'';},
texts:{
  ja:{
    notice:'WebGPU で動かすプレビューです (頂点 + フラグメントだけで、@compute は動かせません)。@fragment の関数を書くと、全画面の三角形の頂点シェーダーは補われます。@vertex も書けばそれを使います。ユニフォーム (iResolution iTime iTimeDelta iFrame iMouse) は group(0) binding(0) です。自分で宣言しなければ presto: PrestoUniforms が補われます。補った分はファイルの末尾に足されます',
    unsupported:'この WebView2 では WebGPU を使えないため、プレビューできません',
    hint:'',
    compute:'@compute のシェーダーはプレビューできません。プレビューは @vertex と @fragment だけです',
    noFragment:'@fragment の関数がありません。例: @fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f'
  },
  en:{
    notice:'This preview runs on WebGPU (vertex + fragment only; @compute cannot run). Write an @fragment function and a full-screen triangle vertex stage is added for you; if you also write an @vertex function it is used instead. The uniforms (iResolution iTime iTimeDelta iFrame iMouse) are at group(0) binding(0); if you do not declare that binding yourself, presto: PrestoUniforms is added. Added code goes at the end of the file',
    unsupported:'WebGPU is not available in this WebView2 runtime, so the preview cannot run',
    hint:'',
    compute:'@compute shaders cannot be previewed. The preview runs only @vertex and @fragment',
    noFragment:'There is no @fragment function. Example: @fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f'
  }
}
});
