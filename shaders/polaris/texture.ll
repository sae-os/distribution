; s[0:7] image, s[8:11] sampler, s12 primitive mask, v[0:1] center IJ.
declare float @llvm.amdgcn.interp.p1(float, i32, i32, i32)
declare float @llvm.amdgcn.interp.p2(float, float, i32, i32, i32)
declare <4 x float> @llvm.amdgcn.image.sample.lz.2d.v4f32.f32(i32, float, float, <8 x i32>, <4 x i32>, i1, i32, i32)
declare void @llvm.amdgcn.exp.compr.v2f16(i32, i32, <2 x half>, <2 x half>, i1, i1)
define amdgpu_ps void @main(<8 x i32> inreg %image, <4 x i32> inreg %sampler, i32 inreg %mask, float %i, float %j) {
  %a = call float @llvm.amdgcn.interp.p1(float %i, i32 0, i32 0, i32 %mask)
  %x = call float @llvm.amdgcn.interp.p2(float %a, float %j, i32 0, i32 0, i32 %mask)
  %b = call float @llvm.amdgcn.interp.p1(float %i, i32 1, i32 0, i32 %mask)
  %y = call float @llvm.amdgcn.interp.p2(float %b, float %j, i32 1, i32 0, i32 %mask)
  %rgba = call <4 x float> @llvm.amdgcn.image.sample.lz.2d.v4f32.f32(i32 15, float %x, float %y, <8 x i32> %image, <4 x i32> %sampler, i1 false, i32 0, i32 0)
  %red = extractelement <4 x float> %rgba, i32 0
  %green = extractelement <4 x float> %rgba, i32 1
  %z = extractelement <4 x float> %rgba, i32 2
  %r = fptrunc float %red to half
  %g = fptrunc float %green to half
  %blue = fptrunc float %z to half
  %rg0 = insertelement <2 x half> poison, half %r, i32 0
  %rg = insertelement <2 x half> %rg0, half %g, i32 1
  %ba = insertelement <2 x half> <half poison, half 1.0>, half %blue, i32 0
  call void @llvm.amdgcn.exp.compr.v2f16(i32 0, i32 15, <2 x half> %rg, <2 x half> %ba, i1 true, i1 true)
  ret void
}
