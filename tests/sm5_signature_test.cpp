// SM5 signatures: `add_resource` with `update_metadata` adds its inputs and outputs to the shader's signature chunks
// as well as to its code, so a pipeline links them. The signatures are compared with what FXC writes for the same
// shader written in HLSL, and a D3D12 pipeline (WARP, with the debug layer when it's installed) draws with a pixel
// shader that a recipe gave SV_PrimitiveID.
#include <d3d12.h>
#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "dxp/sm5/Recipe.hpp"
#include "signature_test_util.hpp"

using Microsoft::WRL::ComPtr;
using namespace sigtest;

namespace {

// The shaders a recipe patches, and what FXC writes when HLSL declares the same elements
constexpr const char* kSource = R"HLSL(
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR1; };
float4 base(PSIn i) : SV_Target0 { return float4(i.uv, 0, 1) * i.col; }
float4 prim(PSIn i, uint p : SV_PrimitiveID) : SV_Target0 { return float4(i.uv, p, 1) * i.col; }
float4 face(PSIn i, bool f : SV_IsFrontFace) : SV_Target0 { return float4(i.uv, f, 1) * i.col; }
float4 nopos(float2 uv : TEXCOORD0) : SV_Target0 { return float4(uv, 0, 1); }
struct Targets { float4 a : SV_Target0; float4 b : SV_Target3; };
Targets targets(PSIn i) { Targets o; o.a = float4(i.uv, 0, 1) * i.col; o.b = i.col; return o; }
// Generates a triangle per pixel of a 2x1 target from SV_VertexID, no input layout needed
PSIn fullscreen(uint v : SV_VertexID) {
  static const float2 corners[6] = { float2(-1, -1), float2(-1, 3), float2(0, -1), float2(0, -1), float2(1, 3), float2(1, -1) };
  PSIn o; o.pos = float4(corners[v], 0, 1); o.uv = 0; o.col = 1; return o;
}
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vbase(float3 p : POSITION, float2 uv : TEXCOORD0) { VSOut o; o.pos = float4(p, 1); o.uv = uv; return o; }
VSOut vids(float3 p : POSITION, float2 uv : TEXCOORD0, uint v : SV_VertexID, uint n : SV_InstanceID) { VSOut o; o.pos = float4(p, v + n); o.uv = uv; return o; }
struct VSClip { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 clip : SV_ClipDistance0; };
VSClip vclip(float3 p : POSITION, float2 uv : TEXCOORD0) { VSClip o; o.pos = float4(p, 1); o.uv = uv; o.clip = p.xy; return o; }
struct VSRt { float4 pos : SV_Position; float2 uv : TEXCOORD0; uint rt : SV_RenderTargetArrayIndex; };
VSRt vrt(float3 p : POSITION, float2 uv : TEXCOORD0) { VSRt o; o.pos = float4(p, 1); o.uv = uv; o.rt = 1; return o; }
// A game shader with resources of its own, and the resources a recipe adds, declared in HLSL
cbuffer Game : register(b0) { float4 game_tint; };
Texture2D<float4> game_texture : register(t0);
SamplerState game_sampler : register(s0);
float4 textured(PSIn i) : SV_Target0 { return game_texture.Sample(game_sampler, i.uv) * game_tint; }
#ifdef ADDED
cbuffer added_constants : register(b4) { float exposure; float3 tint; uint frame; };
Texture2D<float4> added_texture : register(ADDED_TEXTURE);
SamplerComparisonState added_sampler : register(s3);
ByteAddressBuffer added_raw : register(t8);
StructuredBuffer<float2> added_structured : register(t9);
RWTexture2D<float4> added_uav : register(u1);
float4 textured_added(PSIn i) : SV_Target0 {
  added_uav[uint2(i.pos.xy)] = 1;
  return game_texture.Sample(game_sampler, i.uv) * game_tint + added_texture.SampleCmp(added_sampler, i.uv, 0.5) * exposure +
         float4(tint, frame) + asfloat(added_raw.Load(0)) + added_structured[0].x;
}
#endif
)HLSL";

