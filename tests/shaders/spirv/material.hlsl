// Source of material.spvasm and, with HDR defined, of material_hdr.spvasm: the expected
// result of recipes/spirv_material_hdr.recipe.yml.
Texture2D<float4> albedo : register(t0);
Texture2D<float4> light_buffer : register(t14);
SamplerState s : register(s1);
cbuffer Material : register(b2) {
  float exposure;
  float specular_power;
};
cbuffer Settings : register(b13, space7) {
  uint display_mode : packoffset(c2.x);
};

float3 Hable(float3 x) {
  return (((x * (0.15 * x + 0.05) + 0.004) / (x * (0.15 * x + 0.5) + 0.06)) - 0.06666667) * 1.3790643;
}

float SafePower(float x, float y) {
#if HDR
  return exp2(max(log2(x) * y, -1e30));
#else
  return pow(x, y);
#endif
}

float4 main(float2 uv : TEXCOORD0, float4 specular : COLOR0) : SV_Target {
  float4 light = light_buffer.Sample(s, uv);
#if HDR
  light = max(light, 0);
#endif
  float3 color = (albedo.Sample(s, uv).xyz * light.xyz) + (SafePower(specular.x, specular_power) * specular.yzw * light.w);
  color *= exposure;
  float3 curve = Hable(color * 2);
  float3 result = saturate(curve);
#if HDR
  if (display_mode == 1) {
    float3 extension = max(((color - 0.0892318) * 0.5997505) + 0.05076224, 0);
    result = max(max(curve, 0), exp2(log2(extension) * 0.90909094));
  }
#endif
  return float4(result, 1);
}
