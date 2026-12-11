// SM5 signatures: `add_resource` with `update_metadata` adds its inputs and outputs to the shader's signature chunks
// as well as to its code, so a pipeline links them. The signatures are compared with what FXC writes for the same
// shader written in HLSL, and a D3D12 pipeline (WARP, with the debug layer when it's installed) draws with a pixel
// shader that a recipe gave SV_PrimitiveID.
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "dxp/sm5/Recipe.hpp"

using Microsoft::WRL::ComPtr;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  if (!ok) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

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
)HLSL";

std::vector<uint8_t> Compile(const char* entry, const char* profile) {
  ComPtr<ID3DBlob> code;
  ComPtr<ID3DBlob> errors;
  if (FAILED(D3DCompile(kSource, std::strlen(kSource), "signature.hlsl", nullptr, nullptr, entry, profile, 0, 0, &code, &errors))) {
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

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

uint32_t Word(const std::vector<uint8_t>& bytes, size_t offset) {
  uint32_t value = 0;
  std::memcpy(&value, bytes.data() + offset, 4);
  return value;
}

void SetWord(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) { std::memcpy(bytes.data() + offset, &value, 4); }

constexpr uint32_t FourCC(const char (&name)[5]) {
  return uint32_t(uint8_t(name[0])) | (uint32_t(uint8_t(name[1])) << 8) | (uint32_t(uint8_t(name[2])) << 16) | (uint32_t(uint8_t(name[3])) << 24);
}

// A chunk's payload, or empty
std::vector<uint8_t> Chunk(const std::vector<uint8_t>& container, uint32_t four_cc) {
  const uint32_t count = Word(container, 28);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t at = Word(container, 32 + (i * 4));
    if (Word(container, at) == four_cc) return {container.begin() + at + 8, container.begin() + at + 8 + Word(container, at + 4)};
  }
  return {};
}

// Rebuild a container with one chunk changed
std::vector<uint8_t> ChangeChunk(const std::vector<uint8_t>& input, uint32_t four_cc, const std::function<void(uint32_t&, std::vector<uint8_t>&)>& change) {
  const uint32_t count = Word(input, 28);
  std::vector<uint8_t> output(input.begin(), input.begin() + 32 + (count * 4));
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t at = Word(input, 32 + (i * 4));
    uint32_t cc = Word(input, at);
    std::vector<uint8_t> data(input.begin() + at + 8, input.begin() + at + 8 + Word(input, at + 4));
    if (cc == four_cc) change(cc, data);
    SetWord(output, 32 + (i * 4), static_cast<uint32_t>(output.size()));
    const size_t start = output.size();
    output.resize(start + 8);
    SetWord(output, start, cc);
    SetWord(output, start + 4, static_cast<uint32_t>(data.size()));
    output.insert(output.end(), data.begin(), data.end());
  }
  SetWord(output, 24, static_cast<uint32_t>(output.size()));
  return output;  // the hash is stale; DXP doesn't check it and rewrites it
}

struct Element {
  std::string name;
  uint32_t index, system_value, component_type, register_index, mask, rw;
  bool operator==(const Element&) const = default;
};

std::ostream& operator<<(std::ostream& out, const Element& e) {
  return out << e.name << e.index << " sv" << e.system_value << " type" << e.component_type << " r" << e.register_index << " mask" << e.mask << " rw" << e.rw;
}

// An independent reader of the three signature layouts
std::vector<Element> Signature(const std::vector<uint8_t>& container, bool input) {
  for (const auto& [kind, stride, prefix] : {std::tuple{FourCC(input ? "ISGN" : "OSGN"), 24U, 0U}, std::tuple{FourCC(input ? "ISG1" : "OSG1"), 32U, 4U}, std::tuple{FourCC("OSG5"), 28U, 4U}}) {
    const auto data = Chunk(container, kind);
    if (data.empty()) continue;
    std::vector<Element> elements;
    for (uint32_t i = 0; i < Word(data, 0); ++i) {
      const size_t at = Word(data, 4) + (i * stride) + prefix;
      const uint32_t masks = Word(data, at + 20);
      elements.push_back({reinterpret_cast<const char*>(data.data() + Word(data, at)), Word(data, at + 4), Word(data, at + 8), Word(data, at + 12),
                          Word(data, at + 16), masks & 0xFF, (masks >> 8) & 0xFF});
    }
    return elements;
  }
  return {};
}

