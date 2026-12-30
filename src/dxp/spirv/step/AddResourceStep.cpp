#include <dxp/spirv/step/AddResourceStep.hpp>

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "dxp/spirv/step/AddResourceStep_impl.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {
namespace {

using Index = AddResourceStep::Index;

using dxp::sm6::ResourceKind;

/// @brief The OpTypeImage operands of a resource kind, and the capabilities it
/// needs.
struct Dimension {
  ResourceKind kind = ResourceKind::Invalid;
  dxp::ResourceDimension reported = dxp::ResourceDimension::Unknown;
  uint32_t dim = 0;
  uint32_t arrayed = 0;
  uint32_t multisampled = 0;
  uint32_t coordinates = 0;
  uint32_t sampled = SpvCapabilityShader;  ///< The capability a texture needs. Shader stands for none: every module has it, or one that implies it.
  uint32_t storage = SpvCapabilityShader;  ///< The same for a UAV. kNone when D3D has no such UAV.
};

constexpr Dimension kDimensions[] = {
    {.kind = ResourceKind::Texture1D, .reported = dxp::ResourceDimension::Texture1D, .dim = SpvDim1D, .coordinates = 1, .sampled = SpvCapabilitySampled1D, .storage = SpvCapabilityImage1D},
    {.kind = ResourceKind::Texture1DArray, .reported = dxp::ResourceDimension::Texture1DArray, .dim = SpvDim1D, .arrayed = 1, .coordinates = 2, .sampled = SpvCapabilitySampled1D, .storage = SpvCapabilityImage1D},
    {.kind = ResourceKind::Texture2D, .reported = dxp::ResourceDimension::Texture2D, .dim = SpvDim2D, .coordinates = 2},
    {.kind = ResourceKind::Texture2DArray, .reported = dxp::ResourceDimension::Texture2DArray, .dim = SpvDim2D, .arrayed = 1, .coordinates = 3},
    {.kind = ResourceKind::Texture2DMS, .reported = dxp::ResourceDimension::Texture2DMS, .dim = SpvDim2D, .multisampled = 1, .coordinates = 2, .storage = SpvCapabilityStorageImageMultisample},
    {.kind = ResourceKind::Texture2DMSArray, .reported = dxp::ResourceDimension::Texture2DMSArray, .dim = SpvDim2D, .arrayed = 1, .multisampled = 1, .coordinates = 3, .storage = SpvCapabilityStorageImageMultisample},
    {.kind = ResourceKind::Texture3D, .reported = dxp::ResourceDimension::Texture3D, .dim = SpvDim3D, .coordinates = 3},
    {.kind = ResourceKind::TextureCube, .reported = dxp::ResourceDimension::TextureCube, .dim = SpvDimCube, .coordinates = 3, .storage = kNone},
    {.kind = ResourceKind::TextureCubeArray, .reported = dxp::ResourceDimension::TextureCubeArray, .dim = SpvDimCube, .arrayed = 1, .coordinates = 4, .sampled = SpvCapabilitySampledCubeArray, .storage = kNone},
    {.kind = ResourceKind::TypedBuffer, .reported = dxp::ResourceDimension::Buffer, .dim = SpvDimBuffer, .coordinates = 1, .sampled = SpvCapabilitySampledBuffer, .storage = SpvCapabilityImageBuffer},
    {.kind = ResourceKind::RawBuffer, .reported = dxp::ResourceDimension::RawBuffer},
    {.kind = ResourceKind::StructuredBuffer, .reported = dxp::ResourceDimension::StructuredBuffer},
};

/// @brief Returns nullptr for a kind that is neither a texture nor a buffer with
/// elements.
const Dimension* FindDimension(ResourceKind kind) {
  const auto* found = std::ranges::find(kDimensions, kind, &Dimension::kind);
  return found != std::end(kDimensions) ? found : nullptr;
}

/// @brief Whether the kind is a storage buffer in SPIR-V. A TypedBuffer is an image.
bool IsStorageBuffer(ResourceKind kind) { return kind == ResourceKind::RawBuffer || kind == ResourceKind::StructuredBuffer; }

constexpr uint32_t kMaxStride = 2048;  // As in D3D.

struct Format {
  std::string_view name;
  uint32_t number = 0;
  dxp::ComponentType type = dxp::ComponentType::Invalid;  ///< The component type it is read and written as, Invalid for any.
  uint32_t components = 4;
  bool extended = true;  ///< Needs the capability StorageImageExtendedFormats.
};

/// @brief All formats except those of 64-bit integers, which `element_type` does
/// not allow.
constexpr Format kFormats[] = {
    {"Unknown", SpvImageFormatUnknown, dxp::ComponentType::Invalid, 4, false},
    {"Rgba32f", SpvImageFormatRgba32f, dxp::ComponentType::F32, 4, false},
    {"Rgba16f", SpvImageFormatRgba16f, dxp::ComponentType::F32, 4, false},
    {"R32f", SpvImageFormatR32f, dxp::ComponentType::F32, 1, false},
    {"Rgba8", SpvImageFormatRgba8, dxp::ComponentType::F32, 4, false},
    {"Rgba8Snorm", SpvImageFormatRgba8Snorm, dxp::ComponentType::F32, 4, false},
    {"Rg32f", SpvImageFormatRg32f, dxp::ComponentType::F32, 2},
    {"Rg16f", SpvImageFormatRg16f, dxp::ComponentType::F32, 2},
    {"R11fG11fB10f", SpvImageFormatR11fG11fB10f, dxp::ComponentType::F32, 3},
    {"R16f", SpvImageFormatR16f, dxp::ComponentType::F32, 1},
    {"Rgba16", SpvImageFormatRgba16, dxp::ComponentType::F32, 4},
    {"Rgb10A2", SpvImageFormatRgb10A2, dxp::ComponentType::F32, 4},
    {"Rg16", SpvImageFormatRg16, dxp::ComponentType::F32, 2},
    {"Rg8", SpvImageFormatRg8, dxp::ComponentType::F32, 2},
    {"R16", SpvImageFormatR16, dxp::ComponentType::F32, 1},
    {"R8", SpvImageFormatR8, dxp::ComponentType::F32, 1},
    {"Rgba16Snorm", SpvImageFormatRgba16Snorm, dxp::ComponentType::F32, 4},
    {"Rg16Snorm", SpvImageFormatRg16Snorm, dxp::ComponentType::F32, 2},
    {"Rg8Snorm", SpvImageFormatRg8Snorm, dxp::ComponentType::F32, 2},
    {"R16Snorm", SpvImageFormatR16Snorm, dxp::ComponentType::F32, 1},
    {"R8Snorm", SpvImageFormatR8Snorm, dxp::ComponentType::F32, 1},
    {"Rgba32i", SpvImageFormatRgba32i, dxp::ComponentType::I32, 4, false},
    {"Rgba16i", SpvImageFormatRgba16i, dxp::ComponentType::I32, 4, false},
    {"Rgba8i", SpvImageFormatRgba8i, dxp::ComponentType::I32, 4, false},
    {"R32i", SpvImageFormatR32i, dxp::ComponentType::I32, 1, false},
    {"Rg32i", SpvImageFormatRg32i, dxp::ComponentType::I32, 2},
    {"Rg16i", SpvImageFormatRg16i, dxp::ComponentType::I32, 2},
    {"Rg8i", SpvImageFormatRg8i, dxp::ComponentType::I32, 2},
    {"R16i", SpvImageFormatR16i, dxp::ComponentType::I32, 1},
    {"R8i", SpvImageFormatR8i, dxp::ComponentType::I32, 1},
    {"Rgba32ui", SpvImageFormatRgba32ui, dxp::ComponentType::U32, 4, false},
    {"Rgba16ui", SpvImageFormatRgba16ui, dxp::ComponentType::U32, 4, false},
    {"Rgba8ui", SpvImageFormatRgba8ui, dxp::ComponentType::U32, 4, false},
    {"R32ui", SpvImageFormatR32ui, dxp::ComponentType::U32, 1, false},
    {"Rgb10a2ui", SpvImageFormatRgb10a2ui, dxp::ComponentType::U32, 4},
    {"Rg32ui", SpvImageFormatRg32ui, dxp::ComponentType::U32, 2},
    {"Rg16ui", SpvImageFormatRg16ui, dxp::ComponentType::U32, 2},
    {"Rg8ui", SpvImageFormatRg8ui, dxp::ComponentType::U32, 2},
    {"R16ui", SpvImageFormatR16ui, dxp::ComponentType::U32, 1},
    {"R8ui", SpvImageFormatR8ui, dxp::ComponentType::U32, 1},
};

const Format* FindFormat(std::string_view name) {
  const auto* found = std::ranges::find(kFormats, name, &Format::name);
  return found != std::end(kFormats) ? found : nullptr;
}

struct BuiltIn {
  std::string_view name;
  uint32_t number = 0;
  uint32_t model = 0;  ///< The execution model it is for, kNone for any.
  dxp::ComponentType type = dxp::ComponentType::Invalid;
  uint32_t width = 0;
  uint32_t storage = SpvStorageClassInput;
  bool array = false;  ///< Declared as an array of one element (SampleMask, one bit for each of 32 samples).
};

/// @brief The built-ins that a recipe can declare. AddCapabilitiesOf() adds the
/// capabilities that some of them need.
constexpr BuiltIn kBuiltIns[] = {
    {.name = "FragCoord", .number = SpvBuiltInFragCoord, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::F32, .width = 4},
    {.name = "FrontFacing", .number = SpvBuiltInFrontFacing, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::I1, .width = 1},
    {.name = "PrimitiveId", .number = SpvBuiltInPrimitiveId, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "SampleId", .number = SpvBuiltInSampleId, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "Layer", .number = SpvBuiltInLayer, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "ViewportIndex", .number = SpvBuiltInViewportIndex, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "SampleMask", .number = SpvBuiltInSampleMask, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1, .array = true},
    {.name = "VertexIndex", .number = SpvBuiltInVertexIndex, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::I32, .width = 1},
    {.name = "InstanceIndex", .number = SpvBuiltInInstanceIndex, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::I32, .width = 1},
    {.name = "WorkgroupId", .number = SpvBuiltInWorkgroupId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "LocalInvocationId", .number = SpvBuiltInLocalInvocationId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "GlobalInvocationId", .number = SpvBuiltInGlobalInvocationId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "LocalInvocationIndex", .number = SpvBuiltInLocalInvocationIndex, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "NumWorkgroups", .number = SpvBuiltInNumWorkgroups, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "SubgroupSize", .number = SpvBuiltInSubgroupSize, .model = kNone, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "SubgroupLocalInvocationId", .number = SpvBuiltInSubgroupLocalInvocationId, .model = kNone, .type = dxp::ComponentType::U32, .width = 1},
    {.name = "Position", .number = SpvBuiltInPosition, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::F32, .width = 4, .storage = SpvStorageClassOutput},
    {.name = "Layer", .number = SpvBuiltInLayer, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::U32, .width = 1, .storage = SpvStorageClassOutput},
    {.name = "ViewportIndex", .number = SpvBuiltInViewportIndex, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::U32, .width = 1, .storage = SpvStorageClassOutput},
    {.name = "FragDepth", .number = SpvBuiltInFragDepth, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::F32, .width = 1, .storage = SpvStorageClassOutput},
    {.name = "SampleMask", .number = SpvBuiltInSampleMask, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::U32, .width = 1, .storage = SpvStorageClassOutput, .array = true},
};

const BuiltIn* FindBuiltIn(std::string_view name, uint32_t storage) {
  const auto* found = std::ranges::find_if(kBuiltIns, [&](const BuiltIn& built_in) { return built_in.name == name && built_in.storage == storage; });
  return found != std::end(kBuiltIns) ? found : nullptr;
}

/// @brief Returns the decorations of an interpolation mode, or nullopt when it has
/// no counterpart.
std::optional<std::set<uint32_t>> DecorationsOf(InterpolationMode mode) {
  switch (mode) {
    case InterpolationMode::Constant:
      return std::set<uint32_t>{SpvDecorationFlat};
    case InterpolationMode::Linear:
      return std::set<uint32_t>{};
    case InterpolationMode::LinearCentroid:
      return std::set<uint32_t>{SpvDecorationCentroid};
    case InterpolationMode::LinearNoperspective:
      return std::set<uint32_t>{SpvDecorationNoPerspective};
    case InterpolationMode::LinearNoperspectiveCentroid:
      return std::set<uint32_t>{SpvDecorationNoPerspective, SpvDecorationCentroid};
    case InterpolationMode::LinearSample:
      return std::set<uint32_t>{SpvDecorationSample};
    case InterpolationMode::LinearNoperspectiveSample:
      return std::set<uint32_t>{SpvDecorationNoPerspective, SpvDecorationSample};
    default:
      return std::nullopt;
  }
}

bool IsInteger(dxp::ComponentType type) { return type == dxp::ComponentType::I32 || type == dxp::ComponentType::U32; }

/// @brief Whether a declaration can have this component type.
bool IsElementType(dxp::ComponentType type) { return type == dxp::ComponentType::F32 || IsInteger(type); }

std::string_view NameOf(dxp::ComponentType type) {
  switch (type) {
    case dxp::ComponentType::F32:
      return "F32";
    case dxp::ComponentType::U32:
      return "U32";
    case dxp::ComponentType::I32:
      return "I32";
    case dxp::ComponentType::F16:
      return "F16";
    case dxp::ComponentType::F64:
      return "F64";
    default:
      return "another type";
  }
}

/// @brief Converts an output to an input without interpolation, so that both share
/// their validation and declaration.
AddResourceStep::InputDecl AsInput(const AddResourceStep::OutputDecl& output) {
  return {.handle = output.handle, .built_in = output.built_in, .location = output.location, .component = output.component, .comp_type = output.comp_type, .vector_size = output.vector_size, .interp_mode = std::nullopt};
}

/// @brief Visits all descriptors of the step with their class and type.
template <typename Visit>
void ForEachDescriptor(const AddResourceStep& step, const Visit& visit) {
  const auto class_of = [](const AddResourceStep::TextureDecl& texture, BindingClass image) {
    if (texture.kind == ResourceKind::RawBuffer) return BindingClass::RawResource;
    return texture.kind == ResourceKind::StructuredBuffer ? BindingClass::StructuredResource : image;
  };
  for (const auto& texture : step.textures) visit(texture, class_of(texture, BindingClass::Texture), TypeInfoOf(texture));
  for (const auto& uav : step.uavs) visit(uav, class_of(uav, BindingClass::TextureUav), TypeInfoOf(uav));
  for (const auto& cbuffer : step.cbuffers) visit(cbuffer, BindingClass::CBuffer, TypeInfoOf(cbuffer));
  for (const auto& sampler : step.samplers) visit(sampler, BindingClass::Sampler, dxp::ResourceTypeInfo{});
}

uint32_t AddScalar(ShaderProgram& program, dxp::ComponentType type) {
  switch (type) {
    case dxp::ComponentType::I1:
      return program.AddType(SpvOpTypeBool, {});
    case dxp::ComponentType::I32:
      return program.AddType(SpvOpTypeInt, {32, 1});
    case dxp::ComponentType::U32:
      return program.AddType(SpvOpTypeInt, {32, 0});
    default:
      return program.AddType(SpvOpTypeFloat, {32});
  }
}

/// @brief Resolves a set or a binding, which can name an env variable.
std::expected<uint32_t, std::string> ResolveIndex(const Index& index, const ExecutionContext& ctx) {
  if (const auto* number = std::get_if<uint32_t>(&index)) return *number;
  const std::string& name = std::get<std::string>(index);
  const auto* variable = ctx.FindVariable(name);
  if (variable == nullptr) return std::unexpected(std::format("the env variable '{}' isn't set", name));
  const double value = std::visit([](const auto& number) { return static_cast<double>(number); }, *variable);
  if (value < 0.0 || value >= std::numeric_limits<uint32_t>::max() || value != static_cast<uint32_t>(value)) {
    return std::unexpected(std::format("the env variable '{}' isn't a set or a binding", name));
  }
  return static_cast<uint32_t>(value);
}

/// @brief The properties that variables must have in common to share a set and
/// binding, so that one descriptor fits all of them.
struct DescriptorKind {
  uint32_t storage = 0;
  uint32_t type = 0;  ///< The opcode of the type.
  bool texel_buffer = false;
  bool writable = false;  ///< A storage image, or a storage buffer (Block or BufferBlock).

