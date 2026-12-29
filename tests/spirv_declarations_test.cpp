// Resource declaration test for dxp::spirv recipes.
//
// Every patched module is validated, and its disassembly must have the types,
// decorations and capabilities that the specification requires for the added
// resource.

#include <algorithm>
#include <filesystem>
#include <format>
#include <iostream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "src/dxp/spirv/step/AddResourceStep_impl.hpp"
#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;
using dxp::BindingClass;
using dxp::ComponentType;

namespace {

/// @brief Builds a rule that emits an OpNop, since a recipe with only
/// declarations does not modify the module.
std::string Touch(const std::string& instruction) { return "  - kind: apply_rule\n    name: touch\n    rewrite_mode: after\n    rule:\n      match: {opcode: " + instruction + "}\n      emit: [{opcode: Nop}]\n"; }

/// @brief Builds a recipe with only the add_resource step.
std::string Adds(const std::string& added, const std::string& env = "luma_set: 7") {
  return "version: 1\nenv: {" + env + "}\nsteps:\n  - kind: add_resource\n    name: add\n" + added;
}

/// @brief Builds a rule that writes the added outputs, since an output that is
/// not written is an error.
std::string Stores(const std::vector<std::string>& outputs) {
  std::string step = "  - kind: apply_rule\n    name: stores\n    match_mode: match_all\n    rewrite_mode: before\n    rule:\n      match: {opcode: Return, entry_point: true}\n      emit:\n";
  for (const auto& output : outputs) step += "        - {opcode: StoreOutput, operands: [{handle: " + output + "}, {constant: 0}]}\n";
  return step;
}

size_t Count(const std::string& text, const std::string& part) {
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++count;
  return count;
}

struct Patched {
  RecipeReport report;
  std::string text;
};

/// @brief Runs the recipe and checks that the result is valid and has each of
/// `lines` exactly once.
Patched Add(const std::string& yaml, const Bytes& module, const std::string& what, const std::vector<std::string>& lines = {}, const PatchOptions& options = {}, const std::string& touched = "Label") {
  CheckValid(module, what + ", before");
  auto report = Run(yaml + Touch(touched), module, options);
  Check(report.has_value(), what + ": " + (report ? "" : report.error()));
  if (!report) return {};
  Check(report->modified, what + ": the module is modified");
  CheckValid(report->output_bytes, what);
  Patched patched{std::move(*report), {}};
  patched.text = TextOf(patched.report.output_bytes);
  for (const std::string& line : lines) {
    const size_t count = Count(patched.text, line + "\n");
    if (count != 1) std::cerr << patched.text;
    Check(count == 1, std::format("{}: the module has \"{}\" once, not {} times", what, line, count));
  }
  return patched;
}

using Names = std::set<std::string>;

/// @brief Checks that the report lists exactly these capabilities and
/// extensions as added.
void CheckNeeds(const RecipeReport& report, const Names& capabilities, const std::string& what, const Names& extensions = {}) {
  std::string added;
  for (const auto& name : report.added_capabilities) added += " " + name;
  for (const auto& name : report.added_extensions) added += " " + name;
  Check(Names(report.added_capabilities.begin(), report.added_capabilities.end()) == capabilities, what + ": added_capabilities has only the expected ones, the report has:" + added);
  Check(Names(report.added_extensions.begin(), report.added_extensions.end()) == extensions, what + ": added_extensions has only the expected ones, the report has:" + added);
}

std::string VersionName(spv_target_env version) { return version == SPV_ENV_UNIVERSAL_1_0 ? "1.0" : version == SPV_ENV_UNIVERSAL_1_6 ? "1.6"
                                                                                                                                     : "another version"; }

const std::string kPixel = Module(Color("OpStore %out %color\n"));

/// @brief Builds an empty shader of another stage.
std::string Stage(const std::string& stage, const std::string& mode = "") {
  return "OpCapability Shader\nOpMemoryModel Logical GLSL450\nOpEntryPoint " + stage + " %main \"main\"\n" + mode + "%void = OpTypeVoid\n%main_type = OpTypeFunction %void\n%main = OpFunction %void None %main_type\n%entry = OpLabel\nOpReturn\nOpFunctionEnd\n";
}

const std::string kVertex = Stage("Vertex");
const std::string kCompute = Stage("GLCompute", "OpExecutionMode %main LocalSize 8 8 1\n");

/// @brief Corrupts single words of a module. The recipe may patch it or fail,
/// but it must return, and an error must have a message.
void CheckBroken(const std::string& yaml, const Bytes& module) {
  const auto recipe = Recipe::ParseFromText(yaml + Touch("Label"));
  if (!recipe) return Check(false, recipe.error());
  const std::vector<uint32_t> words = ToWords(module);
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      const auto report = recipe->Execute(ToBytes(changed));
      if (!report) Check(!report.error().empty(), "the error for a corrupted module has a message");
    }
  }
}

// ── Textures and UAVs ───────────────────────────────────────────────────────

struct Element {
  const char* name;
  const char* type;
};
constexpr Element kElements[] = {{"F32", "%float"}, {"U32", "%uint"}, {"I32", "%int"}};

struct Kind {
  const char* name;
  const char* dimension;  ///< The operands Dim, Depth, Arrayed and MS of OpTypeImage.
  dxp::ResourceDimension reported;
  Names sampled;
  std::optional<Names> storage;  ///< nullopt: there is no such UAV.
};

const std::vector<Kind> kKinds = {
    {"Texture1D", "1D 0 0 0", dxp::ResourceDimension::Texture1D, {"Sampled1D"}, Names{"Image1D"}},
    {"Texture1DArray", "1D 0 1 0", dxp::ResourceDimension::Texture1DArray, {"Sampled1D"}, Names{"Image1D"}},
    {"Texture2D", "2D 0 0 0", dxp::ResourceDimension::Texture2D, {}, Names{}},
    {"Texture2DArray", "2D 0 1 0", dxp::ResourceDimension::Texture2DArray, {}, Names{}},
    {"Texture2DMS", "2D 0 0 1", dxp::ResourceDimension::Texture2DMS, {}, Names{"StorageImageMultisample"}},
    {"Texture2DMSArray", "2D 0 1 1", dxp::ResourceDimension::Texture2DMSArray, {}, Names{"StorageImageMultisample", "ImageMSArray"}},
    {"Texture3D", "3D 0 0 0", dxp::ResourceDimension::Texture3D, {}, Names{}},
    {"TextureCube", "Cube 0 0 0", dxp::ResourceDimension::TextureCube, {}, std::nullopt},
    {"TextureCubeArray", "Cube 0 1 0", dxp::ResourceDimension::TextureCubeArray, {"SampledCubeArray"}, std::nullopt},
    {"TypedBuffer", "Buffer 0 0 0", dxp::ResourceDimension::Buffer, {"SampledBuffer"}, Names{"ImageBuffer"}},
};

