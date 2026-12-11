// Input and output signature chunks of a DXBC container: the elements a pipeline links between stages.
//
// Layouts (the table follows the 8-byte header {count, table offset}; names are offsets from the chunk start):
//   ISGN / OSGN  24 bytes: name, semantic index, system value, component type, register, mask | rw mask << 8
//   OSG5         28 bytes: stream, then the 24-byte record
//   ISG1 / OSG1  32 bytes: stream, the 24-byte record, minimum precision
// The rw mask byte lists the components an input reads, and the components an output never writes.
#include <algorithm>
#include <cctype>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "dxp/sm5/ShaderProgram.hpp"

namespace dxp::sm5 {
namespace {

constexpr uint32_t FourCC(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24);
}

constexpr uint32_t kIsgn = FourCC('I', 'S', 'G', 'N');
constexpr uint32_t kIsg1 = FourCC('I', 'S', 'G', '1');
constexpr uint32_t kOsgn = FourCC('O', 'S', 'G', 'N');
constexpr uint32_t kOsg1 = FourCC('O', 'S', 'G', '1');
constexpr uint32_t kOsg5 = FourCC('O', 'S', 'G', '5');
constexpr uint32_t kStat = FourCC('S', 'T', 'A', 'T');

struct Layout {
  uint32_t stride = 0;  ///< Record size.
  uint32_t prefix = 0;  ///< Bytes before the name field (the stream index).
};

std::optional<Layout> SignatureLayout(uint32_t four_cc, bool input) {
  if (four_cc == (input ? kIsgn : kOsgn)) return Layout{24, 0};
  if (four_cc == (input ? kIsg1 : kOsg1)) return Layout{32, 4};
  if (!input && four_cc == kOsg5) return Layout{28, 4};
  return std::nullopt;
}

uint32_t ReadWord(const std::vector<uint8_t>& data, size_t offset) {
  uint32_t value = 0;
  std::memcpy(&value, data.data() + offset, 4);
  return value;
}

void WriteWord(std::vector<uint8_t>& data, size_t offset, uint32_t value) { std::memcpy(data.data() + offset, &value, 4); }

std::string Upper(std::string value) {
  for (auto& c : value) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return value;
}

/// D3D_REGISTER_COMPONENT_TYPE of a signature element.
uint32_t RegisterComponentType(dxp::ComponentType type) {
  switch (type) {
    case dxp::ComponentType::U32: return 1;
    case dxp::ComponentType::I32: return 2;
    case dxp::ComponentType::F32: return 3;
    default:                      return 0;
  }
}

struct Record {
  uint32_t stream = 0;
  std::string name;
  uint32_t semantic_index = 0;
  uint32_t system_value = 0;
  uint32_t component_type = 0;
  uint32_t register_index = 0;
  uint32_t masks = 0;  ///< mask | rw mask << 8 (the upper two bytes are padding)
  uint32_t min_precision = 0;
};

std::expected<std::vector<Record>, std::string> ReadRecords(const std::vector<uint8_t>& data, Layout layout) {
  if (data.size() < 8) return std::unexpected("truncated signature header");
  const uint32_t count = ReadWord(data, 0);
  const uint32_t table = ReadWord(data, 4);
  if (table < 8 || table > data.size() || count > (data.size() - table) / layout.stride) {
    return std::unexpected("invalid signature table bounds");
  }
  std::vector<Record> records(count);
  for (uint32_t i = 0; i < count; ++i) {
    const size_t at = table + size_t(i) * layout.stride;
    Record& record = records[i];
    if (layout.prefix != 0) record.stream = ReadWord(data, at);
    const size_t fields = at + layout.prefix;
    const uint32_t name = ReadWord(data, fields);
    const auto end = name < data.size() ? std::find(data.begin() + name, data.end(), uint8_t{0}) : data.end();
    if (end == data.end()) return std::unexpected("invalid signature semantic name");
    record.name.assign(data.begin() + name, end);
    record.semantic_index = ReadWord(data, fields + 4);
    record.system_value = ReadWord(data, fields + 8);
    record.component_type = ReadWord(data, fields + 12);
    record.register_index = ReadWord(data, fields + 16);
    record.masks = ReadWord(data, fields + 20);
    if (layout.stride == 32) record.min_precision = ReadWord(data, fields + 24);
  }
  return records;
}

/// Writes the records back in the chunk's own format: header, records, then their names.
std::vector<uint8_t> WriteRecords(const std::vector<Record>& records, Layout layout) {
  const size_t names_start = 8 + records.size() * layout.stride;
  std::vector<uint8_t> data(names_start, 0);
  WriteWord(data, 0, static_cast<uint32_t>(records.size()));
  WriteWord(data, 4, 8);
  for (size_t i = 0; i < records.size(); ++i) {
    const Record& record = records[i];
    const size_t at = 8 + i * layout.stride;
    if (layout.prefix != 0) WriteWord(data, at, record.stream);
    const size_t fields = at + layout.prefix;
    WriteWord(data, fields, static_cast<uint32_t>(data.size()));
    data.insert(data.end(), record.name.begin(), record.name.end());
    data.push_back(0);
    WriteWord(data, fields + 4, record.semantic_index);
    WriteWord(data, fields + 8, record.system_value);
    WriteWord(data, fields + 12, record.component_type);
    WriteWord(data, fields + 16, record.register_index);
    WriteWord(data, fields + 20, record.masks);
    if (layout.stride == 32) WriteWord(data, fields + 24, record.min_precision);
  }
  data.resize((data.size() + 3) & ~size_t{3}, 0xAB);  // the compiler pads the name table with 0xAB
  return data;
}

}  // namespace