  bool operator==(const DescriptorKind&) const = default;
};

DescriptorKind KindOf(const ShaderProgram& program, const Instruction& variable) {
  DescriptorKind kind{.storage = variable.operands[0]};
  const Instruction* type = program.FindDescriptorType(variable);
  if (type == nullptr) return kind;
  kind.type = type->opcode;
  if (type->opcode == SpvOpTypeImage) {
    kind.texel_buffer = type->operands[1] == SpvDimBuffer;
    kind.writable = type->operands[5] == 2;
  } else if (type->opcode == SpvOpTypeStruct) {
    kind.writable = kind.storage == SpvStorageClassStorageBuffer || program.FindDecoration(type->id, SpvDecorationBufferBlock).has_value();
  }
  return kind;
}

/// @brief Whether the shader can write through the variable. An unknown type counts
/// as writable.
bool CanWrite(const ShaderProgram& program, const Instruction& variable) {
  const auto info = common::DescribeResource(program, variable);
  return !info || info->resource_class == dxp::sm6::ResourceClass::UAV;
}

/// @brief A scalar or vector input or output: a variable, or a part of one (e.g. a
/// member of gl_PerVertex).
struct InterfaceValue {
  AddedResource resource;
  std::optional<uint32_t> built_in;
  uint64_t first = 0;  ///< Its first component slot: location * 4 + component.
  uint64_t count = 0;  ///< Component slots it consumes. A 64-bit component takes two.
  std::set<uint32_t> interpolation;
};

/// @brief One execution of the step. Names and decorations are collected and added
/// at the end, because a module needs all names before the first decoration.
class Addition {
 public:
  Addition(const AddResourceStep& step, ExecutionContext& ctx) : ctx_(ctx), program_(ctx.program) {
    // Reserve the explicit bindings of the whole step first, so that a binding DXP
    // chooses does not collide with one that is declared later.
    ForEachDescriptor(step, [&](const AddResourceStep::Descriptor& descriptor, BindingClass, const dxp::ResourceTypeInfo&) {
      if (!descriptor.binding) return;
      const auto set = ResolveIndex(descriptor.set, ctx_);
      const auto binding = ResolveIndex(*descriptor.binding, ctx_);
      if (set && binding) taken_.insert({*set, *binding});
    });
    for (const Instruction& instruction : program_.Instructions()) {
      if (instruction.opcode == SpvOpFunction) break;
      if (instruction.opcode == SpvOpMemoryModel) vulkan_memory_model_ = instruction.operands[1] == SpvMemoryModelVulkan;
      if (instruction.opcode == SpvOpDecorate) buffer_block_ |= instruction.operands[1] == SpvDecorationBufferBlock;
      if (instruction.opcode == SpvOpTypePointer) storage_buffer_ |= instruction.operands[0] == SpvStorageClassStorageBuffer;
      if (instruction.opcode != SpvOpVariable) continue;
      if (instruction.operands[0] == SpvStorageClassInput || instruction.operands[0] == SpvStorageClassOutput) FindValues(instruction);
      const auto set = program_.FindDecoration(instruction.id, SpvDecorationDescriptorSet);
      const auto binding = program_.FindDecoration(instruction.id, SpvDecorationBinding);
      if (set && binding) taken_.insert({*set, *binding});
    }
  }