void CheckKinds() {
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(kPixel, version);
    for (const Kind& kind : kKinds) {
      for (const Element& element : kElements) {
        const std::string what = std::format("{} of {} in {}", kind.name, element.name, VersionName(version));
        const std::string lines = std::format("[{{handle: it, set: 2, binding: 3, kind: {}, element_type: {}", kind.name, element.name);
        const Patched texture = Add(Adds("    textures: " + lines + "}]\n"), module, what,
                                    {std::format("OpTypeImage {} {} 1 Unknown", element.type, kind.dimension), "OpDecorate %it DescriptorSet 2", "OpDecorate %it Binding 3"});
        CheckNeeds(texture.report, kind.sampled, what);
        const auto& binding = texture.report.new_bindings.at("it");
        Check(binding.binding_class == BindingClass::Texture && binding.type.dimension == kind.reported && binding.type.vector_width == 4U && !binding.type.format && binding.space == 2 && binding.register_index == 3,
              what + ": new_bindings has its class, type and binding");
        const std::string uavs = Adds("    uavs: " + lines + std::format(", format: {}}}]\n", element.name[0] == 'F' ? "Rgba16f" : element.name[0] == 'U' ? "Rgba8ui"
                                                                                                                                                          : "R32i"));
        if (!kind.storage) {
          CheckError(uavs, module, "'it': a UAV can't be a cube, use a Texture2DArray of its faces");
          continue;
        }
        const Patched uav = Add(uavs, module, what + " as a UAV", {std::format("OpTypeImage {} {} 2 {}", element.type, kind.dimension, element.name[0] == 'F' ? "Rgba16f" : element.name[0] == 'U' ? "Rgba8ui"
                                                                                                                                                                                                   : "R32i")});
        CheckNeeds(uav.report, *kind.storage, what + " as a UAV");
        const auto& written = uav.report.new_bindings.at("it");
        Check(written.binding_class == BindingClass::TextureUav && written.type.dimension == kind.reported && written.type.vector_width == (element.name[0] == 'I' ? 1U : 4U) && written.type.format.has_value(), what + ": new_bindings has the class and type of the UAV");
      }
    }
  }
  const Bytes module = Assemble(kPixel);
  for (const char* kind : {"CBuffer", "Sampler", "TBuffer", "RTAccelerationStructure", "FeedbackTexture2D", "Invalid"}) {
    CheckError(Adds(std::format("    textures: [{{handle: t, kind: {}}}]\n", kind)), module, "'t': its kind isn't a texture or a buffer with elements");
  }
  CheckError(Adds("    uavs: [{handle: u, format: Rgba16f, element_type: F16}]\n"), module, "'u': element_type must be F32, U32 or I32");
  CheckError(Adds("    textures: [{handle: t, stride: 16}]\n"), module, "'t': only a StructuredBuffer has a stride");
}

/// @brief Checks reads of the added kinds with a mip level, which must fail for
/// the kinds that have none.
void CheckReads() {
  const auto recipe = [](const std::string& kind, const std::string& emit) {
    return Additions("    textures: [{handle: it, set: 7, kind: " + kind + "}]\n    samplers: [{handle: s, set: 7}]\n", kSum + "      emit: [{" + emit + ", replace_captured: sum}]\n");
  };
  const auto check = [](const std::string& yaml, const Bytes& module, const std::string& what) {
    const auto report = Run(yaml, module);
    if (!report) return Check(false, what + ": " + report.error());
    Check(report->modified && Matches(*report, 1) == 1, what + ": the rule matches");
    CheckValid(report->output_bytes, what);
  };
  const auto fetch = [](const std::string& components) { return "opcode: ImageFetch, operands: [{handle: it}, {opcode: ConvertFToS, result_component_type: I32, operands: [{capture: sum, components: " + components + "}]}, {constant: 0}]"; };
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(kPixel, version);
    for (const auto& [kind, components] : {std::pair("Texture1D", "x"), {"Texture1DArray", "xy"}, {"Texture2D", "xy"}, {"Texture2DArray", "xyz"}, {"Texture3D", "xyz"}}) check(recipe(kind, fetch(components)), module, std::string("a fetch from a ") + kind);
    check(recipe("TextureCubeArray", "opcode: ImageSampleImplicitLod, operands: [{handle: it}, {handle: s}, {capture: sum}]"), module, "a sample of a cube array");
    for (const char* kind : {"Texture2DMS", "Texture2DMSArray", "TypedBuffer"}) CheckError(recipe(kind, fetch("xy")), module, "'it' has no levels of detail");
    for (const char* kind : {"RawBuffer", "StructuredBuffer, stride: 16"}) CheckError(recipe(kind, fetch("x")), module, "'it' isn't a texture");
  }
}

void CheckFormats() {
  // All image formats of the specification except Unknown and those of 64 bit
  // integers.
  const std::string all =
      "Rgba32f Rgba16f R32f Rgba8 Rgba8Snorm Rg32f Rg16f R11fG11fB10f R16f Rgba16 Rgb10A2 Rg16 Rg8 R16 R8 Rgba16Snorm Rg16Snorm Rg8Snorm R16Snorm R8Snorm "
      "Rgba32i Rgba16i Rgba8i R32i Rg32i Rg16i Rg8i R16i R8i Rgba32ui Rgba16ui Rgba8ui R32ui Rgb10a2ui Rg32ui Rg16ui Rg8ui R16ui R8ui ";
  // The formats that the Shader capability includes.
  const Names basic = {"Rgba32f", "Rgba16f", "R32f", "Rgba8", "Rgba8Snorm", "Rgba32i", "Rgba16i", "Rgba8i", "R32i", "Rgba32ui", "Rgba16ui", "Rgba8ui", "R32ui"};
  const Bytes module = Assemble(kPixel, SPV_ENV_UNIVERSAL_1_0);
  size_t count = 0;
  for (size_t at = 0; at < all.size(); ++count) {
    const std::string name = all.substr(at, all.find(' ', at) - at);
    at += name.size() + 1;
    const Element& type = kElements[name.ends_with("ui") ? 1 : name.ends_with("i") ? 2
                                                                                   : 0];
    const uint32_t components = name.starts_with("Rgba") || name.starts_with("Rgb10") ? 4 : name.starts_with("Rg") ? 2
                                                                                        : name.starts_with("R11")  ? 3
                                                                                                                   : 1;
    for (const Element& element : kElements) {
      const std::string recipe = Adds(std::format("    uavs: [{{handle: u, format: {}, element_type: {}}}]\n", name, element.name));
      if (element.name != type.name) {
        CheckError(recipe, module, std::format("'u': the format {} needs the element_type {}", name, type.name));
        continue;
      }
      const Patched patched = Add(recipe, module, name, {std::format("OpTypeImage {} 2D 0 0 0 2 {}", type.type, name)});
      CheckNeeds(patched.report, basic.contains(name) ? Names{} : Names{"StorageImageExtendedFormats"}, name);
      const auto& reported = patched.report.new_bindings.at("u").type;
      Check(reported.format == name && reported.vector_width == components, name + ": new_bindings has the format and its components");
    }
  }
  Check(count == 39, std::format("39 formats are tested, not {}", count));
  for (const Element& element : kElements) {
    const Patched patched = Add(Adds(std::format("    uavs: [{{handle: u, format: Unknown, element_type: {}}}]\n", element.name)), module, "an Unknown format", {std::format("OpTypeImage {} 2D 0 0 0 2 Unknown", element.type)});
    CheckNeeds(patched.report, {"StorageImageReadWithoutFormat", "StorageImageWriteWithoutFormat"}, "an Unknown format");
  }
  CheckError(Adds("    uavs: [{handle: u}]\n"), module, "'u': a typed UAV needs a format, like Rgba16f, or Unknown");
  for (const char* name : {"R16G16B16A16_FLOAT", "rgba16f", "R64ui"}) {
    CheckError(Adds(std::format("    uavs: [{{handle: u, format: {}}}]\n", name)), module, std::format("'u': the format '{}' can't be used, it takes SPIR-V's names, like Rgba16f", name));
  }
}

