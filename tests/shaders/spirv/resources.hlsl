// Every kind of resource and input that a pattern can match. Source of
// resources_1.spvasm (DXC, -spirv -T ps_6_0), resources_4.spvasm (the same with
// -fspv-target-env=vulkan1.3) and resources_2.spvasm (glslang, -V -D).
// The source of resources_3.spvasm is resources.frag.
struct Item {
  float4 color;
  float2 scale;
  uint flags;
  uint pad;
};
Texture1D<float4> line_texture : register(t0, space1);
Texture2D<float4> color_texture : register(t1, space1);
Texture2DArray<float4> layers : register(t2, space1);
Texture2DMS<float4> samples : register(t3, space1);
Texture3D<float4> volume : register(t4, space1);
TextureCube<float4> sky : register(t5, space1);
TextureCubeArray<float4> skies : register(t6, space1);
Texture2D<uint4> ids : register(t7, space1);
Buffer<float4> typed : register(t8, space1);
ByteAddressBuffer raw : register(t9, space1);
StructuredBuffer<Item> items : register(t10, space1);
RWTexture2D<float4> target : register(u11, space1);
RWBuffer<uint> counters : register(u12, space1);
RWByteAddressBuffer raw_target : register(u13, space1);
RWStructuredBuffer<Item> item_target : register(u14, space1);
SamplerState linear_clamp : register(s15, space1);
cbuffer Settings : register(b16, space1) {
  float4 tint;
  float2 unused;
  float2 gain;
};

struct Input {
  float4 position : SV_Position;
  float4 color : COLOR0;
  noperspective float2 uv : TEXCOORD0;
  centroid float2 uv2 : TEXCOORD1;
  nointerpolation uint id : TEXCOORD2;
  bool front : SV_IsFrontFace;
};

float4 main(Input input) : SV_Target0 {
  float4 sum = line_texture.Sample(linear_clamp, input.uv.x) * 2;
  sum += color_texture.Sample(linear_clamp, input.uv) * 3;
  sum += layers.Sample(linear_clamp, float3(input.uv, 1)) * 4;
  sum += samples.Load(int2(input.position.xy), 0) * 5;
  sum += volume.Sample(linear_clamp, input.color.xyz) * 6;
  sum += sky.Sample(linear_clamp, input.color.xyz) * 7;
  sum += skies.Sample(linear_clamp, input.color) * 8;
  sum += float4(ids.Load(int3(input.position.xy, 0))) * 9;
  sum += typed.Load(input.id) * 10;
  sum += asfloat(raw.Load4(16)) * 11;
  sum += items[2].color * 12;
  sum += target.Load(int2(input.position.xy)) * 13;
  sum += counters.Load(3) * 14.0;
  sum += asfloat(raw_target.Load(4)) * 15;
  sum += item_target[1].color * 16;
  sum += tint * 17;
  sum.xy += gain * 18;
  sum.xy += input.uv2 * 19;
  sum *= input.front ? 1.0 : 0.5;
  target[uint2(1, 2)] = sum;
  counters[1] = 5;
  raw_target.Store(8, 7);
  item_target[3].scale = sum.xy;
  return sum;
}