  std::expected<void, std::string> Add(const AddResourceStep::TextureDecl& texture) { return AddTexture(texture, nullptr); }
  std::expected<void, std::string> Add(const AddResourceStep::UavDecl& uav) { return AddTexture(uav, &uav); }

  std::expected<void, std::string> Add(const AddResourceStep::CBufferDecl& cbuffer) {
    const auto place = FindPlace(cbuffer, {.storage = SpvStorageClassUniform, .type = SpvOpTypeStruct});
    if (!place) return std::unexpected(place.error());
    std::vector<uint32_t> members;
    for (const dxp::CBufferField& field : cbuffer.layout.fields) members.push_back(program_.AddVectorType(AddScalar(program_, field.type), field.width));
    // A new type even when the module has an equal one, which may have other names
    // and decorations.
    const uint32_t type = program_.AddGlobal(SpvOpTypeStruct, 0, std::move(members));
    names_.push_back({type, cbuffer.layout.type_name});
    decorations_.push_back({type, SpvDecorationBlock});
    for (uint32_t i = 0; i < cbuffer.layout.fields.size(); ++i) {
      names_.push_back({type, cbuffer.layout.fields[i].name, i});
      decorations_.push_back({type, SpvDecorationOffset, {cbuffer.layout.fields[i].offset}, i});
    }
    AddVariable(cbuffer, *place, {.binding_class = BindingClass::CBuffer, .storage = SpvStorageClassUniform, .type = type, .layout = cbuffer.layout}, TypeInfoOf(cbuffer));
    return {};
  }

  std::expected<void, std::string> Add(const AddResourceStep::Descriptor& sampler) {
    const auto place = FindPlace(sampler, {.storage = SpvStorageClassUniformConstant, .type = SpvOpTypeSampler});
    if (!place) return std::unexpected(place.error());
    AddVariable(sampler, *place, {.binding_class = BindingClass::Sampler, .storage = SpvStorageClassUniformConstant, .type = program_.AddType(SpvOpTypeSampler, {})}, {});
    return {};
  }

  std::expected<void, std::string> Add(const AddResourceStep::InputDecl& input) { return AddValue(input, SpvStorageClassInput); }
  std::expected<void, std::string> Add(const AddResourceStep::OutputDecl& output) { return AddValue(AsInput(output), SpvStorageClassOutput); }

  std::expected<void, std::string> Finish() {
    for (const Name& name : names_) program_.AddName(name.id, name.text, name.member);
    for (Decoration& decoration : decorations_) program_.AddDecoration(decoration.id, decoration.decoration, std::move(decoration.operands), decoration.member);
    return program_.Commit();
  }

 private:
  static constexpr uint32_t kBindingLimit = 128;
  // Limits for malformed modules. Real ones stay far below them.
  static constexpr uint32_t kMaxValues = 4096;
  static constexpr size_t kMaxNesting = 16;

  struct Name {
    uint32_t id = 0;
    std::string text;
    uint32_t member = kNone;
  };