void CheckCoherence(const std::filesystem::path& folder) {
  const std::string uavs =
      "    uavs:\n      - {handle: image, format: Rgba16f, globally_coherent: true}\n      - {handle: raw, kind: RawBuffer, element_type: U32, globally_coherent: true}\n"
      "      - {handle: elements, kind: StructuredBuffer, stride: 16, globally_coherent: true}\n      - {handle: other, format: Rgba16f}\n";
  for (const spv_target_env version : kVersions) {
    const Patched patched = Add(Adds(uavs), Assemble(kPixel, version), "coherent UAVs", {"OpDecorate %image Coherent", "OpDecorate %raw Coherent", "OpDecorate %elements Coherent"});
    Check(Count(patched.text, " Coherent\n") == 3, "only UAVs with globally_coherent are Coherent");
  }
  // The Vulkan memory model does not allow the Coherent decoration.
  const Patched dxvk = Add(Adds(Replaced(uavs, "image, format", "image, set: 6, format")), Assemble(ReadText(folder / "dxvk3_1.spvasm"), SPV_ENV_UNIVERSAL_1_6), "coherent UAVs with the Vulkan memory model", {}, {}, "Store");
  Check(dxvk.text.contains("OpMemoryModel PhysicalStorageBuffer64 Vulkan") && Count(dxvk.text, " Coherent\n") == 0, "no UAV is Coherent with the Vulkan memory model");
}

// ── Buffers ─────────────────────────────────────────────────────────────────

/// @brief Builds the pixel shader with its own storage buffer, at set 0 binding
/// 0.
std::string WithBuffer(bool block) {
  const std::string storage = block ? "StorageBuffer" : "Uniform";
  return Added("OpStore %out %color\n",
               "%numbers = OpTypeRuntimeArray %float\n%own = OpTypeStruct %numbers\n%own_pointer = OpTypePointer " + storage + " %own\n%own_buffer = OpVariable %own_pointer " + storage + "\n",
               std::string("OpDecorate %numbers ArrayStride 4\nOpMemberDecorate %own 0 Offset 0\nOpDecorate %own ") + (block ? "Block" : "BufferBlock") + "\nOpDecorate %own_buffer DescriptorSet 0\nOpDecorate %own_buffer Binding 0\n");
}

void CheckBuffers() {
  const std::string buffers =
      "    textures:\n      - {handle: raw, set: 1, kind: RawBuffer, element_type: U32}\n      - {handle: elements, set: 1, kind: StructuredBuffer, stride: 48}\n"
      "    uavs:\n      - {handle: raw_uav, set: 1, kind: RawBuffer, element_type: U32}\n      - {handle: elements_uav, set: 1, kind: StructuredBuffer, stride: 4, element_type: I32}\n";
  const std::string extension = "OpExtension \"SPV_KHR_storage_buffer_storage_class\"\n%glsl =";
  struct Case {
    const char* what;
    std::string text;
    spv_target_env version;
    bool block;  ///< StorageBuffer and Block, else Uniform and BufferBlock.
    size_t own = 0;
  };
  const std::vector<Case> cases = {
      {"1.0", kPixel, SPV_ENV_UNIVERSAL_1_0, false},
      {"1.0 with a BufferBlock", WithBuffer(false), SPV_ENV_UNIVERSAL_1_0, false, 1},
      {"1.0 with the extension", Replaced(kPixel, "%glsl =", extension), SPV_ENV_UNIVERSAL_1_0, true},
      {"1.0 with a StorageBuffer", Replaced(WithBuffer(true), "%glsl =", extension), SPV_ENV_UNIVERSAL_1_0, true, 1},
      {"1.0 with the extension and a BufferBlock", Replaced(WithBuffer(false), "%glsl =", extension), SPV_ENV_UNIVERSAL_1_0, false, 1},
      {"1.3", kPixel, SPV_ENV_UNIVERSAL_1_3, true},
      {"1.3 with a BufferBlock", WithBuffer(false), SPV_ENV_UNIVERSAL_1_3, false, 1},
      {"1.6", kPixel, SPV_ENV_UNIVERSAL_1_6, true},
      {"1.6 with a StorageBuffer", Replaced(WithBuffer(true), "%out1\n", "%out1 %own_buffer\n"), SPV_ENV_UNIVERSAL_1_6, true, 1},
  };
  for (const Case& it : cases) {
    const std::string what = std::string("buffers in ") + it.what;
    const Patched patched = Add(Adds(buffers), Assemble(it.text, it.version), what);
    if (patched.text.empty()) continue;
    CheckNeeds(patched.report, {}, what);
    Check(Count(patched.text, it.block ? " Block\n" : " BufferBlock\n") == 4 + it.own && Count(patched.text, it.block ? " BufferBlock\n" : " Block\n") == 0, what + ": all blocks have the expected one of Block and BufferBlock");
    Check(Count(patched.text, it.block ? " StorageBuffer\n" : " Uniform\n") >= 4 && (it.block || !patched.text.contains("StorageBuffer %")), what + ": all buffers have the expected storage class");
    Check(Count(patched.text, "NonWritable\n") == 2, what + ": only the two read-only buffers are NonWritable");
    Check(Count(patched.text, " Offset 0\n") == 4 + it.own && Count(patched.text, "ArrayStride 48\n") == 1, what + ": every block has Offset 0, and the elements have ArrayStride 48");
    const auto& bindings = patched.report.new_bindings;
    Check(bindings.at("raw").binding_class == BindingClass::RawResource && bindings.at("elements_uav").binding_class == BindingClass::StructuredResource && bindings.at("elements").type.structure_stride == 48U && bindings.at("elements").type.dimension == dxp::ResourceDimension::StructuredBuffer && bindings.at("raw_uav").type.dimension == dxp::ResourceDimension::RawBuffer && !bindings.at("raw").type.structure_stride && !bindings.at("raw").type.vector_width,
          what + ": new_bindings has the class and type of each buffer");
    const auto& results = std::get<dxp::AddResourceResults>(patched.report.steps.at(0).results);
    Check(results.raw_resources_added == 2 && results.structured_resources_added == 2 && results.textures_added == 0 && results.uavs_added == 0, what + ": the step's results count two raw and two structured buffers");
  }
  const Bytes module = Assemble(kPixel);
  for (const char* stride : {"", ", stride: 0", ", stride: 6", ", stride: 2052"}) {
    CheckError(Adds(std::format("    textures: [{{handle: t, kind: StructuredBuffer{}}}]\n", stride)), module, "'t': a StructuredBuffer needs a stride, a multiple of 4 up to 2048");
  }
  Add(Adds("    textures: [{handle: t, kind: StructuredBuffer, stride: 2048}]\n"), module, "the largest stride");
  CheckError(Adds("    uavs: [{handle: u, kind: RawBuffer, format: R32ui}]\n"), module, "'u': a raw or structured buffer has no format");
}

// ── Bindings ────────────────────────────────────────────────────────────────

void CheckBinding(const RecipeReport& report, const std::string& handle, uint32_t binding, uint32_t set = 7) {
  const auto it = report.new_bindings.find(handle);
  if (it == report.new_bindings.end()) return Check(false, handle + " is in new_bindings");
  Check(it->second.register_index == binding && it->second.space == set, std::format("{} is at set {} binding {}, not {}", handle, it->second.space, it->second.register_index, binding));
  const auto program = ShaderProgram::FromBytes(report.output_bytes);
  const uint32_t variable = Named(*program, handle);
  Check(program->FindDecoration(variable, SpvDecorationBinding) == binding && program->FindDecoration(variable, SpvDecorationDescriptorSet) == set, handle + " has the reported binding in the module");
}

