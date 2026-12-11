// Helpers shared by the SM5 and SM6 signature tests: an independent reader of the signature chunks of a DXBC/DXIL
// container, and a D3D12 draw (WARP, with the debug layer when it's installed) that runs a vertex and pixel shader.
#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

namespace sigtest {

using Microsoft::WRL::ComPtr;

inline int failures = 0;

inline void Check(bool ok, const std::string& what) {
  if (!ok) {
    std::cerr << "FAIL: " << what << "\n";
    ++failures;
  }
}

inline bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

inline uint32_t Word(const std::vector<uint8_t>& bytes, size_t offset) {
  uint32_t value = 0;
  std::memcpy(&value, bytes.data() + offset, 4);
  return value;
}

inline void SetWord(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) { std::memcpy(bytes.data() + offset, &value, 4); }

constexpr uint32_t FourCC(const char (&name)[5]) {
  return uint32_t(uint8_t(name[0])) | (uint32_t(uint8_t(name[1])) << 8) | (uint32_t(uint8_t(name[2])) << 16) | (uint32_t(uint8_t(name[3])) << 24);
}

// A chunk's payload, or empty
inline std::vector<uint8_t> Chunk(const std::vector<uint8_t>& container, uint32_t four_cc) {
  const uint32_t count = Word(container, 28);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t at = Word(container, 32 + (i * 4));
    if (Word(container, at) == four_cc) return {container.begin() + at + 8, container.begin() + at + 8 + Word(container, at + 4)};
  }
  return {};
}

// Rebuild a container with one chunk changed
inline std::vector<uint8_t> ChangeChunk(const std::vector<uint8_t>& input, uint32_t four_cc, const std::function<void(uint32_t&, std::vector<uint8_t>&)>& change) {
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

inline std::ostream& operator<<(std::ostream& out, const Element& e) {
  return out << e.name << e.index << " sv" << e.system_value << " type" << e.component_type << " r" << e.register_index << " mask" << e.mask << " rw" << e.rw;
}

// An independent reader of the three signature layouts
inline std::vector<Element> Signature(const std::vector<uint8_t>& container, bool input) {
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

inline void CheckSignature(const std::vector<uint8_t>& patched, const std::vector<uint8_t>& reference, bool input, const std::string& what) {
  const auto got = Signature(patched, input);
  const auto want = Signature(reference, input);
  const bool same = got == want;
  Check(same, what + ": the " + (input ? "input" : "output") + " signature differs from FXC's");
  if (!same) {
    for (const auto& e : got) std::cerr << "  got  " << e << "\n";
    for (const auto& e : want) std::cerr << "  want " << e << "\n";
  }
}

#define CHECK_HR(x)                                                                                                                    \
  do {                                                                                                                                 \
    const HRESULT hr_ = (x);                                                                                                           \
    if (FAILED(hr_)) {                                                                                                                 \
      std::cerr << "FAIL: 0x" << std::hex << static_cast<unsigned>(hr_) << std::dec << " at " << #x << " (line " << __LINE__ << ")\n"; \
      return 2;                                                                                                                        \
    }                                                                                                                                  \
  } while (0)

// Draws a triangle on each pixel of a 2x1 target and reads what the pixel shader wrote. 0 ok, 1 no device.
inline int Draw(const std::vector<uint8_t>& vs, const std::vector<uint8_t>& ps, float (&pixels)[2][4]) {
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

}  // namespace sigtest