std::vector<uint8_t> Compile(const char* entry, const char* profile, const char* added_texture = nullptr) {
  ComPtr<ID3DBlob> code;
  ComPtr<ID3DBlob> errors;
  const D3D_SHADER_MACRO defines[] = {{"ADDED", "1"}, {"ADDED_TEXTURE", added_texture}, {nullptr, nullptr}};
  if (FAILED(D3DCompile(kSource, std::strlen(kSource), "signature.hlsl", added_texture != nullptr ? defines : nullptr, nullptr, entry, profile, 0, 0, &code, &errors))) {
    std::cerr << "FXC: " << (errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry) << "\n";
    std::exit(1);
  }
  const auto* bytes = static_cast<const uint8_t*>(code->GetBufferPointer());
  return {bytes, bytes + code->GetBufferSize()};
}

std::string Disassemble(const std::vector<uint8_t>& bytes) {
  ComPtr<ID3DBlob> blob;
  if (FAILED(D3DDisassemble(bytes.data(), bytes.size(), D3D_DISASM_DISABLE_DEBUG_INFO, nullptr, &blob)) || !blob) return {};
  return {static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize()};
}

uint32_t StatDeclarations(const std::vector<uint8_t>& container) { return Word(Chunk(container, FourCC("STAT")), 12); }

dxp::RecipeReport Patch(const std::string& yaml, const std::vector<uint8_t>& shader, const std::string& what) {
  auto recipe = dxp::sm5::Recipe::ParseFromText(yaml, what);
  if (!recipe) {
    std::cerr << "FAIL: " << what << ": recipe didn't parse: " << recipe.error() << "\n";
    ++failures;
    return {};
  }
  auto report = recipe->Execute(shader, {});
  if (!report || !report->modified) {
    std::cerr << "FAIL: " << what << ": " << (report ? "nothing changed" : report.error()) << "\n";
    ++failures;
    return {};
  }
  return std::move(*report);
}

// The recipe fails (at parse or at execution) and names the reason
void CheckRejected(const std::string& yaml, const std::vector<uint8_t>& shader, const std::string& reason, const std::string& what) {
  auto recipe = dxp::sm5::Recipe::ParseFromText(yaml, what);
  std::string error;
  if (!recipe) {
    error = recipe.error();
  } else if (auto report = recipe->Execute(shader, {}); !report) {
    error = report.error();
  }
  Check(!error.empty(), what + ": the recipe should fail");
  Check(error.empty() || Contains(error, reason), what + ": the error should mention '" + reason + "': " + error);
}

// A recipe that adds inputs/outputs (YAML lines under the add_resource step) and changes nothing else
std::string Declare(const std::string& declarations, bool required = true) {
  return std::string("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    update_metadata: true\n") + (required ? "" : "    required: false\n") + declarations + R"YAML(
  - kind: apply_rule
    name: touch
    rewrite_mode: before_last_return
    rule:
      emit:
        - opcode: nop
)YAML";
}

// Pixel shader: SV_PrimitiveID as the color of every pixel
constexpr const char* kPrimitiveIdRecipe = R"YAML(version: 1
steps:
  - kind: add_resource
    name: add_primitive_id
    update_metadata: true
    temps: [scratch]
    inputs:
      - { handle: primitive, semantic_name: SV_PrimitiveID }
  - kind: apply_rule
    name: color_by_primitive
    rule:
      match:
        - opcode: mul
          operands:
            - type: output
              capture: dst
            - type: temp
            - type: input
      emit:
        - opcode: utof
          operands:
            - { type: temp, handle: { name: scratch }, components: { selection_mode: mask, value: x } }
            - { type: input, handle: { name: primitive }, components: { selection_mode: select, value: x } }
        - opcode: mov
          operands:
            - capture: dst
            - { type: temp, handle: { name: scratch }, components: { selection_mode: swizzle, value: xxxx } }
)YAML";

}  // namespace

// A resource binding as the D3D reflection API reads it from RDEF
struct Bound {
  D3D_SHADER_INPUT_TYPE type;
  UINT bind_point, bind_count, flags;
  D3D_RESOURCE_RETURN_TYPE return_type;
  D3D_SRV_DIMENSION dimension;
  UINT samples, space, id;
  bool operator==(const Bound&) const = default;
};

ComPtr<ID3D12ShaderReflection> Reflect(const std::vector<uint8_t>& bytes) {
  ComPtr<ID3D12ShaderReflection> reflection;
  if (bytes.empty() || FAILED(D3DReflect(bytes.data(), bytes.size(), IID_PPV_ARGS(&reflection)))) return nullptr;
  return reflection;
}

