// Source of dxc_*.spvasm, glslang_*.spvasm and dxvk3_*.spvasm: compiled by DXC, by
// glslang, and by FXC with DXVK 3 translating the DXBC. The number is CASE.
// dxvk2_1.spvasm is a similar ps_3_0 shader, translated by DXVK 2.7.1.
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);
cbuffer C : register(b0) {
  float4 a;
  float4 b;
};

float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float4 c = t.Sample(s, uv);
#if CASE == 1  // The clamp is on a sampled value.
  return float4(saturate(c.xyz), c.w);
#elif CASE == 2  // The clamp is on a calculated value and includes alpha.
  return saturate(c * a + b);
#else  // The clamp is in a branch.
  [branch] if (a.x > 0) {
    c.xyz = saturate(c.xyz * b.xyz + t.SampleLevel(s, uv * 2, 0).xyz);
  }
  return float4(c.xyz, 1);
#endif
}