void CheckBindings() {
  // Set 7 has a sampler at 0, an array of images at 2 and a buffer at 126. Set 6
  // has an image at 1.
  const std::string globals = R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%images = OpTypeArray %image %n3
%images_pointer = OpTypePointer UniformConstant %images
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%block = OpTypeStruct %vec4
%block_pointer = OpTypePointer Uniform %block
%s0 = OpVariable %sampler_pointer UniformConstant
%t2 = OpVariable %images_pointer UniformConstant
%b126 = OpVariable %block_pointer Uniform
%elsewhere = OpVariable %image_pointer UniformConstant
)";
  const std::string decorations = R"(OpDecorate %s0 DescriptorSet 7
OpDecorate %s0 Binding 0
OpDecorate %t2 DescriptorSet 7
OpDecorate %t2 Binding 2
OpDecorate %b126 DescriptorSet 7
OpDecorate %b126 Binding 126
OpDecorate %elsewhere DescriptorSet 6
OpDecorate %elsewhere Binding 1
OpDecorate %block Block
OpMemberDecorate %block 0 Offset 0
)";
  const Bytes module = Assemble(Added("OpStore %out %color\n", globals, decorations));
  const std::string set = "set: luma_set";
  {
    const Patched patched = Add(Adds("    textures: [{handle: a, " + set + "}, {handle: b, " + set + "}]\n    uavs: [{handle: c, " + set + ", format: Rgba16f}]\n    cbuffers: [{handle: d, " + set + ", type: Block, fields: [{name: x}]}, {handle: e, set: 6, type: Block, fields: [{name: x}]}]\n    samplers: [{handle: f, " + set + "}, {handle: at_4, " + set + ", binding: 4}]\n"),
                                module, "the lowest free bindings");
    for (const auto& [handle, binding] : {std::pair("a", 1U), {"b", 3U}, {"c", 5U}, {"d", 6U}, {"f", 7U}, {"at_4", 4U}}) CheckBinding(patched.report, handle, binding);
    CheckBinding(patched.report, "e", 0, 6);
  }
  {
    const Patched patched = Add(Adds("    textures: [{handle: a, " + set + ", reverse_bind: true}, {handle: b, " + set + ", reverse_bind: true}, {handle: c, " + set + ", reverse_bind: true, binding_limit: 3}, {handle: d, " + set + ", reverse_bind: true, binding_limit: limit}]\n    samplers: [{handle: at_4, " + set + ", binding: slot}]\n",
                                     "luma_set: 7, limit: 5, slot: 4"),
                                module, "the highest free bindings");
    for (const auto& [handle, binding] : {std::pair("a", 127U), {"b", 125U}, {"c", 1U}, {"d", 3U}, {"at_4", 4U}}) CheckBinding(patched.report, handle, binding);
  }
  const std::string later = "  - kind: add_resource\n    name: later\n";
  {
    // The env of PatchOptions overrides that of the recipe, and a step sees the
    // bindings that an earlier one has chosen.
    PatchOptions options;
    options.SetEnv("luma_set", 6);
    const Patched patched = Add(Adds("    textures: [{handle: a, " + set + "}]\n" + later + "    textures: [{handle: b, " + set + "}]\n"), module, "bindings of two steps", {}, options);
    CheckBinding(patched.report, "a", 0, 6);
    CheckBinding(patched.report, "b", 2, 6);
  }
  CheckError(Adds("    textures: [{handle: a, " + set + "}]\n" + later + "    textures: [{handle: b, " + set + ", binding: 1}]\n"), module, "add_resource 'later': 'b': DXP has chosen set 7 binding 1 for another resource already");
  Add(Adds("    textures: [{handle: a, " + set + ", binding: 1}, {handle: b, " + set + ", binding: 1}]\n" + later + "    textures: [{handle: c, " + set + ", binding: 1}]\n"), module, "bindings that a recipe shares on purpose");
  CheckError(Adds("    textures: [{handle: a, " + set + ", reverse_bind: true, binding_limit: 1}]\n"), module, "'a': set 7 has no free binding below 1");
  CheckError(Adds("    textures: [{handle: a, " + set + ", reverse_bind: true, binding_limit: 0}]\n"), module, "'a': set 7 has no free binding below 0");
  CheckError(Adds("    textures: [{handle: a, binding: 1, reverse_bind: true}]\n"), module, "'a': reverse_bind is for a binding that DXP chooses, and it has one");
  CheckError(Adds("    samplers: [{handle: a, binding_limit: 9}]\n"), module, "'a': a binding_limit needs reverse_bind");
  // Resources with different descriptor types cannot share a binding.
  const auto clash = [&](const std::string& first, const std::string& second) {
    CheckError(Adds(first + second), module, "set 7 binding 40 is another kind of resource already");
  };
  const std::string at = "set: 7, binding: 40";
  clash("    textures: [{handle: a, " + at + "}]\n", "    uavs: [{handle: b, " + at + ", format: Rgba16f}]\n");
  clash("    textures: [{handle: a, " + at + "}, {handle: b, " + at + ", kind: TypedBuffer}]\n", "");
  clash("    textures: [{handle: a, " + at + ", kind: RawBuffer}]\n", "    cbuffers: [{handle: b, " + at + ", fields: [{name: x}]}]\n");
  // The same for a resource that the module already has, here from an earlier
  // step.
  clash("    uavs: [{handle: a, " + at + ", format: Rgba16f}]\n", later + "    textures: [{handle: b, " + at + "}]\n");
  clash("    textures: [{handle: a, " + at + ", kind: TypedBuffer}]\n", later + "    textures: [{handle: b, " + at + "}]\n");
  // A resource that can be written is never shared: not with the shader's own,
  // nor with one of the same or an earlier step.
  const auto refuses = [&](const std::string& added, const Bytes& shader, const std::string& handle, const std::string& owner, const std::string& advice, int binding = 40) {
    CheckError(Adds(added), shader, std::format("'{}': set 7 binding {} is {} already, and a resource that can be written can't be declared twice: {}", handle, binding, owner, advice));
  };
  const std::string image = "    uavs: [{handle: a, " + at + ", format: Rgba16f}]\n";
  const std::string buffer = "    textures: [{handle: b, " + at + ", kind: RawBuffer}]\n";
  refuses(image + later + Replaced(image, "handle: a", "handle: b"), module, "b", "'a'", "use that handle instead");
  refuses("    uavs: [{handle: a, " + at + ", format: Rgba16f}, {handle: b, " + at + ", format: Rgba16f}]\n", module, "b", "'a'", "use that handle instead");
  refuses("    uavs: [{handle: a, " + at + ", kind: RawBuffer}]\n" + later + buffer, module, "b", "'a'", "use that handle instead");
  refuses(buffer + "    uavs: [{handle: a, " + at + ", kind: RawBuffer}]\n", module, "a", "'b'", "use that handle instead");
  refuses(buffer + later + "    uavs: [{handle: a, " + at + ", kind: RawBuffer}]\n", module, "a", "'b'", "use that handle instead");
  Add(Adds(buffer + later + "    textures: [{handle: c, " + at + ", kind: StructuredBuffer, stride: 16}]\n"), module, "a buffer that is only read, shared by two steps");
  // `decoration` is for the shader's image at binding 0, its buffer at binding
  // 1 or a member of the buffer.
  const auto with_storage = [](const std::string& decoration = "") {
    return Assemble(Added("OpStore %out %color\n", R"(%storage = OpTypeImage %float 2D 0 0 0 2 Rgba16f
%storage_pointer = OpTypePointer UniformConstant %storage
%words = OpTypeStruct %vec4 %vec4
%words_pointer = OpTypePointer Uniform %words
%target = OpVariable %storage_pointer UniformConstant
%data = OpVariable %words_pointer Uniform
)",
                          "OpDecorate %target DescriptorSet 7\nOpDecorate %target Binding 0\nOpDecorate %data DescriptorSet 7\nOpDecorate %data Binding 1\nOpDecorate %words BufferBlock\nOpMemberDecorate %words 0 Offset 0\nOpMemberDecorate %words 1 Offset 16\n" + decoration));
  };
  const std::string own = "a resource of the shader";
  const std::string advice = "capture the shader's own resource instead";
  const std::string reads = "    textures: [{handle: a, set: 7, binding: 1, kind: RawBuffer}]\n";
  const std::string writes = "    uavs: [{handle: a, set: 7, binding: 1, kind: RawBuffer}]\n";
  const std::string draws = "    uavs: [{handle: a, set: 7, binding: 0, format: Rgba16f}]\n";
  const std::string first_read = "OpMemberDecorate %words 0 NonWritable\n";
  refuses(draws, with_storage(), "a", own, advice, 0);
  refuses(draws, with_storage("OpDecorate %target NonWritable\n"), "a", own, advice, 0);
  refuses(reads, with_storage(), "a", own, advice, 1);
  refuses(reads, with_storage(first_read), "a", own, advice, 1);
  for (const std::string& read_only : {std::string("OpDecorate %data NonWritable\n"), first_read + "OpMemberDecorate %words 1 NonWritable\n"}) {
    refuses(writes, with_storage(read_only), "a", own, advice, 1);
    Add(Adds(reads), with_storage(read_only), "a buffer that neither the shader nor the recipe writes");
  }
  const std::string in_module = "    textures: [{handle: a, set: 7, binding: 126, kind: RawBuffer}]\n";
  CheckError(Adds(in_module), Assemble(Added("OpStore %out %color\n", globals, decorations), SPV_ENV_UNIVERSAL_1_0), "set 7 binding 126 is another kind of resource already");
  // When a step with `required: false` cannot add a resource, it must leave
  // nothing of it behind.
  const auto skipped = Add(Adds("    required: false\n    uavs: [{handle: a, set: 7, binding: 2, kind: Texture1D, format: R8}]\n    textures: [{handle: b, set: 7}]\n"), module, "a UAV where a texture is");
  CheckNeeds(skipped.report, {}, "a UAV that is skipped");
  Check(!skipped.report.new_bindings.contains("a") && std::get<dxp::AddResourceResults>(skipped.report.steps.at(0).results).uavs_added == 0, "a skipped UAV isn't in new_bindings or the step's results");
}

