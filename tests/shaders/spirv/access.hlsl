// Accesses to images, buffers and groupshared memory in a compute shader, for
// spirv_images_test and spirv_buffers_test. Source of access_1.spvasm (DXC,
// -spirv -T cs_6_0) and access_2.spvasm (DXC, -spirv -T cs_6_6
// -fspv-target-env=vulkan1.3 -fspv-use-vulkan-memory-model -D COHERENT=).
#ifndef COHERENT  // DXC emits an invalid module for a globallycoherent texture with the Vulkan memory model.
#define COHERENT globallycoherent
#endif
struct Item {
  float4 color;
  uint2 count;
  float2x2 turn;
};
Texture2D<float4> textures[4] : register(t0);
SamplerState samplers[4] : register(s4);
ByteAddressBuffer raws[4] : register(t8);
globallycoherent RWStructuredBuffer<Item> items : register(u12);
RWStructuredBuffer<Item> plain : register(u13);
RWByteAddressBuffer raw : register(u14);
COHERENT RWTexture2D<float4> target : register(u15);
RWTexture2D<uint> counters : register(u16);
groupshared float4 shared_colors[8];
groupshared uint shared_count;

[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
  const uint which = NonUniformResourceIndex(id.x & 3);
  float4 color = textures[which].SampleLevel(samplers[which], id.xy * 0.125, 0);
  color += asfloat(raws[which].Load(id.x * 4));
  shared_colors[index] = color;
  InterlockedAdd(shared_count, 1);
  GroupMemoryBarrierWithGroupSync();
  color = shared_colors[7 - index] + items[id.x].color + plain[id.x].color;
  items[id.x].count.y = shared_count;
  raw.Store(id.x * 4 + 16, asuint(color.x));
  InterlockedAdd(counters[id.xy], 1);
  target[id.xy] = color + target[id.yx];
}