  struct Decoration {
    uint32_t id = 0;
    uint32_t decoration = 0;
    std::vector<uint32_t> operands;
    uint32_t member = kNone;
  };

  using Place = std::pair<uint32_t, uint32_t>;  ///< A set and a binding.

  /// @brief The first resource that this step adds to a set and binding.
  struct Holder {
    DescriptorKind kind;
    bool writes = false;
    std::string handle;
  };

  // ── Descriptors ───────────────────────────────────────────────────────────

  /// @brief Returns the set and binding of a descriptor, choosing a free one when it
  /// has none. Variables can share a binding when one descriptor fits all of them
  /// and all are read-only: a compiler may assume that nothing else changes what a
  /// variable reads.
  std::expected<Place, std::string> FindPlace(const AddResourceStep::Descriptor& descriptor, const DescriptorKind& kind, bool writes = false) {
    const auto set = ResolveIndex(descriptor.set, ctx_);
    if (!set) return std::unexpected(set.error());
    if (!descriptor.binding) return ChooseBinding(descriptor, *set);
    const auto binding = ResolveIndex(*descriptor.binding, ctx_);
    if (!binding) return std::unexpected(binding.error());
    const Place place(*set, *binding);
    if (ctx_.chosen_bindings.contains(place)) return std::unexpected(std::format("DXP has chosen set {} binding {} for another resource already", *set, *binding));
    // `handle` names an added resource and is empty for one of the shader.
    const auto share = [&](const DescriptorKind& other, bool other_writes, const std::string& handle) -> std::expected<void, std::string> {
      if (other != kind) return std::unexpected(std::format("set {} binding {} is another kind of resource already", *set, *binding));
      if (!writes && !other_writes) return {};
      return std::unexpected(std::format("set {} binding {} is {} already, and a resource that can be written can't be declared twice: {}", *set, *binding,
                                         handle.empty() ? "a resource of the shader" : "'" + handle + "'", handle.empty() ? "capture the shader's own resource instead" : "use that handle instead"));
    };
    for (const Instruction& instruction : program_.Instructions()) {
      if (instruction.opcode == SpvOpFunction) break;
      if (instruction.opcode != SpvOpVariable || program_.FindDecoration(instruction.id, SpvDecorationDescriptorSet) != *set || program_.FindDecoration(instruction.id, SpvDecorationBinding) != *binding) continue;
      const auto added = std::ranges::find(ctx_.resources, instruction.id, [](const auto& resource) { return resource.second.variable; });
      if (auto shared = share(KindOf(program_, instruction), CanWrite(program_, instruction), added != ctx_.resources.end() ? added->first : ""); !shared) return std::unexpected(std::move(shared.error()));
    }
    // Variables of this step are not in Instructions() before Commit().
    const auto [it, added] = places_.try_emplace(place, Holder{kind, writes, descriptor.handle});
    if (!added) {
      if (auto shared = share(it->second.kind, it->second.writes, it->second.handle); !shared) return std::unexpected(std::move(shared.error()));
    }
    return place;
  }

  /// @brief Chooses the lowest free binding, or with `reverse_bind` the highest free
  /// one below the limit. An array of descriptors takes a single binding, so its
  /// length does not matter.
  std::expected<Place, std::string> ChooseBinding(const AddResourceStep::Descriptor& descriptor, uint32_t set) {
    uint32_t binding = 0;
    if (descriptor.reverse_bind) {
      const auto limit = ResolveIndex(descriptor.binding_limit.value_or(kBindingLimit), ctx_);
      if (!limit) return std::unexpected(limit.error());
      binding = *limit;
      while (binding > 0 && taken_.contains({set, binding - 1})) --binding;
      if (binding == 0) return std::unexpected(std::format("set {} has no free binding below {}", set, *limit));
      --binding;
    } else {
      while (taken_.contains({set, binding})) ++binding;
    }
    const Place place(set, binding);
    taken_.insert(place);
    ctx_.chosen_bindings.insert(place);
    return place;
  }

  std::expected<void, std::string> AddTexture(const AddResourceStep::TextureDecl& texture, const AddResourceStep::UavDecl* uav) {
    const Dimension& dimension = *FindDimension(texture.kind);
    dxp::ResourceTypeInfo type = uav != nullptr ? TypeInfoOf(*uav) : TypeInfoOf(texture);
    AddedResource resource{.binding_class = uav != nullptr ? BindingClass::TextureUav : BindingClass::Texture,
                           .storage = SpvStorageClassUniformConstant,
                           .writable = uav != nullptr,
                           .globally_coherent = uav != nullptr && uav->globally_coherent};
    if (IsStorageBuffer(texture.kind)) return AddBuffer(texture, std::move(resource), std::move(type));

    const auto place = FindPlace(texture, {.storage = resource.storage, .type = SpvOpTypeImage, .texel_buffer = dimension.dim == SpvDimBuffer, .writable = resource.writable}, resource.writable);
    if (!place) return std::unexpected(place.error());
    uint32_t image_format = SpvImageFormatUnknown;
    if (uav != nullptr) {
      const Format& format = *FindFormat(uav->format);
      if (dimension.storage != SpvCapabilityShader) program_.AddCapability(dimension.storage);
      if (dimension.arrayed != 0 && dimension.multisampled != 0) program_.AddCapability(SpvCapabilityImageMSArray);
      if (format.extended) program_.AddCapability(SpvCapabilityStorageImageExtendedFormats);
      if (format.number == SpvImageFormatUnknown) {
        // Without these capabilities an image of an unknown format cannot be read or
        // written. Which of them later rules do is not known here.
        program_.AddCapability(SpvCapabilityStorageImageReadWithoutFormat);
        program_.AddCapability(SpvCapabilityStorageImageWriteWithoutFormat);
      }
      image_format = format.number;
    } else {
      if (dimension.sampled != SpvCapabilityShader) program_.AddCapability(dimension.sampled);
    }
    resource.scalar = AddScalar(program_, texture.element_type);
    resource.type = program_.AddType(SpvOpTypeImage, {resource.scalar, dimension.dim, 0, dimension.arrayed, dimension.multisampled, uav != nullptr ? 2U : 1U, image_format});
    AddVariable(texture, *place, std::move(resource), std::move(type));
    return {};
  }

  /// @brief Declares a raw or structured buffer. SPIR-V has two forms of storage
  /// buffers: the StorageBuffer class, which needs an extension before 1.3, and a
  /// BufferBlock in the Uniform class, which is missing after 1.3. The buffer takes
  /// the form that the module uses already, or else the one of its version.
  std::expected<void, std::string> AddBuffer(const AddResourceStep::TextureDecl& buffer, AddedResource resource, dxp::ResourceTypeInfo type) {
    const bool modern = !buffer_block_ && (storage_buffer_ || IsVersion(1, 3) || program_.HasExtension("SPV_KHR_storage_buffer_storage_class"));
    resource.storage = modern ? SpvStorageClassStorageBuffer : SpvStorageClassUniform;
    const auto place = FindPlace(buffer, {.storage = resource.storage, .type = SpvOpTypeStruct, .writable = true}, resource.writable);
    if (!place) return std::unexpected(place.error());
    const bool structured = buffer.kind == ResourceKind::StructuredBuffer;
    resource.binding_class = structured ? BindingClass::StructuredResource : BindingClass::RawResource;
    resource.scalar = AddScalar(program_, buffer.element_type);
    const uint32_t word = AddScalar(program_, dxp::ComponentType::U32);
    uint32_t element = word;
    // An element is an array of uints instead of a structure with fields, so that a
    // byte offset maps to an index.
    if (structured) {
      element = program_.AddGlobal(SpvOpTypeArray, 0, {word, program_.AddConstant(word, buffer.stride / 4)});
      decorations_.push_back({element, SpvDecorationArrayStride, {4}});
    }
    const uint32_t elements = program_.AddGlobal(SpvOpTypeRuntimeArray, 0, {element});
    decorations_.push_back({elements, SpvDecorationArrayStride, {structured ? buffer.stride : 4}});
    resource.type = program_.AddGlobal(SpvOpTypeStruct, 0, {elements});
    decorations_.push_back({resource.type, static_cast<uint32_t>(modern ? SpvDecorationBlock : SpvDecorationBufferBlock)});
    decorations_.push_back({resource.type, SpvDecorationOffset, {0}, 0});
    if (!resource.writable) decorations_.push_back({resource.type, SpvDecorationNonWritable, {}, 0});
    AddVariable(buffer, *place, std::move(resource), std::move(type));
    return {};
  }

