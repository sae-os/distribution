; gfx803: s[0:1] points to three records, v0 is the vertex ID.
declare void @llvm.amdgcn.exp.f32(i32, i32, float, float, float, float, i1, i1)
define amdgpu_vs void @main(ptr addrspace(1) inreg %base, i32 %id) {
  %p = getelementptr <8 x float>, ptr addrspace(1) %base, i32 %id
  %v = load <8 x float>, ptr addrspace(1) %p, align 16
  %x = extractelement <8 x float> %v, i32 0
  %y = extractelement <8 x float> %v, i32 1
  %r = extractelement <8 x float> %v, i32 4
  %g = extractelement <8 x float> %v, i32 5
  %b = extractelement <8 x float> %v, i32 6
  call void @llvm.amdgcn.exp.f32(i32 12, i32 15, float %x, float %y, float 0.5, float 1.0, i1 true, i1 false)
  call void @llvm.amdgcn.exp.f32(i32 32, i32 15, float %r, float %g, float %b, float 1.0, i1 false, i1 false)
  ret void
}
