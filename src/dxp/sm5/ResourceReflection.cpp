// Resource reflection (RDEF) and required features (SFI0) of an SM5 shader.
//
// RDEF header (RD11), in dwords: cbuffer count, cbuffer table, binding count, binding table, target version token,
// compile flags, creator string, magic ('RD11' for 5.0, 0x25441313 for 5.1), then the header size (60) and the record
// sizes: cbuffer 24, binding 32 (5.0) or 40 (5.1: + space, range id), variable 40, type 36, member 12. Every offset is
// from the chunk's start, so records are added by appending them and moving the header's table offsets: what was there
// stays where it was, valid.
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include "dxp/sm5/ShaderProgram.hpp"

namespace dxp::sm5 {
namespace {

constexpr uint32_t FourCC(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24);
}

constexpr uint32_t kRdef = FourCC('R', 'D', 'E', 'F');
constexpr uint32_t kSfi0 = FourCC('S', 'F', 'I', '0');
constexpr uint32_t kMagic50 = FourCC('R', 'D', '1', '1');
constexpr uint32_t kMagic51 = 0x25441313;
constexpr uint32_t kHeaderSize = 60;
constexpr uint32_t kCBufferStride = 24;
constexpr uint32_t kUserPacked = 1;  // D3D_SIF_USERPACKED: an explicit register

// SFI0 (D3D_SHADER_REQUIRES_*)
constexpr uint32_t kUavsAtEveryStage = 0x4;
constexpr uint32_t k64Uavs = 0x8;
constexpr uint32_t kViewportAndRtArrayIndexFromAnyShader = 0x2000;

uint32_t Read(std::span<const uint8_t> data, size_t offset) {
  uint32_t value = 0;
  std::memcpy(&value, data.data() + offset, 4);
  return value;
}

void Write(std::vector<uint8_t>& data, size_t offset, uint32_t value) { std::memcpy(data.data() + offset, &value, 4); }

uint32_t AppendWords(std::vector<uint8_t>& data, std::span<const uint32_t> words) {
  const auto offset = static_cast<uint32_t>(data.size());
  data.resize(data.size() + words.size() * 4);
  std::memcpy(data.data() + offset, words.data(), words.size() * 4);
  return offset;
}

uint32_t AppendString(std::vector<uint8_t>& data, const std::string& text) {
  const auto offset = static_cast<uint32_t>(data.size());
  data.insert(data.end(), text.begin(), text.end());
  data.push_back(0);
  data.resize((data.size() + 3) & ~size_t{3}, 0xAB);  // keep the records that follow dword-aligned
  return offset;
}

bool TableFits(std::span<const uint8_t> data, uint32_t offset, uint32_t count, uint32_t stride) {
  return count == 0 || (offset <= data.size() && count <= (data.size() - offset) / stride);
}

std::optional<std::string> StringAt(std::span<const uint8_t> data, uint32_t offset) {
  if (offset >= data.size()) return std::nullopt;
  const auto end = std::find(data.begin() + offset, data.end(), uint8_t{0});
  if (end == data.end()) return std::nullopt;
  return std::string(data.begin() + offset, end);
}

struct Layout {
  bool sm51 = false;
  uint32_t binding_stride = 32;
};

std::expected<Layout, std::string> ReadLayout(std::span<const uint8_t> data) {
  if (data.size() < kHeaderSize) return std::unexpected("RDEF is truncated");
  const uint32_t magic = Read(data, 28);
  if (magic != kMagic50 && magic != kMagic51) return std::unexpected("RDEF isn't in the SM5 layout");
  const Layout layout{magic == kMagic51, magic == kMagic51 ? 40U : 32U};
  if (Read(data, 32) != kHeaderSize || Read(data, 36) != kCBufferStride || Read(data, 40) != layout.binding_stride) {
    return std::unexpected("RDEF has an unknown record layout");
  }
  if (!TableFits(data, Read(data, 4), Read(data, 0), kCBufferStride) || !TableFits(data, Read(data, 12), Read(data, 8), layout.binding_stride)) {
    return std::unexpected("RDEF tables run past the chunk");
  }
  return layout;
}

uint32_t StageOf(ProgramType type) {
  switch (type) {
    case ProgramType::PixelShader:    return 0xFFFF;
    case ProgramType::VertexShader:   return 0xFFFE;
    case ProgramType::GeometryShader: return 0x4753;
    case ProgramType::HullShader:     return 0x4853;
    case ProgramType::DomainShader:   return 0x4453;
    default:                          return 0x4353;
  }
}

// The register family a binding's D3D_SHADER_INPUT_TYPE lives in
sm51::RegClass FamilyOf(uint32_t input_type) {
  switch (input_type) {
    case 0:  return sm51::RegClass::CBuffer;
    case 3:  return sm51::RegClass::Sampler;
    case 4:
    case 6:
    case 8:
    case 9:
    case 10:
    case 11: return sm51::RegClass::Uav;
    default: return sm51::RegClass::Resource;  // tbuffers, textures, structured and byte address buffers
  }
}

// HLSL's name for a cbuffer variable's type, as FXC writes it
std::string TypeName(dxp::ComponentType type, uint32_t width) {
  const char* base = type == dxp::ComponentType::F32 ? "float" : type == dxp::ComponentType::I32 ? "int"
                                                                                                 : "uint";
  if (width == 1) return type == dxp::ComponentType::U32 ? "dword" : base;
  return base + std::to_string(width);
}

struct Binding {
  std::array<uint32_t, 8> words{};  // name, type, return type, dimension, samples, bind point, bind count, flags
  uint32_t space = 0;
  uint32_t id = 0;
};

}  // namespace