// ── Inputs and outputs ──────────────────────────────────────────────────────

const std::string kLayerExtension = "SPV_EXT_shader_viewport_index_layer";

void CheckBuiltIns() {
  struct Case {
    std::string stage;
    const char* name;
    const char* type;
    bool output = false;
    bool flat = false;
    Names capabilities;
  };
  const std::vector<Case> cases = {
      {kPixel, "FragCoord", "%v4float"},
      {kPixel, "FrontFacing", "%bool"},
      {kPixel, "PrimitiveId", "%uint", false, true, {"Geometry"}},
      {kPixel, "SampleId", "%uint", false, true, {"SampleRateShading"}},
      {kPixel, "Layer", "%uint", false, true, {"Geometry"}},
      {kPixel, "ViewportIndex", "%uint", false, true, {"MultiViewport"}},
      {kPixel, "SampleMask", "%_arr_uint_uint_1", false, true},
      {kVertex, "VertexIndex", "%int"},
      {kVertex, "InstanceIndex", "%int"},
      {kCompute, "WorkgroupId", "%v3uint"},
      {kCompute, "LocalInvocationId", "%v3uint"},
      {kCompute, "GlobalInvocationId", "%v3uint"},
      {kCompute, "LocalInvocationIndex", "%uint"},
      {kCompute, "NumWorkgroups", "%v3uint"},
      {kVertex, "Position", "%v4float", true},
      {kPixel, "FragDepth", "%float", true},
      {kPixel, "SampleMask", "%_arr_uint_uint_1", true},
  };
  for (const spv_target_env version : kVersions) {
    for (const Case& it : cases) {
      const std::string what = std::format("{} {} in {}", it.name, it.output ? "output" : "input", VersionName(version));
      const std::string storage = it.output ? "Output" : "Input";
      const std::string yaml = std::format("    {}s: [{{handle: it, built_in: {}}}]\n", it.output ? "output" : "input", it.name);
      const Bytes module = Assemble(it.stage, version);
      const Patched patched = Add(Adds(yaml) + (it.output ? Stores({"it"}) : ""), module, what, {std::format("OpDecorate %it BuiltIn {}", it.name), std::format("%it = OpVariable %_ptr_{}_{} {}", storage, it.type + 1, storage)});
      if (patched.text.empty()) continue;
      CheckNeeds(patched.report, it.capabilities, what);
      Check(patched.text.contains("OpDecorate %it Flat\n") == it.flat, what + ": only the integer inputs of a pixel shader are Flat");
      Check(Count(patched.text, "DepthReplacing") == (std::string(it.name) == "FragDepth" ? 1 : 0), what + ": only FragDepth adds DepthReplacing");
      Check(patched.report.new_bindings.at("it").binding_class == (it.output ? BindingClass::Output : BindingClass::Input), what + ": new_bindings has its class");
      // Another stage does not have this built-in.
      const std::string other = it.stage == kCompute ? kVertex : kCompute;
      CheckError(Adds(yaml), Assemble(other, version), std::format("'it': '{}' isn't an {} of this shader stage", it.name, it.output ? "output" : "input"));
    }
  }
  // A vertex shader can write Layer and ViewportIndex only with an extension or
  // from SPIR-V 1.5 on.
  const auto layers = [](const std::string& text, spv_target_env version, const std::string& what, const Names& capabilities, const Names& extensions = {}) {
    const Patched patched = Add(Adds("    outputs: [{handle: layer, built_in: Layer}, {handle: viewport, built_in: ViewportIndex}]\n") + Stores({"layer", "viewport"}), Assemble(text, version), what, {"OpDecorate %layer BuiltIn Layer", "OpDecorate %viewport BuiltIn ViewportIndex"});
    CheckNeeds(patched.report, capabilities, what, extensions);
  };
  layers(kVertex, SPV_ENV_UNIVERSAL_1_0, "layers in 1.0", {"ShaderViewportIndexLayerEXT"}, {kLayerExtension});
  layers(kVertex, SPV_ENV_UNIVERSAL_1_4, "layers in 1.4", {"ShaderViewportIndexLayerEXT"}, {kLayerExtension});
  layers(kVertex, SPV_ENV_UNIVERSAL_1_5, "layers in 1.5", {"ShaderLayer", "ShaderViewportIndex"});
  layers(kVertex, SPV_ENV_UNIVERSAL_1_6, "layers in 1.6", {"ShaderLayer", "ShaderViewportIndex"});
  layers(Replaced(kVertex, "OpMemoryModel", "OpCapability ShaderViewportIndexLayerEXT\nOpExtension \"" + kLayerExtension + "\"\nOpMemoryModel"), SPV_ENV_UNIVERSAL_1_6, "layers with the extension", {});
  const Patched tessellation = Add(Adds("    inputs: [{handle: it, built_in: PrimitiveId}]\n"), Assemble(Replaced(kPixel, "%glsl =", "OpCapability Tessellation\n%glsl =")), "PrimitiveId with Tessellation");
  CheckNeeds(tessellation.report, {}, "PrimitiveId with Tessellation");
  const Patched only_tessellation = Add(Adds("    textures: [{handle: t}]\n    uavs: [{handle: u, format: Rgba16f}]\n"), Assemble(Replaced(kPixel, "OpCapability Shader", "OpCapability Tessellation")), "a module that has Shader by Tessellation");
  CheckNeeds(only_tessellation.report, {}, "a module that has Shader by Tessellation");

  const Bytes pixel = Assemble(kPixel);
  CheckError(Adds("    outputs: [{handle: o, built_in: FragCoord}]\n"), pixel, "'o': the built_in 'FragCoord' can't be added");
  CheckError(Adds("    inputs: [{handle: i, built_in: FragDepth}]\n"), pixel, "'i': the built_in 'FragDepth' can't be added");
  CheckError(Adds("    inputs: [{handle: i}]\n"), pixel, "'i': it needs either a built_in or a location");
  CheckError(Adds("    outputs: [{handle: o, built_in: FragDepth, location: 1}]\n"), pixel, "'o': it needs either a built_in or a location");
  for (const char* more : {"component: 1", "comp_type: F32", "vector_size: 4", "interp_mode: linear"}) {
    CheckError(Adds(std::format("    inputs: [{{handle: i, built_in: FragCoord, {}}}]\n", more)), pixel, "'i': a built_in has its own type and interpolation");
  }
  CheckError(Adds("    outputs: [{handle: o, built_in: FragDepth}]\n"), Assemble(Replaced(kPixel, "OpDecorate %in", "OpExecutionMode %main EarlyFragmentTests\nOpDecorate %in")),
             "'o': the depth test comes before the shader (EarlyFragmentTests), so 'FragDepth' would do nothing");
}