  void AddVariable(const AddResourceStep::Descriptor& descriptor, const Place& place, AddedResource resource, dxp::ResourceTypeInfo type) {
    resource.variable = program_.AddGlobal(SpvOpVariable, program_.AddType(SpvOpTypePointer, {resource.storage, resource.type}), {resource.storage});
    names_.push_back({resource.variable, descriptor.handle});
    decorations_.push_back({resource.variable, SpvDecorationDescriptorSet, {place.first}});
    decorations_.push_back({resource.variable, SpvDecorationBinding, {place.second}});
    if (resource.globally_coherent && !vulkan_memory_model_) decorations_.push_back({resource.variable, SpvDecorationCoherent});
    // From SPIR-V 1.4 on the interface of an entry point lists all global variables
    // it uses, not only inputs and outputs.
    if (IsVersion(1, 4)) program_.AddToInterface(resource.variable);
    ctx_.resource_bindings[descriptor.handle] = {.handle = descriptor.handle,
                                                 .binding_class = resource.binding_class,
                                                 .register_index = place.second,
                                                 .space = place.first,
                                                 .type = std::move(type),
                                                 .meta = descriptor.meta};
    ctx_.resources[descriptor.handle] = std::move(resource);
  }

  // ── Inputs and outputs ────────────────────────────────────────────────────

  [[nodiscard]] const Instruction* FindInstruction(uint32_t id) const {
    const uint32_t definition = program_.FindDefinition(id);
    return definition != kNone ? &program_.Instructions()[definition] : nullptr;
  }

  /// @brief Returns the member or element `index` of a value.
  static InterfaceValue PartOf(const InterfaceValue& value, uint32_t index) {
    InterfaceValue part = value;
    part.resource.path.push_back(index);
    return part;
  }

  /// @brief Adds the interpolation decorations of a variable or of a member of its
  /// structure.
  void FindInterpolation(InterfaceValue& value, uint32_t id, uint32_t member = kNone) const {
    for (const uint32_t decoration : {SpvDecorationFlat, SpvDecorationNoPerspective, SpvDecorationCentroid, SpvDecorationSample}) {
      if (program_.FindDecoration(id, decoration, member)) value.interpolation.insert(decoration);
    }
  }

  /// @brief Collects the scalars and vectors of an input or output variable of the
  /// module.
  void FindValues(const Instruction& variable) {
    const Instruction* pointer = FindInstruction(variable.type);
    const uint32_t type = pointer != nullptr && pointer->opcode == SpvOpTypePointer ? pointer->operands[1] : 0;  // 0: a malformed module.
    InterfaceValue value;
    value.resource = {.binding_class = variable.operands[0] == SpvStorageClassInput ? BindingClass::Input : BindingClass::Output, .variable = variable.id, .storage = variable.operands[0]};
    value.resource.own = std::ranges::none_of(ctx_.resources, [&](const auto& added) { return added.second.variable == variable.id && !added.second.own; });
    FindInterpolation(value, variable.id);
    value.built_in = program_.FindDecoration(variable.id, SpvDecorationBuiltIn);
    if (value.built_in) return FindBuiltInValue(std::move(value), type);
    const Instruction* block = FindInstruction(type);
    if (block != nullptr && block->opcode == SpvOpTypeStruct) {
      bool has_built_ins = false;
      for (uint32_t i = 0; i < block->operands.size(); ++i) {
        const auto built_in = program_.FindDecoration(type, SpvDecorationBuiltIn, i);
        if (!built_in) continue;
        has_built_ins = true;
        InterfaceValue member = PartOf(value, i);
        member.built_in = built_in;
        FindBuiltInValue(std::move(member), block->operands[i]);
      }
      // Either all members of a structure are built-ins or none is.
      if (has_built_ins) return;
    }
    // Only the second color of dual source blending has a nonzero index. It shares the
    // location of the first one, and a handle for that location refers to the first.
    if (program_.FindDecoration(variable.id, SpvDecorationIndex).value_or(0) != 0) return;
    uint64_t location = program_.FindDecoration(variable.id, SpvDecorationLocation).value_or(0);
    FindLocationValues(value, type, location, program_.FindDecoration(variable.id, SpvDecorationComponent).value_or(0));
  }

  /// @brief Collects a built-in. SampleMask is an array, of which the first element is
  /// used.
  void FindBuiltInValue(InterfaceValue value, uint32_t type) {
    const Instruction* array = FindInstruction(type);
    if (array != nullptr && array->opcode == SpvOpTypeArray) {
      value.resource.path.push_back(0);
      type = array->operands[0];
    }
    value.resource.type = type;
    interface_.push_back(std::move(value));
  }

  /// @brief Collects the scalars and vectors of a type with their locations, and
  /// advances `location` past the type. See "Location and Component Assignment" in
  /// the Vulkan specification.
  void FindLocationValues(const InterfaceValue& value, uint32_t type, uint64_t& location, uint32_t component) {
    const Instruction* declaration = FindInstruction(type);
    if (declaration == nullptr || value.resource.path.size() > kMaxNesting) return;
    const auto find_all = [&](uint32_t part, uint64_t count) {
      for (uint32_t i = 0; i < count && ++values_seen_ < kMaxValues; ++i) FindLocationValues(PartOf(value, i), part, location, component);
    };
    if (declaration->opcode == SpvOpTypeStruct) {
      for (uint32_t i = 0; i < declaration->operands.size() && ++values_seen_ < kMaxValues; ++i) {
        InterfaceValue member = PartOf(value, i);
        FindInterpolation(member, type, i);
        if (const auto own = program_.FindDecoration(type, SpvDecorationLocation, i)) location = *own;
        FindLocationValues(member, declaration->operands[i], location, program_.FindDecoration(type, SpvDecorationComponent, i).value_or(0));
      }
    } else if (declaration->opcode == SpvOpTypeArray) {
      find_all(declaration->operands[0], static_cast<uint64_t>(std::max(0.0, program_.ConstantValue({declaration->operands[1]}).value_or(1.0))));
    } else if (declaration->opcode == SpvOpTypeMatrix) {
      find_all(declaration->operands[0], declaration->operands[1]);
    } else if (const auto shape = program_.ShapeOf(type)) {
      const dxp::ComponentType number = program_.ScalarType(shape->scalar);
      const bool wide = number == dxp::ComponentType::F64 || number == dxp::ComponentType::I64 || number == dxp::ComponentType::U64;
      InterfaceValue found = value;
      found.resource.type = type;
      found.first = (location * 4) + component;
      found.count = static_cast<uint64_t>(shape->count) * (wide ? 2 : 1);
      location += (component + found.count + 3) / 4;
      interface_.push_back(std::move(found));
    }
  }