auto ShaderProgram::ResolveSignatureSemantic(bool input, const std::string& semantic_name, uint32_t semantic_index,
                                             std::optional<dxp::ComponentType> comp_type, std::optional<uint32_t> vector_size,
                                             InterpolationMode interpolation) const -> std::expected<SignatureSemanticInfo, std::string> {
  const bool pixel = program_type == ProgramType::PixelShader;
  if (!pixel && program_type != ProgramType::VertexShader) {
    return std::unexpected("signature elements can be added to vertex and pixel shaders only");
  }
  if (semantic_name.empty() || semantic_name.find('\0') != std::string::npos) return std::unexpected("signature element needs a semantic_name");
  if (comp_type && RegisterComponentType(*comp_type) == 0) return std::unexpected("signature comp_type must be F32, U32 or I32");
  if (vector_size && (*vector_size < 1 || *vector_size > 4)) return std::unexpected("signature vector_size must be 1..4");

  const std::string name = Upper(semantic_name);
  const std::string where = std::string(pixel ? "a pixel shader " : "a vertex shader ") + (input ? "input" : "output");
  SignatureSemanticInfo info;
  info.comp_type = comp_type.value_or(dxp::ComponentType::F32);
  info.vector_size = vector_size.value_or(4);
  info.interpolation = pixel && input ? interpolation : InterpolationMode::Undefined;

  // A system value's type and width are fixed (min..max components for the distances)
  const auto fixed = [&](SignatureSemantic value, dxp::ComponentType type, uint32_t min_width, uint32_t max_width,
                         uint32_t max_index) -> std::expected<void, std::string> {
    if (comp_type && *comp_type != type) return std::unexpected(semantic_name + " has a fixed component type");
    if (vector_size && (*vector_size < min_width || *vector_size > max_width)) {
      return std::unexpected(semantic_name + " takes " + std::to_string(min_width) + (min_width == max_width ? "" : ".." + std::to_string(max_width)) + " components");
    }
    if (semantic_index > max_index) return std::unexpected(semantic_name + " semantic_index must be at most " + std::to_string(max_index));
    info.system_value = value;
    info.comp_type = type;
    info.vector_size = vector_size.value_or(max_width);
    info.named_declaration = true;
    return {};
  };
  const auto constant = [&]() -> std::expected<void, std::string> {
    if (interpolation != InterpolationMode::Linear && interpolation != InterpolationMode::Constant) {
      return std::unexpected(semantic_name + " is not interpolated: its interpolation must be constant");
    }
    info.interpolation = InterpolationMode::Constant;
    return {};
  };

  if (!name.starts_with("SV_")) {
    if (pixel && !input) return std::unexpected("pixel shader outputs are SV_Target registers; " + semantic_name + " can't be one");
    return info;
  }
  std::expected<void, std::string> result;
  if (pixel && input) {
    if (name == "SV_POSITION") {
      // The rasterizer's position is never perspective-interpolated
      result = fixed(SignatureSemantic::Position, dxp::ComponentType::F32, 4, 4, 0);
      switch (interpolation) {
        case InterpolationMode::Linear:                      info.interpolation = InterpolationMode::LinearNoperspective; break;
        case InterpolationMode::LinearCentroid:              info.interpolation = InterpolationMode::LinearNoperspectiveCentroid; break;
        case InterpolationMode::LinearSample:                info.interpolation = InterpolationMode::LinearNoperspectiveSample; break;
        case InterpolationMode::LinearNoperspective:
        case InterpolationMode::LinearNoperspectiveCentroid:
        case InterpolationMode::LinearNoperspectiveSample:   break;
        default:                                             return std::unexpected("SV_Position needs a linear interpolation");
      }
    } else if (name == "SV_CLIPDISTANCE" || name == "SV_CULLDISTANCE") {
      result = fixed(name == "SV_CLIPDISTANCE" ? SignatureSemantic::ClipDistance : SignatureSemantic::CullDistance, dxp::ComponentType::F32, 1, 4, 1);
    } else if (name == "SV_RENDERTARGETARRAYINDEX" || name == "SV_VIEWPORTARRAYINDEX") {
      result = fixed(name == "SV_RENDERTARGETARRAYINDEX" ? SignatureSemantic::RenderTargetArrayIndex : SignatureSemantic::ViewportArrayIndex, dxp::ComponentType::U32, 1, 1, 0);
      if (result) result = constant();
    } else if (name == "SV_PRIMITIVEID" || name == "SV_ISFRONTFACE" || name == "SV_SAMPLEINDEX") {
      const auto value = name == "SV_PRIMITIVEID" ? SignatureSemantic::PrimitiveId : name == "SV_ISFRONTFACE" ? SignatureSemantic::IsFrontFace
                                                                                                              : SignatureSemantic::SampleIndex;
      result = fixed(value, dxp::ComponentType::U32, 1, 1, 0);
      if (result) result = constant();
      info.system_generated = true;
    } else {
      return std::unexpected(semantic_name + " can't be added as " + where);
    }
  } else if (input) {
    if (name == "SV_VERTEXID" || name == "SV_INSTANCEID") {
      result = fixed(name == "SV_VERTEXID" ? SignatureSemantic::VertexId : SignatureSemantic::InstanceId, dxp::ComponentType::U32, 1, 1, 0);
      info.system_generated = true;
    } else {
      return std::unexpected(semantic_name + " can't be added as " + where);
    }
  } else if (pixel) {
    if (name != "SV_TARGET") {
      // SV_Depth*, SV_Coverage and SV_StencilRef are written through oDepth/oMask/oStencilRef, not o# registers
      return std::unexpected(semantic_name + " can't be added as " + where + "; only SV_Target registers can");
    }
    if (semantic_index > 7) return std::unexpected("SV_Target semantic_index must be 0..7");
    // Signatures record render targets with no system value, declared as plain dcl_output
  } else {
    if (name == "SV_POSITION") {
      result = fixed(SignatureSemantic::Position, dxp::ComponentType::F32, 4, 4, 0);
    } else if (name == "SV_CLIPDISTANCE" || name == "SV_CULLDISTANCE") {
      result = fixed(name == "SV_CLIPDISTANCE" ? SignatureSemantic::ClipDistance : SignatureSemantic::CullDistance, dxp::ComponentType::F32, 1, 4, 1);
    } else if (name == "SV_RENDERTARGETARRAYINDEX" || name == "SV_VIEWPORTARRAYINDEX") {
      // Serialize sets the SFI0 feature this needs from a vertex shader
      result = fixed(name == "SV_RENDERTARGETARRAYINDEX" ? SignatureSemantic::RenderTargetArrayIndex : SignatureSemantic::ViewportArrayIndex, dxp::ComponentType::U32, 1, 1, 0);
    } else {
      return std::unexpected(semantic_name + " can't be added as " + where);
    }
  }
  if (!result) return std::unexpected(std::move(result.error()));
  return info;
}

