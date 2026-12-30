#version 450
// Source of calls_1.spvasm to calls_6.spvasm (the number is CASE), compiled by glslang
// without its optimizer, which keeps the function calls and passes every argument in a
// variable. EXPECTED is the hand-written result of the rule for the case.
layout(set = 0, binding = 0) uniform sampler2D albedo;
layout(set = 0, binding = 14) uniform sampler2D light_buffer;
layout(location = 0) in vec4 color;
layout(location = 0) out vec4 result;
layout(location = 1) out vec4 other;

#if EXPECTED
#define CLAMP(x) (x)
#else
#define CLAMP(x) clamp(x, 0.0, 1.0)
#endif

float Saturate(float x) { return clamp(x, 0.0, 1.0); }

#if CASE == 1  // A clamp helper that alpha and another output also call.
void main() {
#if EXPECTED
  result = vec4(color.xyz * 1.5, Saturate(color.w));
#else
  result = vec4(Saturate(color.x * 1.5), Saturate(color.y * 1.5), Saturate(color.z * 1.5), Saturate(color.w));
#endif
  other = vec4(Saturate(color.x));
}
#elif CASE == 2  // The clamp and its operand are in a function that is also called for another output.
vec3 Tone(vec3 x) { return clamp(x * 1.5 + 0.25, 0.0, 1.0); }
void main() {
  vec3 bloom = Tone(color.zyx);
#if EXPECTED
  result = vec4(color.xyz * 1.5 + 0.25, 1.0);
#else
  result = vec4(Tone(color.xyz), 1.0);
#endif
  other = vec4(Tone(bloom * 0.5) + bloom, 1.0);
}
#elif CASE == 3  // The clamped color is an argument of the function that writes the output.
void Write(vec3 x, float alpha) { result = vec4(x, alpha); }
void main() {
  Write(CLAMP(color.xyz * 2.0), clamp(color.w, 0.0, 1.0));
  other = clamp(color * 2.0, 0.0, 1.0);
}
#elif CASE == 4  // A function with two returns, one of them with a nested call.
float Curve(float x, bool enabled) {
  if (!enabled) return x * 0.25;
#if EXPECTED
  return x * 2.0;
#else
  return Saturate(x * 2.0);
#endif
}
void main() {
  bool enabled = color.w > 0.5;
  result = vec4(Curve(color.x, enabled), Curve(color.y, true), Curve(color.z, enabled), 1.0);
  other = vec4(Saturate(color.x));
}
#elif CASE == 5  // Texture samples and powers in functions with several call sites.
vec4 Read(sampler2D image, vec2 at) { return texture(image, at * 0.5); }
float Gamma(float x) { return pow(abs(x), 2.2); }
void main() {
#if EXPECTED
  vec4 light = max(Read(light_buffer, color.xy), 0.0);
  result = Read(albedo, color.xy) * light;
#else
  result = Read(albedo, color.xy) * Read(light_buffer, color.xy);
#endif
  other = vec4(Gamma(color.x), Gamma(color.y), Saturate(Gamma(color.z)), Saturate(color.w));
}
#else  // A function writes the color to its inout parameter, which is not traced.
void Tone(inout vec3 x) { x = clamp(x * 2.0, 0.0, 1.0); }
void main() {
  vec3 x = color.xyz;
  Tone(x);
  result = vec4(x, 1.0);
  other = vec4(0.0);
}
#endif