/// @brief Checks that a built-in that the shader already has is not declared
/// again.
void CheckReuse() {
  const std::string depth_globals = "%depth = OpVariable %out_float Output\n";
  const std::string depth = Added("%x = OpCompositeExtract %float %color 0\nOpStore %depth %x\nOpStore %out %color\n", depth_globals, "OpDecorate %depth BuiltIn FragDepth\n", " %depth");
  const std::string replacing = Replaced(depth, "OpDecorate %in", "OpExecutionMode %main DepthReplacing\nOpDecorate %in");
  for (const spv_target_env version : kVersions) {
    const Patched patched = Add(Adds("    outputs: [{handle: a, built_in: FragDepth}, {handle: b, built_in: FragDepth}]\n"), Assemble(replacing, version), "the shader's FragDepth");
    Check(Count(patched.text, "BuiltIn FragDepth") == 1 && Count(patched.text, "DepthReplacing") == 1, "the shader's FragDepth stays the only one");
  }
  const Patched twice = Add(Adds("    outputs: [{handle: a, built_in: FragDepth}, {handle: b, built_in: FragDepth}]\n") + Stores({"a", "b"}), Assemble(kPixel), "FragDepth with two handles");
  Check(Count(twice.text, "BuiltIn FragDepth") == 1 && Count(twice.text, "DepthReplacing") == 1, "FragDepth is added once");

  // SampleMask is an array, and the handle stands for its first element.
  const std::string read = kSum + "      emit: [{opcode: FMul, operands: [{capture: sum}, {opcode: ConvertUToF, result_component_type: F32, operands: [{handle: mask}]}], replace_captured: sum}]\n";
  const std::string wanted = Added(R"(%element = OpAccessChain %in_uint %mask %n0
%bits = OpLoad %uint %element
%number = OpConvertUToF %float %bits
%all = OpVectorTimesScalar %vec4 %color %number
OpStore %out %all
)",
                                   "%uint = OpTypeInt 32 0\n%masks = OpTypeArray %uint %n1\n%masks_pointer = OpTypePointer Input %masks\n%in_uint = OpTypePointer Input %uint\n%mask = OpVariable %masks_pointer Input\n",
                                   "OpDecorate %mask BuiltIn SampleMask\nOpDecorate %mask Flat\n", " %mask");
  for (const spv_target_env version : kVersions) CheckSame(Additions("    inputs: [{handle: mask, built_in: SampleMask}]\n", read), Assemble(kPixel, version), Assemble(wanted, version), "SampleMask", {}, 1, 1);

  // glslang declares these built-ins as members of a block.
  const std::string block = Replaced(Replaced(kVertex, "\"main\"\n", "\"main\" %vertex\nOpMemberDecorate %gl_PerVertex 0 BuiltIn Position\nOpMemberDecorate %gl_PerVertex 1 BuiltIn PointSize\nOpDecorate %gl_PerVertex Block\n"), "%main =",
                                     "%float = OpTypeFloat 32\n%vec4 = OpTypeVector %float 4\n%gl_PerVertex = OpTypeStruct %vec4 %float\n%block_pointer = OpTypePointer Output %gl_PerVertex\n%vertex = OpVariable %block_pointer Output\n%main =");
  for (const spv_target_env version : kVersions) {
    const Patched patched = Add(Adds("    outputs: [{handle: position, built_in: Position}]\n"), Assemble(block, version), "Position in a block");
    Check(Count(patched.text, "BuiltIn Position") == 1 && Count(patched.text, "OpVariable") == 1, "Position in a block stays the only one");
    const auto& type = patched.report.new_bindings.at("position").type;
    Check(type.element_type == ComponentType::F32 && type.vector_width == 4U, "Position in a block has its type");
  }

  CheckBroken(Adds("    outputs: [{handle: a, built_in: Position}, {handle: b, built_in: Layer}, {handle: c, location: 1}]\n") + Stores({"a", "b", "c"}), Assemble(block));

  // What the execution context holds for later steps.
  dxp::spirv::ExecutionContext ctx;
  const auto prepare = [&](const std::string& text, dxp::spirv::step::AddResourceStep step) {
    ctx = {};
    ctx.program = std::move(*ShaderProgram::FromBytes(Assemble(text)));
    ctx.major_version = ctx.program.MajorVersion();
    ctx.minor_version = ctx.program.MinorVersion();
    step.name = "add";
    const auto results = dxp::spirv::step::Execute(step, ctx);
    Check(results.has_value(), results ? "" : results.error());
    return results ? dxp::spirv::step::DescribeOutcome(step, *results, ctx) : "";
  };
  Check(prepare(block, {.outputs = {{.handle = "position", .built_in = "Position"}, {.handle = "again", .built_in = "Position"}}}) == "added 2 outputs", "the outcome of the step has the number of outputs");
  Check(ctx.resources["position"].own && ctx.resources["position"].path == std::vector<uint32_t>{0} && ctx.resources["position"].storage == SpvStorageClassOutput, "a member of the block is the shader's own output");
  prepare(kVertex, {.outputs = {{.handle = "position", .built_in = "Position"}, {.handle = "again", .built_in = "Position"}}});
  Check(!ctx.resources["position"].own && !ctx.resources["again"].own && ctx.resources["position"].path.empty() && ctx.resources["position"].variable == ctx.resources["again"].variable, "an added output isn't the shader's own");
  dxp::spirv::step::AddResourceStep again{.outputs = {{.handle = "third", .built_in = "Position"}}};
  again.name = "later";
  Check(dxp::spirv::step::Execute(again, ctx).has_value() && !ctx.resources["third"].own, "an output that an earlier step added isn't the shader's own");
  dxp::spirv::step::AddResourceStep all;
  all.textures.resize(3);
  all.textures[0].handle = "t";
  all.textures[1].handle = "raw";
  all.textures[1].kind = dxp::sm6::ResourceKind::RawBuffer;
  all.textures[2].handle = "elements";
  all.textures[2].kind = dxp::sm6::ResourceKind::StructuredBuffer;
  all.textures[2].stride = 8;
  all.uavs.resize(1);
  all.uavs[0].handle = "u";
  all.uavs[0].kind = dxp::sm6::ResourceKind::Texture2DArray;
  all.uavs[0].format = "Rg16f";
  all.uavs[0].globally_coherent = true;
  all.samplers.push_back({.handle = "s"});
  all.inputs = {{.handle = "i", .built_in = "FragCoord"}};
  all.outputs = {{.handle = "o", .built_in = "SampleMask"}};
  const std::string outcome = prepare(kPixel, all);
  Check(outcome == "added 1 texture, 1 raw resource, 1 structured resource, 1 sampler, 1 uav, 1 input and 1 output", "the outcome of the step lists all kinds: " + outcome);
  const auto& uav = ctx.resources["u"];
  Check(uav.writable && uav.globally_coherent, "the context has what a write to the UAV needs: coherence");
  Check(!ctx.resources["t"].writable && ctx.resources["elements"].storage == SpvStorageClassStorageBuffer && ctx.resources["o"].path == std::vector<uint32_t>{0}, "the context has what an access needs: storage class, path");
}

