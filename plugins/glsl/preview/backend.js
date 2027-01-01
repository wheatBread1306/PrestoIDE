// WebGL2 backend of the GLSL preview. shader_player.js calls PrestoShaderBackend once with {cv, S, U, uniforms}.
window.PrestoShaderBackend=function(env){
var cv=env.cv,S=env.S,U=env.U;
return {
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
};