void CheckSignature(const std::vector<uint8_t>& patched, const std::vector<uint8_t>& reference, bool input, const std::string& what) {
  const auto got = Signature(patched, input);
  const auto want = Signature(reference, input);
  const bool same = got == want;
  Check(same, what + ": the " + (input ? "input" : "output") + " signature differs from FXC's");
  if (!same) {
    for (const auto& e : got) std::cerr << "  got  " << e << "\n";
    for (const auto& e : want) std::cerr << "  want " << e << "\n";
  }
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

#define CHECK_HR(x)                                                                                                                    \
  do {                                                                                                                                 \
    const HRESULT hr_ = (x);                                                                                                           \
    if (FAILED(hr_)) {                                                                                                                 \
      std::cerr << "FAIL: 0x" << std::hex << static_cast<unsigned>(hr_) << std::dec << " at " << #x << " (line " << __LINE__ << ")\n"; \
      return 2;                                                                                                                        \
    }                                                                                                                                  \
  } while (0)

// Draws a triangle on each pixel of a 2x1 target and reads what the pixel shader wrote. 0 ok, 1 no device.
int Draw(const std::vector<uint8_t>& vs, const std::vector<uint8_t>& ps, float (&pixels)[2][4]) {
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  ComPtr<IDXGIFactory4> factory;
  CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
  ComPtr<IDXGIAdapter> adapter;
  if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) return 1;
  ComPtr<ID3D12Device> device;
  if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return 1;
  ComPtr<ID3D12InfoQueue> messages;
  device.As(&messages);

  D3D12_ROOT_SIGNATURE_DESC root_desc{0, nullptr, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> error;
  CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
  ComPtr<ID3D12RootSignature> root;
  CHECK_HR(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
  pipeline.pRootSignature = root.Get();
  pipeline.VS = {vs.data(), vs.size()};
  pipeline.PS = {ps.data(), ps.size()};
  pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pipeline.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xF;
  pipeline.SampleMask = ~0U;
  pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  pipeline.NumRenderTargets = 1;
  pipeline.RTVFormats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
  pipeline.SampleDesc.Count = 1;
  ComPtr<ID3D12PipelineState> pso;
  const HRESULT created = device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&pso));
  if (FAILED(created)) {
    std::cerr << "FAIL: the pipeline with the patched pixel shader was rejected (0x" << std::hex << static_cast<unsigned>(created) << std::dec << ")\n";
    return 3;
  }

  D3D12_HEAP_PROPERTIES defaults{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC target_desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 2, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  D3D12_CLEAR_VALUE clear{DXGI_FORMAT_R32G32B32A32_FLOAT, {-1, -1, -1, -1}};
  ComPtr<ID3D12Resource> target;
  CHECK_HR(device->CreateCommittedResource(&defaults, D3D12_HEAP_FLAG_NONE, &target_desc, D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&target)));
  D3D12_HEAP_PROPERTIES readback_heap{D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC buffer{D3D12_RESOURCE_DIMENSION_BUFFER, 0, 256, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  ComPtr<ID3D12Resource> readback;
  CHECK_HR(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)));
  D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
  ComPtr<ID3D12DescriptorHeap> rtv_heap;
  CHECK_HR(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)));
  device->CreateRenderTargetView(target.Get(), nullptr, rtv_heap->GetCPUDescriptorHandleForHeapStart());

  ComPtr<ID3D12CommandAllocator> allocator;
  CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
  ComPtr<ID3D12GraphicsCommandList> list;
  CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)));
  const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
  list->ClearRenderTargetView(rtv, clear.Color, 0, nullptr);
  list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
  const D3D12_VIEWPORT viewport{0, 0, 2, 1, 0, 1};
  const D3D12_RECT scissor{0, 0, 2, 1};
  list->RSSetViewports(1, &viewport);
  list->RSSetScissorRects(1, &scissor);
  list->SetGraphicsRootSignature(root.Get());
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(6, 1, 0, 0);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
  list->ResourceBarrier(1, &barrier);
  D3D12_TEXTURE_COPY_LOCATION from{target.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  to.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 1, 1, 256};
  list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  CHECK_HR(list->Close());
  ComPtr<ID3D12CommandQueue> queue;
  D3D12_COMMAND_QUEUE_DESC queue_desc{};
  CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  ComPtr<ID3D12Fence> fence;
  CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
  queue->Signal(fence.Get(), 1);
  const HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  fence->SetEventOnCompletion(1, event);
  WaitForSingleObject(event, 10000);
  CloseHandle(event);
  float* mapped = nullptr;
  CHECK_HR(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
  std::memcpy(pixels, mapped, sizeof(pixels));
  readback->Unmap(0, nullptr);

  int problems = 0;
  if (messages) {
    for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
      SIZE_T length = 0;
      messages->GetMessage(i, nullptr, &length);
      std::vector<char> storage(length);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
      messages->GetMessage(i, message, &length);
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
        std::cerr << "debug layer: " << message->pDescription << "\n";
        ++problems;
      }
    }
  }
  return problems == 0 ? 0 : 5;
}

}  // namespace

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
    CheckRejected(Declare("    outputs:\n      - { handle: rt, semantic_name: SV_RenderTargetArrayIndex }\n"), vbase, "can't be added", "SV_RenderTargetArrayIndex from a vertex shader");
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

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "SM5 signature tests passed\n";
  return 0;
}