void CheckLocations() {
  // The pixel shader has a vec4 input and a vec4 output at location 0, and
  // another output at location 4.
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(kPixel, version);
    const Patched patched = Add(Adds("    inputs: [{handle: uv, location: 3, vector_size: 2}, {handle: z, location: 3, component: 2, vector_size: 1}, {handle: id, location: 5, comp_type: U32, vector_size: 1}, {handle: whole, location: 6}, {handle: rest, "
                                     "location: 7, component: 1}]\n    outputs: [{handle: target, location: 1}, {handle: ids, location: 2, comp_type: U32}]\n")
                                    + Stores({"target", "ids"}),
                                module, "locations",
                                {"OpDecorate %uv Location 3", "OpDecorate %z Location 3", "OpDecorate %z Component 2", "OpDecorate %id Location 5", "OpDecorate %id Flat", "%uv = OpVariable %_ptr_Input_v2float Input", "%z = OpVariable %_ptr_Input_float Input",
                                 "%id = OpVariable %_ptr_Input_uint Input", "%whole = OpVariable %_ptr_Input_v4float Input", "%rest = OpVariable %_ptr_Input_v3float Input", "%target = OpVariable %_ptr_Output_v4float Output",
                                 "%ids = OpVariable %_ptr_Output_v4uint Output"});
    Check(Count(patched.text, " Flat\n") == 1 && Count(patched.text, " Component ") == 2, "only the integer input is Flat, and only two inputs have a Component");
    CheckNeeds(patched.report, {}, "locations");
    const auto& id = patched.report.new_bindings.at("id");
    Check(id.register_index == 5 && id.type.element_type == ComponentType::U32 && id.type.vector_width == 1U, "new_bindings has the location, type and width");
  }
  struct Mode {
    const char* name;
    std::vector<std::string> decorations;
  };
  for (const Mode& mode : {Mode{"constant", {"Flat"}}, Mode{"linear", {}}, Mode{"linear_centroid", {"Centroid"}}, Mode{"linear_noperspective", {"NoPerspective"}}, Mode{"linear_noperspective_centroid", {"NoPerspective", "Centroid"}},
                           Mode{"linear_sample", {"Sample"}}, Mode{"linear_noperspective_sample", {"NoPerspective", "Sample"}}}) {
    std::vector<std::string> lines;
    for (const auto& decoration : mode.decorations) lines.push_back("OpDecorate %it " + decoration);
    const std::string recipe = Adds(std::format("    inputs: [{{handle: it, location: 1, interp_mode: {}}}]\n", mode.name));
    const Patched patched = Add(recipe, Assemble(kPixel, SPV_ENV_UNIVERSAL_1_0), mode.name, lines);
    Check(Count(patched.text, "OpDecorate %it ") == mode.decorations.size() + 1, std::string(mode.name) + " has no other decoration");
    CheckNeeds(patched.report, std::string(mode.name).ends_with("sample") ? Names{"SampleRateShading"} : Names{}, mode.name);
    // Adding the same input again reuses it, another interp_mode is an error.
    const std::string later = "  - kind: add_resource\n    name: later\n    inputs: [{handle: b, location: 1, interp_mode: ";
    Check(Count(Add(recipe + later + mode.name + "}]\n", Assemble(kPixel), mode.name).text, " Location 1\n") == 1, std::string(mode.name) + ": the input is there once");
    CheckError(recipe + later + (std::string(mode.name) == "constant" ? "linear" : "constant") + "}]\n", Assemble(kPixel), "'b': location 1 is taken with another interp_mode");
  }

  const Bytes module = Assemble(kPixel);
  const Bytes vertex = Assemble(kVertex);
  Add(Adds("    inputs: [{handle: a, location: 2, comp_type: I32}]\n    outputs: [{handle: b, location: 2, comp_type: I32}]\n") + Stores({"b"}), vertex, "locations of a vertex shader", {"OpDecorate %a Location 2", "OpDecorate %b Location 2"});
  const auto fails = [&](const std::string& yaml, std::string_view message) { CheckError(Adds("    " + yaml + "\n"), module, message); };
  fails("inputs: [{handle: a, location: 1, comp_type: F16}]", "'a': comp_type must be F32, U32 or I32");
  for (const char* wrong : {"component: 4", "vector_size: 0", "vector_size: 5", "component: 2, vector_size: 3"}) {
    fails(std::format("inputs: [{{handle: a, location: 1, {}}}]", wrong), "'a': component and vector_size don't fit into the 4 components of a location");
  }
  for (const char* mode : {"undefined", "invalid"}) fails(std::format("inputs: [{{handle: a, location: 1, interp_mode: {}}}]", mode), "'a': this interp_mode can't be added");
  fails("inputs: [{handle: a, location: 1, comp_type: U32, interp_mode: linear}]", "'a': integers aren't interpolated: interp_mode must be constant");
  fails("inputs: [{handle: a, location: 0, comp_type: U32}]", "'a': location 0 is taken: from component 0 on it is F32x4");
  fails("inputs: [{handle: a, location: 0, component: 3}]", "'a': location 0 is taken: from component 0 on it is F32x4");
  fails("inputs: [{handle: a, location: 0, interp_mode: constant}]", "'a': location 0 is taken with another interp_mode");
  fails("outputs: [{handle: a, location: 1, vector_size: 2}, {handle: b, location: 1, component: 2, comp_type: U32}]", "'b': location 1 can only have outputs of one type: from component 0 on it is F32x2");
  CheckError(Adds("    inputs: [{handle: a, location: 1, interp_mode: linear}]\n"), vertex, "'a': only the inputs of a pixel shader have an interp_mode");
  CheckError(Adds("    inputs: [{handle: a, location: 1}]\n"), Assemble(kCompute), "'a': a location can be added to vertex and pixel shaders only");

  // Reads an added location and one that the shader has.
  const std::string rule = kSum + "      emit: [{opcode: FMul, operands: [{handle: own}, {handle: more}], replace_captured: sum}]\n";
  const std::string wanted = Added("%m = OpLoad %vec4 %more\n%all = OpFMul %vec4 %input %m\nOpStore %out %all\n", "%more = OpVariable %in_pointer Input\n", "OpDecorate %more Location 2\n", " %more");
  CheckSame(Additions("    inputs: [{handle: own, location: 0}, {handle: more, location: 2}]\n", rule), module, Assemble(wanted), "an input at a location", {}, 1, 1);

  // Members of a block, elements of an array and columns of a matrix have
  // locations of their own: 2 (xy), 3 to 4, 5 to 6, 9 (zw).
  const std::string block = Added("OpStore %out %color\n", R"(%pair = OpTypeArray %vec3 %n2
%mat = OpTypeMatrix %vec4 2
%varyings = OpTypeStruct %vec2 %pair %mat %vec2
%varyings_pointer = OpTypePointer Input %varyings
%block = OpVariable %varyings_pointer Input
)",
                                  "OpDecorate %varyings Block\nOpMemberDecorate %varyings 0 Location 2\nOpMemberDecorate %varyings 1 Location 3\nOpMemberDecorate %varyings 2 Location 5\nOpMemberDecorate %varyings 3 Location 9\nOpMemberDecorate %varyings 3 Component 2\n",
                                  " %block");
  const Bytes blocks = Assemble(block);
  CheckValid(blocks, "a block of inputs");
  for (const auto& [place, type] : {std::pair("location: 2, vector_size: 4", "location 2 is taken: from component 0 on it is F32x2"), {"location: 4, vector_size: 4", "location 4 is taken: from component 0 on it is F32x3"}, {"location: 6, comp_type: U32", "location 6 is taken: from component 0 on it is F32x4"}, {"location: 9, component: 3", "location 9 is taken: from component 2 on it is F32x2"}}) {
    CheckError(Adds(std::format("    inputs: [{{handle: a, {}}}]\n", place)), blocks, type);
  }
  for (const char* free : {"location: 1", "location: 2, component: 2", "location: 4, component: 3", "location: 7", "location: 9, vector_size: 2"}) {
    const std::string what = std::string("a free place beside a block: ") + free;
    Check(Count(Add(Adds(std::format("    inputs: [{{handle: a, {}}}]\n", free)), blocks, what).text, "%a = OpVariable") == 1, what);
  }
  CheckBroken(Adds("    textures: [{handle: t}, {handle: raw, kind: RawBuffer}]\n    inputs: [{handle: a, location: 6}, {handle: b, built_in: SampleMask}, {handle: c, location: 7}]\n    outputs: [{handle: d, built_in: FragDepth}]\n") + Stores({"d"}), blocks);
  const std::string column = kSum + "      emit: [{opcode: FMul, operands: [{capture: sum}, {handle: column}], replace_captured: sum}]\n";
  const std::string column_wanted = "%column_pointer = OpAccessChain %in_pointer %block %n2 %n1\n%column = OpLoad %vec4 %column_pointer\n%all = OpFMul %vec4 %color %column\nOpStore %out %all\n";
  CheckSame(Additions("    inputs: [{handle: column, location: 6}]\n", column), blocks, Assemble(Replaced(block, "OpStore %out %color\n", column_wanted)), "a column of a matrix in a block", {}, 1, 1);
}