std::optional<Bound> Binding(ID3D12ShaderReflection* reflection, const char* name) {
  D3D12_SHADER_INPUT_BIND_DESC desc{};
  if (reflection == nullptr || FAILED(reflection->GetResourceBindingDescByName(name, &desc))) return std::nullopt;
  return Bound{desc.Type, desc.BindPoint, desc.BindCount, desc.uFlags, desc.ReturnType, desc.Dimension, desc.NumSamples, desc.Space, desc.uID};
}

// Each named resource is bound in the patched shader exactly as in FXC's. SM5.1 range ids are labels the code and
// RDEF share, numbered in declaration order (DXP declares its resources ahead of the game's): instead of FXC's, each
// RDEF id must be the one the declaration of that space and register has in the code.
void CheckBindings(const std::vector<uint8_t>& patched, const std::vector<uint8_t>& reference, std::initializer_list<const char*> names, const std::string& what) {
  const auto got = Reflect(patched);
  const auto want = Reflect(reference);
  Check(got != nullptr, what + ": D3DReflect reads the patched shader");
  const std::string text = Disassemble(patched);
  const bool sm51 = Contains(text, "_5_1");
  for (const char* name : names) {
    auto a = Binding(got.Get(), name);
    auto b = Binding(want.Get(), name);
    if (sm51 && a && b) {
      const bool uav = a->type == D3D_SIT_UAV_RWTYPED || a->type == D3D_SIT_UAV_RWSTRUCTURED || a->type == D3D_SIT_UAV_RWBYTEADDRESS || a->type == D3D_SIT_UAV_APPEND_STRUCTURED || a->type == D3D_SIT_UAV_CONSUME_STRUCTURED || a->type == D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER;
      const char* prefix = a->type == D3D_SIT_CBUFFER ? "CB" : a->type == D3D_SIT_SAMPLER ? "S"
                                                           : uav                          ? "U"
                                                                                          : "T";
      const std::string range = prefix + std::to_string(a->id) + "[" + std::to_string(a->bind_point) + ":" + std::to_string(a->bind_point) + "]";
      const size_t at = text.find(range);
      const size_t line_end = at == std::string::npos ? at : text.find('\n', at);
      const bool declared = at != std::string::npos && text.substr(at, line_end - at).find("space=" + std::to_string(a->space)) != std::string::npos;
      Check(declared, what + ": " + name + "'s range id is its declaration's (" + range + ", space " + std::to_string(a->space) + ")");
      a->id = b->id = 0;
    }
    const bool same = a.has_value() && b.has_value() && *a == *b;
    Check(same, what + ": " + name + " is bound as FXC binds it");
    if (!same && a && b) {
      std::cerr << "  got  type " << a->type << " t" << a->bind_point << " x" << a->bind_count << " flags " << a->flags << " ret " << a->return_type << " dim " << a->dimension
                << " samples " << a->samples << " space " << a->space << " id " << a->id << "\n";
      std::cerr << "  want type " << b->type << " t" << b->bind_point << " x" << b->bind_count << " flags " << b->flags << " ret " << b->return_type << " dim " << b->dimension
                << " samples " << b->samples << " space " << b->space << " id " << b->id << "\n";
    }
  }
}

uint32_t Features(const std::vector<uint8_t>& container) {
  const auto data = Chunk(container, FourCC("SFI0"));
  return data.size() >= 4 ? Word(data, 0) : 0;
}

// The recipe for the resources `textured_added` declares in HLSL
std::string AddedResources(const std::string& texture) {
  return R"YAML(version: 1
upgrade_to_sm51: auto
steps:
  - kind: add_resource
    name: add
    update_metadata: true
    cbuffers:
      - handle: added_constants
        register_index: 4
        fields:
          - { name: exposure, type: F32 }
          - { name: tint, type: F32, width: 3 }
          - { name: frame, type: U32 }
    textures:
      - { handle: added_texture, )YAML"
         + texture + R"YAML(, dimension: texture2d }
    samplers:
      - { handle: added_sampler, register_index: 3, mode: comparison }
    raw_resources:
      - { handle: added_raw, register_index: 8 }
    structured_resources:
      - { handle: added_structured, register_index: 9, stride: 8 }
    uavs:
      - { handle: added_uav, register_index: 1, kind: typed, dimension: texture2d }
  - kind: apply_rule
    name: touch
    rewrite_mode: before_last_return
    rule:
      emit:
        - opcode: nop
)YAML";
}

