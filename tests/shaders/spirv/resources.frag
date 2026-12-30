#version 450
// Source of resources_3.spvasm: resources that HLSL does not have, e.g. combined image
// samplers, read-only buffers with several members and input attachments.
layout(set = 0, binding = 0) uniform sampler2D color_texture;
layout(set = 0, binding = 1) uniform isampler2DArray layers;
layout(set = 0, binding = 2) uniform sampler2DShadow shadow;
layout(set = 0, binding = 3) uniform samplerBuffer typed;
layout(set = 0, binding = 4, rgba8_snorm) uniform readonly image2D stored;
layout(set = 0, binding = 5) readonly buffer Lights { uint count; vec4 lights[]; };
layout(input_attachment_index = 0, set = 0, binding = 6) uniform subpassInput previous;
layout(set = 0, binding = 7, r32ui) uniform uimage2D counters;
layout(location = 0) in Block { vec4 a; mat2x3 rows; layout(location = 3, component = 2) vec2 last; } block;
layout(location = 7, component = 1) in vec2 packed_uv;
layout(location = 8) in vec3 list[2];
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 more[2];
void main() {
  vec4 sum = texture(color_texture, packed_uv) * 2.0;
  sum += texelFetch(color_texture, ivec2(gl_FragCoord.xy), 0) * 3.0;
  sum += vec4(texture(layers, block.a.xyz)) * 4.0;
  sum += texture(shadow, block.a.xyz) * 5.0;
  sum += texelFetch(typed, 3) * 6.0;
  sum += imageLoad(stored, ivec2(1)) * 7.0;
  sum += lights[1] * 8.0;
  sum += subpassLoad(previous) * 9.0;
  sum.xyz += block.rows[1] * 10.0;
  sum.xy += block.last * 11.0;
  sum.xyz += list[1] * 12.0;
  imageAtomicAdd(counters, ivec2(2), 3u);
  color = sum;
  more[1].w = sum.x;
}