// ── Compilers, declarations ─────────────────────────────────────────────────

const std::string kEverything = R"(    textures: [{handle: luma_t, set: 7, kind: TextureCubeArray}, {handle: luma_raw, set: 7, kind: RawBuffer, element_type: U32}, {handle: luma_low, set: 0}, {handle: luma_high, set: 0, reverse_bind: true}]
    uavs: [{handle: luma_u, set: 7, format: R11fG11fB10f, globally_coherent: true}, {handle: luma_elements, set: 7, kind: StructuredBuffer, stride: 32}]
    samplers: [{handle: luma_s, set: 7, reverse_bind: true}]
    inputs: [{handle: luma_position, built_in: FragCoord}, {handle: luma_primitive, built_in: PrimitiveId}, {handle: luma_mask, built_in: SampleMask}, {handle: luma_extra, location: 14, interp_mode: linear_centroid}]
)";

const std::string kEverythingOutputs = "    outputs: [{handle: luma_depth, built_in: FragDepth}, {handle: luma_target, location: 6, comp_type: U32, vector_size: 2}]\n";

void CheckCompilers(const std::filesystem::path& folder) {
  for (const char* file : {"dxc_1", "dxc_2", "dxc_3", "glslang_1", "glslang_2", "glslang_3", "dxvk2_1", "dxvk3_1", "dxvk3_2", "dxvk3_3"}) {
    const std::string text = ReadText(folder / (std::string(file) + ".spvasm"));
    const char minor = text[text.find("Version: 1.") + 11];
    const Bytes module = Assemble(text, minor == '6' ? SPV_ENV_UNIVERSAL_1_6 : minor == '0' ? SPV_ENV_UNIVERSAL_1_0
                                                                                            : SPV_ENV_UNIVERSAL_1_3);
    const Patched patched = Add(Adds(kEverything + kEverythingOutputs) + Stores({"luma_depth", "luma_target"}), module, file, {}, {}, "Store");
    if (patched.text.empty()) continue;
    Check(patched.report.new_bindings.size() == 13, std::string(file) + ": new_bindings has all 13 resources");
    // The shader's own outputs must keep their values.
    if (std::string(file) == "dxvk2_1") continue;
    const auto before = ShaderProgram::FromBytes(module);
    const auto after = ShaderProgram::FromBytes(patched.report.output_bytes);
    for (uint32_t seed = 1; seed <= 4; ++seed) {
      auto old = Interpreter(*before, seed).Run();
      auto drawn = Interpreter(*after, seed).Run();
      for (const auto& [id, value] : old) {
        std::vector<double> a;
        std::vector<double> b;
        Flatten(value, a);
        Flatten(drawn[id], b);
        Check(std::ranges::equal(a, b, IsClose), std::string(file) + ": the shader's own outputs keep their values");
      }
    }
  }
}

void CheckDeclarations() {
  const auto recipe = Recipe::ParseFromText(Adds(R"(    textures: [{handle: a, kind: StructuredBuffer, stride: 24, set: 3, binding: 4}, {handle: b, kind: Texture2DMS, element_type: U32, set: luma_set}]
    uavs: [{handle: c, format: Rg16f, binding: slot, meta: {role: history}}, {handle: d, kind: RawBuffer, element_type: U32, reverse_bind: true}]
    samplers: [{handle: s}]
    inputs: [{handle: i, built_in: FragCoord}]
    outputs: [{handle: o, location: 1}]
)"));
  if (!recipe) return Check(false, recipe.error());
  const auto declared = recipe->GetDeclaredResources();
  if (declared.size() != 5) return Check(false, std::format("5 descriptors are declared, not {}", declared.size()));
  Check(declared[0].binding_class == BindingClass::StructuredResource && declared[0].type.structure_stride == 24U && declared[0].register_index == 4U && declared[0].space == 3U, "a structured buffer is declared");
  Check(declared[1].binding_class == BindingClass::Texture && declared[1].type.dimension == dxp::ResourceDimension::Texture2DMS && declared[1].type.element_type == ComponentType::U32 && !declared[1].register_index && !declared[1].space, "a texture without a binding is declared");
  Check(declared[2].binding_class == BindingClass::TextureUav && declared[2].type.format == "Rg16f" && declared[2].type.vector_width == 2U && !declared[2].register_index && declared[2].meta && declared[2].meta->Find("role") != nullptr, "a UAV is declared");
  Check(declared[3].binding_class == BindingClass::RawResource && declared[3].type.dimension == dxp::ResourceDimension::RawBuffer && !declared[3].register_index, "a raw buffer is declared");
  Check(declared[4].binding_class == BindingClass::Sampler, "a sampler is declared");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_declarations_test <folder of the test modules>\n";
    return 1;
  }
  CheckKinds();
  CheckReads();
  CheckFormats();
  CheckCoherence(argv[1]);
  CheckBuffers();
  CheckBindings();
  CheckBuiltIns();
  CheckReuse();
  CheckLocations();
  CheckCompilers(argv[1]);
  CheckDeclarations();
  if (failures == 0) std::cout << "spirv_declarations_test passed\n";
  return failures == 0 ? 0 : 1;
}