bool ShaderProgram::HasSignature(bool input) const {
  return std::any_of(chunks.begin(), chunks.end(), [&](const DxbcChunk& chunk) { return SignatureLayout(chunk.four_cc, input).has_value(); });
}

auto ShaderProgram::SignatureRegisters(bool input) const -> std::expected<std::vector<uint32_t>, std::string> {
  std::vector<uint32_t> registers;
  for (const auto& chunk : chunks) {
    const auto layout = SignatureLayout(chunk.four_cc, input);
    if (!layout) continue;
    auto records = ReadRecords(chunk.data, *layout);
    if (!records) return std::unexpected(std::move(records.error()));
    for (const auto& record : *records) registers.push_back(record.register_index);
  }
  std::sort(registers.begin(), registers.end());
  registers.erase(std::unique(registers.begin(), registers.end()), registers.end());
  return registers;
}

auto ShaderProgram::AppendSignatureElement(bool input, const SignatureElement& element) -> std::expected<void, std::string> {
  if (element.semantic_name.empty() || element.semantic_name.find('\0') != std::string::npos) {
    return std::unexpected("signature element needs a semantic name");
  }
  const uint32_t component_type = RegisterComponentType(element.comp_type);
  if (component_type == 0) return std::unexpected("signature element component type must be F32, U32 or I32");
  if (element.mask == 0 || element.mask > 0xF) return std::unexpected("signature element mask must name 1 to 4 components");

  // Every chunk changes or none does: work on copies
  auto updated = chunks;
  bool found = false;
  const std::string name = Upper(element.semantic_name);
  for (auto& chunk : updated) {
    const auto layout = SignatureLayout(chunk.four_cc, input);
    if (!layout) continue;
    found = true;
    auto records = ReadRecords(chunk.data, *layout);
    if (!records) return std::unexpected(std::move(records.error()));
    for (const auto& record : *records) {
      if (Upper(record.name) == name && record.semantic_index == element.semantic_index) {
        return std::unexpected("the signature already has " + element.semantic_name + std::to_string(element.semantic_index));
      }
      if (record.register_index == element.register_index) {
        return std::unexpected("signature register " + std::to_string(element.register_index) + " is already used by " + record.name + std::to_string(record.semantic_index));
      }
    }
    Record added;
    added.name = element.semantic_name;
    added.semantic_index = element.semantic_index;
    added.system_value = static_cast<uint32_t>(element.system_value);
    added.component_type = component_type;
    added.register_index = element.register_index;
    // An input reads its components; an output writes all of its components (it never writes the others)
    const uint32_t rw = input ? element.mask : (~element.mask & 0xFu);
    added.masks = element.mask | (rw << 8);
    records->push_back(std::move(added));
    std::stable_sort(records->begin(), records->end(), [](const Record& a, const Record& b) { return a.register_index < b.register_index; });
    chunk.data = WriteRecords(*records, *layout);
  }
  if (!found) {
    return std::unexpected(std::string("the shader has no ") + (input ? "input" : "output") + " signature chunk to add the element to");
  }
  // STAT counts declarations; the element's dcl_input/dcl_output is one more
  for (auto& chunk : updated) {
    if (chunk.four_cc != kStat) continue;
    if (chunk.data.size() < 16) return std::unexpected("truncated STAT chunk");
    WriteWord(chunk.data, 12, ReadWord(chunk.data, 12) + 1);
  }
  chunks = std::move(updated);
  return {};
}

}  // namespace dxp::sm5