  [[nodiscard]] std::span<const Instruction> Globals() const { return program_.Instructions().first(program_.FirstFunction()); }

  /// @brief Whether all entry points have this execution model. kNone stands for any
  /// model except those of ray tracing, where an invocation can continue in another
  /// subgroup.
  [[nodiscard]] bool IsStage(uint32_t model) const {
    return std::ranges::all_of(Globals(), [&](const Instruction& instruction) {
      if (instruction.opcode != SpvOpEntryPoint) return true;
      const uint32_t stage = instruction.operands[0];
      return model == kNone ? stage < SpvExecutionModelRayGenerationKHR || stage > SpvExecutionModelCallableKHR : stage == model;
    });
  }

  [[nodiscard]] bool IsVersion(uint32_t major, uint32_t minor) const { return ctx_.major_version > major || (ctx_.major_version == major && ctx_.minor_version >= minor); }

  /// @brief Whether the entry point has the execution mode. With 0, whether any entry
  /// point has it.
  [[nodiscard]] bool HasMode(uint32_t mode, uint32_t entry_point = 0) const {
    return std::ranges::any_of(Globals(), [&](const Instruction& instruction) {
      return instruction.opcode == SpvOpExecutionMode && (entry_point == 0 || instruction.operands[0] == entry_point) && instruction.operands[1] == mode;
    });
  }

  /// @brief Declares DepthReplacing, which Vulkan requires of a shader that writes
  /// FragDepth.
  void AddDepthReplacing() {
    if (std::exchange(depth_replacing_, true)) return;
    const std::span<const Instruction> globals = Globals();
    std::vector<uint32_t> entry_points;
    uint32_t after = 0;  // Execution modes come after all entry points.
    for (uint32_t i = 0; i < globals.size(); ++i) {
      const uint32_t opcode = globals[i].opcode;
      if (opcode == SpvOpEntryPoint) entry_points.push_back(globals[i].operands[1]);
      if (opcode == SpvOpEntryPoint || opcode == SpvOpExecutionMode || opcode == SpvOpExecutionModeId) after = i + 1;
    }
    for (const uint32_t entry_point : entry_points) {
      if (!HasMode(SpvExecutionModeDepthReplacing, entry_point)) program_.Insert(after, SpvOpExecutionMode, 0, {entry_point, SpvExecutionModeDepthReplacing});
    }
  }

  /// @brief Declares what a built-in needs, unless the module has another capability
  /// that allows it.
  void AddCapabilitiesOf(const BuiltIn& built_in) {
    const bool layer = built_in.number == SpvBuiltInLayer;
    switch (built_in.number) {
      case SpvBuiltInSampleId:
        program_.AddCapability(SpvCapabilitySampleRateShading);
        break;
      case SpvBuiltInSubgroupSize:
      case SpvBuiltInSubgroupLocalInvocationId:
        if (!program_.HasCapability(SpvCapabilitySubgroupBallotKHR)) program_.AddCapability(SpvCapabilityGroupNonUniform);
        break;
      case SpvBuiltInPrimitiveId:
        if (!program_.HasCapability(SpvCapabilityTessellation) && !program_.HasCapability(SpvCapabilityMeshShadingEXT)) program_.AddCapability(SpvCapabilityGeometry);
        break;
      case SpvBuiltInLayer:
      case SpvBuiltInViewportIndex:
        // Geometry and MultiViewport allow them as inputs of a pixel shader. As outputs
        // of a vertex shader they need capabilities of their own, which are core since
        // SPIR-V 1.5.
        if (built_in.model == SpvExecutionModelFragment) {
          program_.AddCapability(layer ? SpvCapabilityGeometry : SpvCapabilityMultiViewport);
        } else if (program_.HasCapability(SpvCapabilityShaderViewportIndexLayerEXT)) {
          break;
        } else if (IsVersion(1, 5)) {
          program_.AddCapability(layer ? SpvCapabilityShaderLayer : SpvCapabilityShaderViewportIndex);
        } else {
          program_.AddCapability(SpvCapabilityShaderViewportIndexLayerEXT);
          program_.AddExtension("SPV_EXT_shader_viewport_index_layer");
        }
        break;
      default:
        break;
    }
  }

  /// @brief Publishes an input or output under its handle. `location` is 0 for a
  /// built-in.
  void Register(const std::string& handle, const InterfaceValue& value, uint32_t location) {
    const AddedResource& resource = value.resource;
    const Shape shape = *program_.ShapeOf(resource.type);
    program_.AddToInterface(resource.variable);
    ctx_.resources[handle] = resource;
    ctx_.resource_bindings[handle] = {.handle = handle, .binding_class = resource.binding_class, .register_index = location, .type = {.element_type = program_.ScalarType(shape.scalar), .vector_width = shape.count}};
  }

  /// @brief Declares a new variable for the value. `pointee` is the type of the value,
  /// or an array of it.
  void AddInterfaceVariable(const std::string& handle, InterfaceValue value, uint32_t pointee) {
    AddedResource& resource = value.resource;
    resource.binding_class = resource.storage == SpvStorageClassInput ? BindingClass::Input : BindingClass::Output;
    resource.variable = program_.AddGlobal(SpvOpVariable, program_.AddType(SpvOpTypePointer, {resource.storage, pointee}), {resource.storage});
    names_.push_back({resource.variable, handle});
    const uint32_t location = static_cast<uint32_t>(value.first / 4);
    const uint32_t component = value.first % 4;
    if (value.built_in) {
      decorations_.push_back({resource.variable, SpvDecorationBuiltIn, {*value.built_in}});
    } else {
      decorations_.push_back({resource.variable, SpvDecorationLocation, {location}});
      if (component != 0) decorations_.push_back({resource.variable, SpvDecorationComponent, {component}});
    }
    for (const uint32_t decoration : value.interpolation) decorations_.push_back({resource.variable, decoration});
    Register(handle, value, location);
    interface_.push_back(std::move(value));
  }

  std::expected<void, std::string> AddValue(const AddResourceStep::InputDecl& declared, uint32_t storage) {
    return declared.location ? AddLocation(declared, storage) : AddBuiltIn(declared, storage);
  }

  std::expected<void, std::string> AddBuiltIn(const AddResourceStep::InputDecl& declared, uint32_t storage) {
    const BuiltIn& built_in = *FindBuiltIn(declared.built_in, storage);
    if (!IsStage(built_in.model)) return std::unexpected(std::format("'{}' isn't an {} of this shader stage", declared.built_in, storage == SpvStorageClassInput ? "input" : "output"));
    const bool depth = built_in.number == SpvBuiltInFragDepth;
    // An entry point cannot have two variables of the same built-in and storage class,
    // so the shader's own is used.
    const auto existing = std::ranges::find_if(interface_, [&](const InterfaceValue& value) { return value.resource.storage == storage && value.built_in == built_in.number; });
    if (existing != interface_.end()) {
      if (!program_.ShapeOf(existing->resource.type)) return std::unexpected(std::format("the shader has '{}' with an unknown type", declared.built_in));
      if (depth) AddDepthReplacing();
      Register(declared.handle, *existing, 0);
      return {};
    }
    if (depth && HasMode(SpvExecutionModeEarlyFragmentTests)) return std::unexpected("the depth test comes before the shader (EarlyFragmentTests), so 'FragDepth' would do nothing");
    if (built_in.model == kNone && !IsVersion(1, 3) && !program_.HasCapability(SpvCapabilitySubgroupBallotKHR)) return std::unexpected(std::format("it needs SPIR-V 1.3, the module has {}.{}", ctx_.major_version, ctx_.minor_version));
    AddCapabilitiesOf(built_in);
    if (depth) AddDepthReplacing();
    InterfaceValue value{.built_in = built_in.number};
    value.resource.storage = storage;
    value.resource.type = program_.AddVectorType(AddScalar(program_, built_in.type), built_in.width);
    // Vulkan requires Flat for every integer input of a pixel shader.
    if (storage == SpvStorageClassInput && IsStage(SpvExecutionModelFragment) && IsInteger(built_in.type)) value.interpolation = {SpvDecorationFlat};
    uint32_t pointee = value.resource.type;
    if (built_in.array) {
      pointee = program_.AddType(SpvOpTypeArray, {pointee, program_.AddConstant(AddScalar(program_, dxp::ComponentType::U32), 1.0)});
      value.resource.path = {0};
    }
    AddInterfaceVariable(declared.handle, std::move(value), pointee);
    return {};
  }