bool ShaderProgram::HasResourceReflection() const { return FindChunkByFourCC(kRdef) != nullptr; }

auto ShaderProgram::CheckResourceReflection(const std::string& name) const -> std::expected<void, std::string> {
  if (name.empty() || name.find('\0') != std::string::npos) return std::unexpected("reflection needs a handle to name the resource");
  for (const auto& added : added_reflection) {
    if (added.name == name) return std::unexpected("the reflection already has a resource called " + name);
  }
  const auto* chunk = FindChunkByFourCC(kRdef);
  if (chunk == nullptr) return {};
  const auto layout = ReadLayout(chunk->data);
  if (!layout) return std::unexpected(layout.error());
  const std::span<const uint8_t> data = chunk->data;
  for (uint32_t i = 0; i < Read(data, 8); ++i) {
    const auto existing = StringAt(data, Read(data, Read(data, 12) + i * layout->binding_stride));
    if (!existing) return std::unexpected("RDEF has an invalid resource name");
    if (*existing == name) return std::unexpected("the reflection already has a resource called " + name);
  }
  return {};
}

auto ShaderProgram::BuildContainerMetadata(bool emit_sm51, const sm51::RangeIdMap& range_ids) const -> std::expected<ContainerMetadata, std::string> {
  ContainerMetadata out;

  // SFI0: the optional features the final code uses (only ever added: the compiler's own flags stay)
  uint32_t features = 0;
  for (const auto& instruction : instructions) {
    const auto opcode = instruction.opcode;
    const bool uav = opcode == Opcode::DclUnorderedAccessViewTyped || opcode == Opcode::DclUnorderedAccessViewRaw || opcode == Opcode::DclUnorderedAccessViewStructured;
    if (uav) {
      if (program_type != ProgramType::PixelShader && program_type != ProgramType::ComputeShader) features |= kUavsAtEveryStage;
      // 5.0 has 8 UAV slots unless the device offers 64; 5.1 binds them in spaces and FXC sets no flag
      if (!emit_sm51 && !instruction.operands.empty() && !instruction.operands.front().index_entries.empty() && instruction.operands.front().index_entries[0].immediate_lo.value_or(0) >= 8) {
        features |= k64Uavs;
      }
    }
    // A vertex or domain shader that picks the render target array slice or viewport (a geometry shader always can)
    if (opcode == Opcode::DclOutputSiv && (program_type == ProgramType::VertexShader || program_type == ProgramType::DomainShader) && (instruction.controls.semantic_name == SignatureSemantic::RenderTargetArrayIndex || instruction.controls.semantic_name == SignatureSemantic::ViewportArrayIndex)) {
      features |= kViewportAndRtArrayIndexFromAnyShader;
    }
  }
  if (features != 0) {
    const auto* sfi0 = FindChunkByFourCC(kSfi0);
    if (sfi0 != nullptr && sfi0->data.size() < 8) return std::unexpected("SFI0 is truncated");
    const uint32_t present = sfi0 != nullptr ? Read(sfi0->data, 0) : 0;
    if ((present | features) != present) {
      std::vector<uint8_t> data = sfi0 != nullptr ? sfi0->data : std::vector<uint8_t>(8, 0);
      Write(data, 0, present | features);
      out.sfi0 = std::move(data);
    }
  }

  // RDEF
  const auto* chunk = FindChunkByFourCC(kRdef);
  // Nothing to add and nothing to convert: the RDEF stays byte for byte
  if (added_reflection.empty() && (chunk == nullptr || !emit_sm51)) return out;
  const bool required = !added_reflection.empty();
  // A failure to carry existing reflection to 5.1 drops it, as when DXP didn't convert it at all; reflection a recipe
  // asked for can't be dropped
  const auto cannot = [&](const std::string& why) -> std::expected<ContainerMetadata, std::string> {
    if (required) return std::unexpected("resource reflection: " + why);
    out.drop_rdef = true;
    return out;
  };

  std::vector<uint8_t> data;
  Layout layout;
  if (chunk != nullptr) {
    auto read = ReadLayout(chunk->data);
    if (!read) return cannot(read.error());
    layout = *read;
    data = chunk->data;
  } else {
    // Reflection stripped from the input can't be recovered: describe the added resources only
    data.assign(kHeaderSize, 0);
    Write(data, 16, (StageOf(program_type) << 16) | 0x0500);
    Write(data, 20, 0x100);
    Write(data, 28, kMagic50);
    Write(data, 32, kHeaderSize);
    Write(data, 36, kCBufferStride);
    Write(data, 40, 32);
    Write(data, 44, 40);
    Write(data, 48, 36);
    Write(data, 52, 12);
    Write(data, 24, AppendString(data, "DirectXShaderPatcher (added resources only)"));
  }

  const bool was_sm51 = layout.sm51;
  const size_t original_count = Read(data, 8);
  std::vector<Binding> bindings(original_count);
  for (size_t i = 0; i < bindings.size(); ++i) {
    const size_t at = Read(data, 12) + i * layout.binding_stride;
    for (size_t w = 0; w < 8; ++w) bindings[i].words[w] = Read(data, at + w * 4);
    if (layout.sm51) {
      bindings[i].space = Read(data, at + 32);
      bindings[i].id = Read(data, at + 36);
    }
  }
  std::vector<uint8_t> cbuffers(data.begin() + Read(data, 4), data.begin() + Read(data, 4) + size_t(Read(data, 0)) * kCBufferStride);
  uint32_t cbuffer_count = Read(data, 0);

  for (const auto& added : added_reflection) {
    Binding binding;
    const uint32_t name = AppendString(data, added.name);
    binding.words = {name, added.input_type, added.return_type, added.dimension, added.samples, added.register_index, 1,
                     added.flags | (emit_sm51 && added.cls != sm51::RegClass::CBuffer ? 0U : kUserPacked)};
    binding.space = added.space;
    bindings.push_back(binding);
    if (added.cls != sm51::RegClass::CBuffer) continue;
    // D3D11_SHADER_VARIABLE_DESC (name, offset, size, flags = used, type, default, texture and sampler ranges)
    // and D3D11_SHADER_TYPE_DESC (class | type, rows | columns, elements | members, member table, 4 reserved, name)
    std::vector<uint32_t> variables;
    for (const auto& field : added.fields) {
      if (field.width < 1 || field.width > 4 || field.offset + field.width * 4 > added.cbuffer_size) {
        return std::unexpected("resource reflection: cbuffer field " + field.name + " doesn't fit the buffer");
      }
      const uint32_t scalar_type = field.type == dxp::ComponentType::F32 ? 3 : field.type == dxp::ComponentType::I32 ? 2
                                                                                                                     : 19;
      const uint32_t type_name = AppendString(data, TypeName(field.type, field.width));
      const std::array<uint32_t, 9> type{(scalar_type << 16) | (field.width == 1 ? 0U : 1U), (field.width << 16) | 1U, 0, 0, 0, 0, 0, 0, type_name};
      const uint32_t type_offset = AppendWords(data, type);
      const uint32_t field_name = AppendString(data, field.name);
      variables.insert(variables.end(), {field_name, field.offset, field.width * 4, 2, type_offset, 0, UINT32_MAX, 0, UINT32_MAX, 0});
    }
    const uint32_t variable_offset = variables.empty() ? 0 : AppendWords(data, variables);
    const std::array<uint32_t, 6> cbuffer{name, static_cast<uint32_t>(added.fields.size()), variable_offset, added.cbuffer_size, 0, 0};
    cbuffers.resize(cbuffers.size() + sizeof(cbuffer));
    std::memcpy(cbuffers.data() + cbuffers.size() - sizeof(cbuffer), cbuffer.data(), sizeof(cbuffer));
    ++cbuffer_count;
  }

  if (emit_sm51) {
    // Where each declaration really lives, and its range id
    std::map<std::tuple<sm51::RegClass, uint32_t, uint32_t>, uint32_t> ids;
    for (const auto& [key, id] : range_ids) {
      const auto placed = placements.find(key);
      const auto space = placed == placements.end() ? 0U : placed->second.space;
      const auto reg = placed == placements.end() ? key.second : placed->second.reg;
      ids[{key.first, space, reg}] = id;
    }
    for (auto& binding : bindings) {
      if (binding.words[6] != 1) return cannot("SM5.1 can't describe a resource array (bind count " + std::to_string(binding.words[6]) + ")");
      const auto cls = FamilyOf(binding.words[1]);
      const auto id = ids.find({cls, binding.space, binding.words[5]});
      if (id == ids.end()) {
        return cannot("no declaration for " + StringAt(data, binding.words[0]).value_or("?") + " (space " + std::to_string(binding.space) + ", register " + std::to_string(binding.words[5]) + ")");
      }
      binding.id = id->second;
      if (!layout.sm51 && cls != sm51::RegClass::CBuffer) binding.words[7] &= ~kUserPacked;  // as FXC writes 5.1
    }
    layout = {true, 40};
    Write(data, 16, (Read(data, 16) & ~0xFFU) | 0x01);  // target ps_5_1, ...
    Write(data, 28, kMagic51);
    Write(data, 40, 40);
  }

  std::vector<uint32_t> table;
  for (const auto& binding : bindings) {
    table.insert(table.end(), binding.words.begin(), binding.words.end());
    if (layout.sm51) table.insert(table.end(), {binding.space, binding.id});
  }
  // A table that keeps its size (5.1 in and out, nothing added) is rewritten in place: an unchanged shader stays
  // byte for byte the same
  const bool in_place = !table.empty() && bindings.size() == original_count && was_sm51;
  uint32_t table_offset = in_place ? Read(data, 12) : 0;
  if (in_place) {
    std::memcpy(data.data() + table_offset, table.data(), table.size() * 4);
  } else if (!table.empty()) {
    table_offset = AppendWords(data, table);
  }
  Write(data, 8, static_cast<uint32_t>(bindings.size()));
  Write(data, 12, table_offset);
  if (cbuffer_count != Read(data, 0)) {
    const auto offset = static_cast<uint32_t>(data.size());
    data.insert(data.end(), cbuffers.begin(), cbuffers.end());
    Write(data, 0, cbuffer_count);
    Write(data, 4, offset);
  }
  out.rdef = std::move(data);
  return out;
}

}  // namespace dxp::sm5
