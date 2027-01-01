// GLSL preview page (WebGL2)
PrestoShaderPlayer({
name:'webgl2',
compose:function(text){return PrestoGlsl.compose(text);},
reject:function(text,fileName){return PrestoGlsl.isPreviewable(fileName,text)?'':'notFragment';},
texts:{
  ja:{
    notice:'WebGL2 (GLSL ES 3.00) で動かすプレビューです。デスクトップ GLSL (#version 450 など) とは違うため、glslang で通るシェーダーでもここでは動かないことがあります。void main() のほか、Shadertoy 形式の mainImage(out vec4, in vec2) も書けます (iResolution iTime iTimeDelta iFrame iMouse)',
    unsupported:'この環境では WebGL2 を使えないため、プレビューできません',
    hint:'WebGL2 は #version 300 es か #version 100 だけを受け付けます。#version 450 などは外すか、300 es に直してください',
    notFragment:'このファイルはフラグメントシェーダーではないため、プレビューできません'
  },
  en:{
    notice:'This preview runs on WebGL2 (GLSL ES 3.00). It differs from desktop GLSL (#version 450 and so on), so a shader that passes glslang may still fail here. You can write void main(), or a Shadertoy-style mainImage(out vec4, in vec2) (iResolution, iTime, iTimeDelta, iFrame, iMouse)',
    unsupported:'WebGL2 is not available here, so the preview cannot run',
    hint:'WebGL2 accepts only #version 300 es or #version 100. Remove #version 450 and similar, or change it to 300 es',
    notFragment:'This file is not a fragment shader, so it cannot be previewed'
  }
}
});