  std::expected<void, std::string> AddLocation(const AddResourceStep::InputDecl& declared, uint32_t storage) {
    const bool input = storage == SpvStorageClassInput;
    const bool pixel = IsStage(SpvExecutionModelFragment);
    if (!pixel && !IsStage(SpvExecutionModelVertex)) return std::unexpected("a location can be added to vertex and pixel shaders only");
    if (declared.interp_mode && !pixel) return std::unexpected("only the inputs of a pixel shader have an interp_mode");
    const uint32_t location = *declared.location;
    const uint32_t component = declared.component.value_or(0);
    const dxp::ComponentType type = declared.comp_type.value_or(dxp::ComponentType::F32);
    const uint32_t width = declared.vector_size.value_or(4 - component);
    const uint64_t first = (static_cast<uint64_t>(location) * 4) + component;
    const auto interpolation = declared.interp_mode ? DecorationsOf(*declared.interp_mode) : std::nullopt;
    for (const InterfaceValue& value : interface_) {
      if (value.resource.storage != storage || value.built_in) continue;
      const Shape shape = *program_.ShapeOf(value.resource.type);
      const dxp::ComponentType its_type = program_.ScalarType(shape.scalar);
      const auto fail = [&](std::string_view reason) {
        return std::unexpected(std::format("location {} {}: from component {} on it is {}x{}", location, reason, value.first % 4, NameOf(its_type), shape.count));
      };
      if (value.first == first && declared.comp_type.value_or(its_type) == its_type && declared.vector_size.value_or(shape.count) == shape.count) {
        if (interpolation && *interpolation != value.interpolation) return std::unexpected(std::format("location {} is taken with another interp_mode", location));
        Register(declared.handle, value, location);
        return {};
      }
      if (value.first < first + width && first < value.first + value.count) return fail("is taken");
      // Outputs at one location write the same color attachment, see "Fragment Output
      // Interface" in the Vulkan specification.
      if (!input && pixel && value.first / 4 == location && its_type != type) return fail("can only have outputs of one type");
    }
    InterfaceValue value{.first = first, .count = width};
    value.resource.storage = storage;
    value.resource.type = program_.AddVectorType(AddScalar(program_, type), width);
    if (interpolation) value.interpolation = *interpolation;
    if (input && pixel && IsInteger(type)) value.interpolation = {SpvDecorationFlat};
    if (value.interpolation.contains(SpvDecorationSample)) program_.AddCapability(SpvCapabilitySampleRateShading);
    const uint32_t pointee = value.resource.type;
    AddInterfaceVariable(declared.handle, std::move(value), pointee);
    return {};
  }

  ExecutionContext& ctx_;
  ShaderProgram& program_;
  std::vector<Name> names_;
  std::vector<Decoration> decorations_;
  std::vector<InterfaceValue> interface_;  ///< Those of the module and those that this step adds.
  std::map<Place, Holder> places_;         ///< The first resource at each explicit binding of this step.
  std::set<Place> taken_;                  ///< Bindings that the module and this step use.
  uint32_t values_seen_ = 0;
  bool vulkan_memory_model_ = false;
  bool buffer_block_ = false;
  bool storage_buffer_ = false;
  bool depth_replacing_ = false;
};

}  // namespace

dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::TextureDecl& texture) {
  dxp::ResourceTypeInfo info{.dimension = FindDimension(texture.kind)->reported, .element_type = texture.element_type};
  if (!IsStorageBuffer(texture.kind)) info.vector_width = 4;
  if (texture.kind == ResourceKind::StructuredBuffer) info.structure_stride = texture.stride;
  return info;
}

dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::UavDecl& uav) {
  dxp::ResourceTypeInfo info = TypeInfoOf(static_cast<const AddResourceStep::TextureDecl&>(uav));
  if (IsStorageBuffer(uav.kind)) return info;
  info.vector_width = FindFormat(uav.format)->components;
  info.format = uav.format;
  return info;
}

dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::CBufferDecl& cbuffer) {
  return {.cbuffer = cbuffer.layout};
}

std::vector<dxp::ResourceDeclaration> Declarations(const AddResourceStep& step) {
  std::vector<dxp::ResourceDeclaration> declarations;
  const auto number = [](const Index& index) {
    const auto* value = std::get_if<uint32_t>(&index);
    return value != nullptr ? std::optional(*value) : std::nullopt;
  };
  ForEachDescriptor(step, [&](const AddResourceStep::Descriptor& descriptor, BindingClass binding_class, dxp::ResourceTypeInfo type) {
    declarations.push_back({.step = step.name,
                            .handle = descriptor.handle,
                            .binding_class = binding_class,
                            .register_index = descriptor.binding ? number(*descriptor.binding) : std::nullopt,
                            .space = number(descriptor.set),
                            .type = std::move(type),
                            .conditional = step.condition.has_value() || !step.required,
                            .meta = descriptor.meta});
  });
  return declarations;
}

std::expected<void, std::string> ResolveCBufferReferences(const AddResourceStep& step, dxp::detail::CBufferLayouts& layouts) {
  for (const auto& cbuffer : step.cbuffers) layouts[cbuffer.handle] = cbuffer.layout;
  return {};
}

std::expected<dxp::AddResourceResults, std::string> Execute(const AddResourceStep& step, ExecutionContext& ctx) {
  dxp::AddResourceResults results;
  Addition addition(step, ctx);
  const auto add_all = [&](const auto& declarations, uint32_t& count) -> std::expected<void, std::string> {
    for (const auto& declaration : declarations) {
      if (auto added = addition.Add(declaration); !added) {
        const std::string message = std::format("add_resource '{}': '{}': {}", step.name, declaration.handle, added.error());
        if (step.required) return std::unexpected(message);
        ctx.logger.Log(LogLevel::Warning, message + " — skipped (required: false)");
        continue;
      }
      const BindingClass binding_class = ctx.resources.at(declaration.handle).binding_class;
      ++(binding_class == BindingClass::RawResource          ? results.raw_resources_added
         : binding_class == BindingClass::StructuredResource ? results.structured_resources_added
                                                             : count);
    }
    return {};
  };
  if (auto added = add_all(step.textures, results.textures_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.uavs, results.uavs_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.cbuffers, results.cbuffers_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.samplers, results.samplers_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.inputs, results.inputs_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.outputs, results.outputs_added); !added) return std::unexpected(added.error());
  if (auto finished = addition.Finish(); !finished) return std::unexpected(std::format("add_resource '{}': {}", step.name, finished.error()));
  ctx.program_modified = true;
  ctx.state[step.name] = true;
  return results;
}

