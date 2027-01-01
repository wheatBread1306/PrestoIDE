// WebGPU backend of the WGSL preview. shader_player.js calls PrestoShaderBackend once with {cv, S, U, uniforms}.
window.PrestoShaderBackend=function(env){
var cv=env.cv,S=env.S,uniforms=env.uniforms;
return {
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
};