int main() {
  const auto base = Compile("base", "ps_5_0");
  const auto vbase = Compile("vbase", "vs_5_0");

  // 1. Pixel shader + SV_PrimitiveID: the signature FXC writes, the declaration, and a pipeline that runs it
  {
    const auto report = Patch(kPrimitiveIdRecipe, base, "SV_PrimitiveID");
    const auto& patched = report.output_bytes;
    if (!patched.empty()) {
      CheckSignature(patched, Compile("prim", "ps_5_0"), true, "SV_PrimitiveID");
      CheckSignature(patched, base, false, "SV_PrimitiveID (outputs unchanged)");
      Check(Contains(Disassemble(patched), "dcl_input_ps_sgv constant v3.x, primitive_id"), "SV_PrimitiveID: declared as a constant sgv in v3.x");
      Check(StatDeclarations(patched) == StatDeclarations(base) + 1, "SV_PrimitiveID: STAT counts the declaration");
      ComPtr<ID3D11ShaderReflection> reflection;
      Check(SUCCEEDED(D3DReflect(patched.data(), patched.size(), IID_PPV_ARGS(&reflection))), "SV_PrimitiveID: D3DReflect reads the shader");
      float pixels[2][4] = {};
      const int drawn = Draw(Compile("fullscreen", "vs_5_0"), patched, pixels);
      if (drawn == 1) {
        std::cout << "No D3D12 device (WARP) here, the draw is skipped\n";
      } else {
        Check(drawn == 0, "SV_PrimitiveID: the pipeline draws cleanly (code " + std::to_string(drawn) + ")");
        Check(pixels[0][0] == 0.0F && pixels[1][0] == 1.0F, "SV_PrimitiveID: each triangle writes its primitive ID, got " + std::to_string(pixels[0][0]) + " " + std::to_string(pixels[1][0]));
      }
    }
  }

  // 2. SV_IsFrontFace, and a regular input: placed after every register the signature lists, even one the code never
  //    declares (SV_Position is in v0 of the signature only)
  {
    const auto report = Patch(Declare("    inputs:\n      - { handle: face, semantic_name: SV_IsFrontFace }\n"), base, "SV_IsFrontFace");
    if (!report.output_bytes.empty()) {
      CheckSignature(report.output_bytes, Compile("face", "ps_5_0"), true, "SV_IsFrontFace");
      Check(Contains(Disassemble(report.output_bytes), "dcl_input_ps_sgv constant v3.x, is_front_face"), "SV_IsFrontFace: declared as a constant sgv");
    }
    const auto both = Patch(Declare("    inputs:\n      - { handle: extra, semantic_name: TEXCOORD, semantic_index: 7, vector_size: 2, interpolation: linear_centroid }\n"
                                    "      - { handle: sample, semantic_name: SV_SampleIndex }\n"),
                            base, "TEXCOORD7 + SV_SampleIndex");
    const auto elements = Signature(both.output_bytes, true);
    Check(elements.size() == 5 && elements[3] == Element{"TEXCOORD", 7, 0, 3, 3, 0x3, 0x3} && elements[4] == Element{"SV_SampleIndex", 0, 10, 1, 4, 0x1, 0x1},
          "TEXCOORD7 + SV_SampleIndex: v3.xy and v4.x");
    const auto text = Disassemble(both.output_bytes);
    Check(Contains(text, "dcl_input_ps linear centroid v3.xy") && Contains(text, "dcl_input_ps_sgv constant v4.x, sampleIndex"), "TEXCOORD7 + SV_SampleIndex: declarations");
    const auto position = Patch(Declare("    inputs:\n      - { handle: position, semantic_name: SV_Position }\n"), Compile("nopos", "ps_5_0"), "SV_Position");
    Check(Contains(Disassemble(position.output_bytes), "dcl_input_ps_siv linear noperspective v1.xyzw, position"), "SV_Position: a noperspective siv in the first free register");
    const auto positions = Signature(position.output_bytes, true);
    Check(positions.size() == 2 && positions[1] == Element{"SV_Position", 0, 1, 3, 1, 0xF, 0xF}, "SV_Position: signature element");
  }

  // 3. Pixel shader output SV_Target3: its register is its index
  {
    const auto report = Patch(Declare("    outputs:\n      - { handle: second, semantic_name: SV_Target, semantic_index: 3 }\n"), base, "SV_Target3");
    if (!report.output_bytes.empty()) {
      CheckSignature(report.output_bytes, Compile("targets", "ps_5_0"), false, "SV_Target3");
      Check(Contains(Disassemble(report.output_bytes), "dcl_output o3.xyzw"), "SV_Target3: declared in o3");
    }
  }

  // 4. Vertex shader: SV_VertexID and SV_InstanceID inputs, an SV_ClipDistance0 output and a regular output
  {
    const auto ids = Patch(Declare("    inputs:\n      - { handle: vertex, semantic_name: SV_VertexID }\n      - { handle: instance, semantic_name: SV_InstanceID }\n"), vbase, "SV_VertexID + SV_InstanceID");
    if (!ids.output_bytes.empty()) {
      CheckSignature(ids.output_bytes, Compile("vids", "vs_5_0"), true, "SV_VertexID + SV_InstanceID");
      const auto text = Disassemble(ids.output_bytes);
      Check(Contains(text, "dcl_input_sgv v2.x, vertex_id") && Contains(text, "dcl_input_sgv v3.x, instance_id"), "SV_VertexID + SV_InstanceID: declarations");
    }
    const auto clip = Patch(Declare("    outputs:\n      - { handle: clip, semantic_name: SV_ClipDistance, vector_size: 2 }\n"), vbase, "SV_ClipDistance0");
    if (!clip.output_bytes.empty()) {
      CheckSignature(clip.output_bytes, Compile("vclip", "vs_5_0"), false, "SV_ClipDistance0");
      Check(Contains(Disassemble(clip.output_bytes), "dcl_output_siv o2.xy, clip_distance"), "SV_ClipDistance0: declared as an siv");
    }
    const auto regular = Patch(Declare("    outputs:\n      - { handle: extra, semantic_name: TEXCOORD, semantic_index: 5, comp_type: U32, vector_size: 3 }\n"), vbase, "TEXCOORD5 output");
    const auto outputs = Signature(regular.output_bytes, false);
    Check(outputs.size() == 3 && outputs[2] == Element{"TEXCOORD", 5, 0, 1, 2, 0x7, 0x8}, "TEXCOORD5 output: uint3 in o2, w never written");
  }

  // 5. The other signature layouts keep their format: ISG1 (32-byte records with min precision) and OSG5 (streams)
  {
    const auto convert = [](uint32_t from, const char (&to)[5], uint32_t stride, const std::vector<uint8_t>& shader) {
      return ChangeChunk(shader, from, [&](uint32_t& cc, std::vector<uint8_t>& data) {
        cc = FourCC(to);
        const uint32_t count = Word(data, 0);
        const uint32_t names = 8 + (count * stride);
        std::vector<uint8_t> converted(names, 0);
        SetWord(converted, 0, count);
        SetWord(converted, 4, 8);
        converted.insert(converted.end(), data.begin(), data.end());
        for (uint32_t i = 0; i < count; ++i) {
          std::copy_n(data.begin() + 8 + (i * 24), 24, converted.begin() + 12 + (i * stride));
          SetWord(converted, 12 + (i * stride), Word(data, 8 + (i * 24)) + names);
        }
        data = std::move(converted);
      });
    };
    const auto isg1 = convert(FourCC("ISGN"), "ISG1", 32, base);
    const auto report = Patch(kPrimitiveIdRecipe, isg1, "ISG1");
    Check(!Chunk(report.output_bytes, FourCC("ISG1")).empty() && Chunk(report.output_bytes, FourCC("ISGN")).empty(), "ISG1: stays ISG1");
    CheckSignature(report.output_bytes, Compile("prim", "ps_5_0"), true, "ISG1");
    const auto osg5 = convert(FourCC("OSGN"), "OSG5", 28, vbase);
    const auto streams = Patch(Declare("    outputs:\n      - { handle: clip, semantic_name: SV_ClipDistance, vector_size: 2 }\n"), osg5, "OSG5");
    CheckSignature(streams.output_bytes, Compile("vclip", "vs_5_0"), false, "OSG5");
  }

  // 6. What can't be added, and fields that need update_metadata
  {
    CheckRejected(Declare("    inputs:\n      - { handle: dup, semantic_name: TEXCOORD }\n"), base, "already has", "a semantic the signature has");
    CheckRejected(Declare("    inputs:\n      - { handle: taken, semantic_name: TEXCOORD, semantic_index: 4, register_index: 0 }\n"), base, "already used", "a register only the signature lists");
    CheckRejected(Declare("    outputs:\n      - { handle: depth, semantic_name: SV_Depth }\n"), base, "only SV_Target", "SV_Depth");
    CheckRejected(Declare("    outputs:\n      - { handle: color, semantic_name: COLOR }\n"), base, "SV_Target", "a pixel shader output other than SV_Target");
    CheckRejected(Declare("    outputs:\n      - { handle: t, semantic_name: SV_Target, semantic_index: 2, register_index: 4 }\n"), base, "register 2", "SV_Target2 in o4");
    CheckRejected(Declare("    inputs:\n      - { handle: vid, semantic_name: SV_VertexID }\n"), base, "can't be added", "SV_VertexID in a pixel shader");
    CheckRejected(Declare("    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID, comp_type: F32 }\n"), base, "fixed component type", "SV_PrimitiveID as F32");
    CheckRejected(Declare("    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID, interpolation: linear_centroid }\n"), base, "constant", "an interpolated SV_PrimitiveID");
    CheckRejected(Declare("    inputs:\n      - { handle: nameless }\n"), base, "semantic_name", "update_metadata without a semantic");
    CheckRejected("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID }\n", base, "update_metadata", "a semantic without update_metadata");
    const auto stripped = ChangeChunk(base, FourCC("ISGN"), [](uint32_t& cc, std::vector<uint8_t>&) { cc = FourCC("XXXX"); });
    CheckRejected(kPrimitiveIdRecipe, stripped, "no input signature", "a shader without an input signature");
    const auto corrupt = ChangeChunk(base, FourCC("ISGN"), [](uint32_t&, std::vector<uint8_t>& data) { SetWord(data, 0, 0xFFFF); });
    CheckRejected(kPrimitiveIdRecipe, corrupt, "invalid signature", "a malformed signature table");

    // required: false skips the element: neither its declaration nor a signature element is left behind
    const auto skipped = Patch(Declare("    inputs:\n      - { handle: dup, semantic_name: TEXCOORD }\n", false), base, "required: false");
    Check(Signature(skipped.output_bytes, true) == Signature(base, true), "required: false: the signature is unchanged");
    Check(!Contains(Disassemble(skipped.output_bytes), "v3"), "required: false: no declaration is left behind");
  }

  // 7. Resources: update_metadata describes each added resource in RDEF as FXC describes the same HLSL resource,
  //    and leaves the game's own as they were
  {
    const auto textured = Compile("textured", "ps_5_0");
    const auto names = {"added_constants", "added_texture", "added_sampler", "added_raw", "added_structured", "added_uav", "Game", "game_texture", "game_sampler"};
    const auto patched = Patch(AddedResources("register_index: 7"), textured, "resources (5.0)");
    CheckBindings(patched.output_bytes, Compile("textured_added", "ps_5_0", "t7"), names, "resources (5.0)");
    // The cbuffer's variables and their types
    if (const auto reflection = Reflect(patched.output_bytes)) {
      auto* constants = reflection->GetConstantBufferByName("added_constants");
      D3D12_SHADER_BUFFER_DESC buffer{};
      Check(SUCCEEDED(constants->GetDesc(&buffer)) && buffer.Variables == 3 && buffer.Size == 32, "resources (5.0): added_constants has 3 variables in 32 bytes");
      for (const auto& [name, offset, size, type_name, columns] : {std::tuple{"exposure", 0U, 4U, "float", 1U}, std::tuple{"tint", 4U, 12U, "float3", 3U}, std::tuple{"frame", 16U, 4U, "dword", 1U}}) {
        auto* variable = constants->GetVariableByName(name);
        D3D12_SHADER_VARIABLE_DESC desc{};
        D3D12_SHADER_TYPE_DESC type{};
        const bool read = SUCCEEDED(variable->GetDesc(&desc)) && SUCCEEDED(variable->GetType()->GetDesc(&type));
        Check(read && desc.StartOffset == offset && desc.Size == size && type.Columns == columns && type.Name != nullptr && std::string(type.Name) == type_name,
              std::string("resources (5.0): variable ") + name);
      }
    }
    // u1 from a pixel shader needs no feature; the declarations were all counted
    Check(Features(patched.output_bytes) == Features(textured), "resources (5.0): SFI0 unchanged");

    // 5.1: a texture in space 7 makes the output SM5.1, and RDEF moves to the 5.1 layout: every binding (the game's
    // too) with its space and range id as FXC numbers them
    const auto upgraded = Patch(AddedResources("register_index: 3, space: 7"), textured, "resources (5.1)");
    CheckBindings(upgraded.output_bytes, Compile("textured_added", "ps_5_1", "t3, space7"), names, "resources (5.1)");

    // An SM5.1 input keeps its RDEF (it used to be dropped), range ids following the declarations
    const auto input51 = Compile("textured", "ps_5_1");
    const auto kept = Patch(Declare("    inputs:\n      - { handle: face, semantic_name: SV_IsFrontFace }\n"), input51, "SM5.1 input");
    CheckBindings(kept.output_bytes, input51, {"Game", "game_texture", "game_sampler"}, "SM5.1 input");

    // A shader whose reflection was stripped gets an RDEF with the added resources only
    ComPtr<ID3DBlob> stripped;
    D3DStripShader(textured.data(), textured.size(), D3DCOMPILER_STRIP_REFLECTION_DATA, &stripped);
    const auto* stripped_bytes = static_cast<const uint8_t*>(stripped->GetBufferPointer());
    const std::vector<uint8_t> no_rdef(stripped_bytes, stripped_bytes + stripped->GetBufferSize());
    Check(Chunk(no_rdef, FourCC("RDEF")).empty(), "stripped: no RDEF to begin with");
    const auto created = Patch(AddedResources("register_index: 7"), no_rdef, "stripped");
    CheckBindings(created.output_bytes, Compile("textured_added", "ps_5_0", "t7"), {"added_constants", "added_texture", "added_uav"}, "stripped");
    Check(!Binding(Reflect(created.output_bytes).Get(), "game_texture").has_value(), "stripped: the game's resources stay undescribed");

    std::string duplicate = AddedResources("register_index: 7");
    duplicate.replace(duplicate.find("handle: added_texture"), std::string("handle: added_texture").size(), "handle: game_texture");
    CheckRejected(duplicate, textured, "already has a resource",
                  "a resource name the reflection has");
    const auto unnamed = std::string("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    update_metadata: true\n    textures:\n      - { register_index: 7, dimension: texture2d }\n");
    CheckRejected(unnamed, textured, "handle", "an unnamed resource");
  }

  // 8. SFI0: the features the added code needs, as FXC sets them
  {
    const auto uav = std::string("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    uavs:\n      - { handle: u, register_index: ");
    const auto touch = std::string("\n  - kind: apply_rule\n    name: touch\n    rewrite_mode: before_last_return\n    rule:\n      emit:\n        - opcode: nop\n");
    Check((Features(Patch(uav + "1, kind: typed, dimension: texture2d }" + touch, vbase, "UAV in a vertex shader").output_bytes) & 0x4) != 0, "a vertex shader UAV sets UAVs at every stage");
    Check((Features(Patch(uav + "9, kind: typed, dimension: texture2d }" + touch, base, "u9").output_bytes) & 0x8) != 0, "u9 sets 64 UAVs");
    const auto rt = Patch(Declare("    outputs:\n      - { handle: slice, semantic_name: SV_RenderTargetArrayIndex }\n"), vbase, "SV_RenderTargetArrayIndex from a vertex shader");
    if (!rt.output_bytes.empty()) {
      CheckSignature(rt.output_bytes, Compile("vrt", "vs_5_0"), false, "SV_RenderTargetArrayIndex");
      Check(Features(rt.output_bytes) == Features(Compile("vrt", "vs_5_0")), "SV_RenderTargetArrayIndex: SFI0 as FXC's");
      Check(Contains(Disassemble(rt.output_bytes), "dcl_output_siv o2.x, rendertarget_array_index"), "SV_RenderTargetArrayIndex: declared as an siv");
    }
  }

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "SM5 signature tests passed\n";
  return 0;
}