namespace {

std::expected<void, std::string> ValidateTexture(const AddResourceStep::TextureDecl& texture, const AddResourceStep::UavDecl* uav) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}': {}", texture.handle, reason)); };
  const Dimension* dimension = FindDimension(texture.kind);
  if (dimension == nullptr) return fail("its kind isn't a texture or a buffer with elements");
  if (!IsElementType(texture.element_type)) return fail("element_type must be F32, U32 or I32");
  if (texture.kind != ResourceKind::StructuredBuffer) {
    if (texture.stride != 0) return fail("only a StructuredBuffer has a stride");
  } else if (texture.stride == 0 || texture.stride % 4 != 0 || texture.stride > kMaxStride) {
    return fail(std::format("a StructuredBuffer needs a stride, a multiple of 4 up to {}", kMaxStride));
  }
  if (uav == nullptr) return {};
  if (dimension->storage == kNone) return fail("a UAV can't be a cube, use a Texture2DArray of its faces");
  if (IsStorageBuffer(uav->kind)) {
    if (!uav->format.empty()) return fail("a raw or structured buffer has no format");
    return {};
  }
  if (uav->format.empty()) return fail("a typed UAV needs a format, like Rgba16f, or Unknown");
  const Format* format = FindFormat(uav->format);
  if (format == nullptr) return fail(std::format("the format '{}' can't be used, it takes SPIR-V's names, like Rgba16f", uav->format));
  if (format->type != dxp::ComponentType::Invalid && format->type != uav->element_type) return fail(std::format("the format {} needs the element_type {}", uav->format, NameOf(format->type)));
  return {};
}

std::expected<void, std::string> ValidateValue(const AddResourceStep::InputDecl& declared, uint32_t storage) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}': {}", declared.handle, reason)); };
  if (declared.built_in.empty() != declared.location.has_value()) return fail("it needs either a built_in or a location");
  if (!declared.location) {
    if (FindBuiltIn(declared.built_in, storage) == nullptr) return fail(std::format("the built_in '{}' can't be added", declared.built_in));
    if (declared.component || declared.comp_type || declared.vector_size || declared.interp_mode) return fail("a built_in has its own type and interpolation");
    return {};
  }
  if (declared.comp_type && !IsElementType(*declared.comp_type)) return fail("comp_type must be F32, U32 or I32");
  const uint32_t component = declared.component.value_or(0);
  if (component > 3 || (declared.vector_size && (*declared.vector_size == 0 || *declared.vector_size > 4 - component))) return fail("component and vector_size don't fit into the 4 components of a location");
  if (!declared.interp_mode) return {};
  if (!DecorationsOf(*declared.interp_mode)) return fail("this interp_mode can't be added");
  if (declared.comp_type && IsInteger(*declared.comp_type) && *declared.interp_mode != InterpolationMode::Constant) return fail("integers aren't interpolated: interp_mode must be constant");
  return {};
}

}  // namespace

std::expected<void, std::string> Validate(const AddResourceStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  const auto add_handle = [&](const std::string& handle) -> std::expected<void, std::string> {
    if (handle.empty()) return std::unexpected("a resource needs a handle");
    if (!ctx.handles.insert(handle).second) return std::unexpected(std::format("the handle '{}' is taken", handle));
    return {};
  };
  const auto add_descriptor = [&](const AddResourceStep::Descriptor& descriptor) -> std::expected<void, std::string> {
    if (auto added = add_handle(descriptor.handle); !added) return added;
    if (descriptor.binding && descriptor.reverse_bind) return std::unexpected(std::format("'{}': reverse_bind is for a binding that DXP chooses, and it has one", descriptor.handle));
    if (descriptor.binding_limit && !descriptor.reverse_bind) return std::unexpected(std::format("'{}': a binding_limit needs reverse_bind", descriptor.handle));
    return {};
  };
  for (const auto& texture : step.textures) {
    if (auto valid = add_descriptor(texture); !valid) return valid;
    if (auto valid = ValidateTexture(texture, nullptr); !valid) return valid;
  }
  for (const auto& uav : step.uavs) {
    if (auto valid = add_descriptor(uav); !valid) return valid;
    if (auto valid = ValidateTexture(uav, &uav); !valid) return valid;
  }
  for (const auto& cbuffer : step.cbuffers) {
    if (auto valid = add_descriptor(cbuffer); !valid) return valid;
    if (cbuffer.layout.fields.empty()) return std::unexpected(std::format("the cbuffer '{}' needs fields", cbuffer.handle));
  }
  for (const auto& sampler : step.samplers) {
    if (auto valid = add_descriptor(sampler); !valid) return valid;
  }
  for (const auto& input : step.inputs) {
    if (auto valid = add_handle(input.handle); !valid) return valid;
    if (auto valid = ValidateValue(input, SpvStorageClassInput); !valid) return valid;
  }
  for (const auto& output : step.outputs) {
    if (auto valid = add_handle(output.handle); !valid) return valid;
    if (auto valid = ValidateValue(AsInput(output), SpvStorageClassOutput); !valid) return valid;
  }
  if (step.textures.empty() && step.uavs.empty() && step.cbuffers.empty() && step.samplers.empty() && step.inputs.empty() && step.outputs.empty()) return std::unexpected("it adds nothing");
  return ValidateCondition<AddResourceStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const AddResourceStep& /*step*/, const dxp::AddResourceResults& results, const ExecutionContext& /*ctx*/) {
  std::vector<std::string> parts;
  const auto add_part = [&parts](uint32_t count, std::string_view name) {
    if (count > 0) parts.push_back(std::format("{} {}{}", count, name, count == 1 ? "" : "s"));
  };
  add_part(results.textures_added, "texture");
  add_part(results.raw_resources_added, "raw resource");
  add_part(results.structured_resources_added, "structured resource");
  add_part(results.cbuffers_added, "cbuffer");
  add_part(results.samplers_added, "sampler");
  add_part(results.uavs_added, "uav");
  add_part(results.inputs_added, "input");
  add_part(results.outputs_added, "output");
  if (parts.empty()) return "added nothing";
  std::string message = "added ";
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) message += (i + 1 == parts.size()) ? " and " : ", ";
    message += parts[i];
  }
  return message;
}

auto AddResourceData::Compile() const -> std::expected<AddResourceStep, std::string> {
  AddResourceStep step;
  step.name = name;
  step.required = required;
  step.condition = condition.Compile();
  const auto descriptor = [](const auto& data) {
    return AddResourceStep::Descriptor{.handle = data.handle,
                                       .set = data.set,
                                       .binding = data.binding,
                                       .reverse_bind = data.reverse_bind,
                                       .binding_limit = data.binding_limit,
                                       .meta = dxp::detail::ToOptionalMetaValue(data.meta)};
  };
  for (const Texture& texture : textures) step.textures.push_back({descriptor(texture), texture.kind, texture.element_type, texture.stride});
  for (const Uav& uav : uavs) step.uavs.push_back({{descriptor(uav), uav.kind, uav.element_type, uav.stride}, uav.format, uav.globally_coherent});
  for (const CBuffer& cbuffer : cbuffers) {
    auto layout = dxp::detail::BuildCBufferLayout(cbuffer.handle, cbuffer.type, cbuffer.size, cbuffer.fields);
    if (!layout) return std::unexpected(std::format("add_resource '{}': {}", name, layout.error()));
    step.cbuffers.push_back({descriptor(cbuffer), std::move(*layout)});
  }
  for (const Sampler& sampler : samplers) step.samplers.push_back(descriptor(sampler));
  step.inputs = inputs;
  step.outputs = outputs;
  return step;
}

static_assert(RecipeStep<AddResourceStep>);
static_assert(ExecutableStep<AddResourceStep, ExecutionContext>);

}  // namespace dxp::spirv::step
