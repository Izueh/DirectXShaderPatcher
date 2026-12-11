// Reference shaders for sm6_signature_test: what DXC writes when HLSL declares the elements a recipe adds.
// Regenerate the .cso files with build_sm6_signature_fixtures.py.
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR1; };
float4 base(PSIn i) : SV_Target0 { return float4(i.uv, 0, 1) * i.col; }
float4 prim(PSIn i, uint p : SV_PrimitiveID) : SV_Target0 { return float4(i.uv, p, 1) * i.col; }
float4 face(PSIn i, bool f : SV_IsFrontFace) : SV_Target0 { return float4(i.uv, f, 1) * i.col; }
float4 samp(PSIn i, uint s : SV_SampleIndex) : SV_Target0 { return float4(i.uv, s, 1) * i.col; }
float4 depth(PSIn i, out float d : SV_Depth) : SV_Target0 { d = i.uv.x; return float4(i.uv, 0, 1) * i.col; }
struct Targets { float4 a : SV_Target0; float4 b : SV_Target3; };
Targets targets(PSIn i) { Targets o; o.a = float4(i.uv, 0, 1) * i.col; o.b = i.col; return o; }
// A triangle per pixel of a 2x1 target from SV_VertexID, no input layout needed
PSIn fullscreen(uint v : SV_VertexID) {
  static const float2 corners[6] = { float2(-1, -1), float2(-1, 3), float2(0, -1), float2(0, -1), float2(1, 3), float2(1, -1) };
  PSIn o; o.pos = float4(corners[v], 0, 1); o.uv = 0; o.col = 1; return o;
}
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vbase(float3 p : POSITION, float2 uv : TEXCOORD0) { VSOut o; o.pos = float4(p, 1); o.uv = uv; return o; }
VSOut vids(float3 p : POSITION, float2 uv : TEXCOORD0, uint v : SV_VertexID, uint n : SV_InstanceID) { VSOut o; o.pos = float4(p, v + n); o.uv = uv; return o; }
struct VSClip { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 clip : SV_ClipDistance0; };
VSClip vclip(float3 p : POSITION, float2 uv : TEXCOORD0) { VSClip o; o.pos = float4(p, 1); o.uv = uv; o.clip = p.xy; return o; }
