// Image test for dxp::spirv recipes: reads, writes, atomics and queries.
//
// Each patched module must do the same as a module written by hand. The
// interpreter gives every access of an image its own values, so a wrong operand
// shows.

#include <format>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

/// @brief An emitted instruction on the added image `t` and sampler `s`, and
/// the same instruction written by hand.
struct Case {
  std::string name;
  std::string kind;    ///< The YAML of the image, after `kind: `.
  std::string emit;    ///< The opcode and the operands.
  std::string type;    ///< The operands of OpTypeImage.
  std::string wanted;  ///< The expected instruction, whose result is %x.
  char result = 'f';   ///< Component type of the result: `f`, `i` or `u`. `-` for a write.
  uint32_t width = 4;  ///< Components of the result.
  std::string capabilities;
};

const std::string kUv = "{capture: sum, components: xy}";
const std::string kUvw = "{capture: sum, components: xyz}";
const std::string kX = "{capture: sum, components: x}";
const std::string kW = "{capture: sum, components: w}";
std::string Whole(const std::string& components) { return "{opcode: ConvertFToS, result_component_type: I32, operands: [{capture: sum, components: " + components + "}]}"; }
std::string With(const std::string& operand, const std::string& value) { return ", {image_operand: " + operand + ", " + value + "}"; }

const std::string kTexture = "{handle: t}, {handle: s}, ";
const std::string k2D = "%float 2D 0 0 0 1 Unknown";
const std::string kMs = "%float 2D 0 0 1 1 Unknown";
const std::string kBias = With("Bias", "constant: -1.5");
const std::string kGrad = With("Grad", "constant: [0.5, 2]") + With("Grad", "capture: sum, components: zw");

std::vector<Case> Cases() {
  return {
      // Implicit level of detail.
      {"sample", "Texture2D", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUv + "]", k2D, "OpImageSampleImplicitLod %vec4 %ts %uv"},
      {"sample 1D", "Texture1D", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kX + "]", "%float 1D 0 0 0 1 Unknown", "OpImageSampleImplicitLod %vec4 %ts %u", 'f', 4, "Sampled1D"},
      {"sample 1D array", "Texture1DArray", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUv + "]", "%float 1D 0 1 0 1 Unknown", "OpImageSampleImplicitLod %vec4 %ts %uv", 'f', 4, "Sampled1D"},
      {"sample cube array", "TextureCubeArray", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + "{capture: sum}]", "%float Cube 0 1 0 1 Unknown", "OpImageSampleImplicitLod %vec4 %ts %color", 'f', 4, "SampledCubeArray"},
      {"sample bias", "Texture2D", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUv + kBias + "]", k2D, "OpImageSampleImplicitLod %vec4 %ts %uv Bias %m1_5"},
      {"sample offset", "Texture2D", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUv + With("ConstOffset", "constant: [1, -2]") + "]", k2D, "OpImageSampleImplicitLod %vec4 %ts %uv ConstOffset %offset2"},
      {"sample clamp", "Texture2D", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUv + With("MinLod", "capture: sum, components: w") + "]", k2D, "OpImageSampleImplicitLod %vec4 %ts %uv MinLod %w", 'f', 4, "MinLod"},
      // The image operands of the recipe are not in the order that the
      // instruction needs.
      {"sample all", "Texture2DArray", "opcode: ImageSampleImplicitLod, operands: [" + kTexture + kUvw + With("MinLod", "constant: 0.5") + With("ConstOffset", "constant: [1, -2]") + kBias + "]", "%float 2D 0 1 0 1 Unknown", "OpImageSampleImplicitLod %vec4 %ts %uvw Bias|ConstOffset|MinLod %m1_5 %offset2 %half", 'f', 4, "MinLod"},
      // Explicit level of detail.
      {"sample level", "Texture3D", "opcode: ImageSampleExplicitLod, operands: [" + kTexture + kUvw + ", {capture: sum, components: w}]", "%float 3D 0 0 0 1 Unknown", "OpImageSampleExplicitLod %vec4 %ts %uvw Lod %w"},
      {"sample level by its name", "TextureCube", "opcode: ImageSampleExplicitLod, operands: [" + kTexture + kUvw + With("Lod", "constant: 2") + "]", "%float Cube 0 0 0 1 Unknown", "OpImageSampleExplicitLod %vec4 %ts %uvw Lod %f2"},
      {"sample level offset", "Texture3D", "opcode: ImageSampleExplicitLod, operands: [" + kTexture + kUvw + ", {constant: 2}" + With("ConstOffset", "constant: [1, -2, 3]") + "]", "%float 3D 0 0 0 1 Unknown", "OpImageSampleExplicitLod %vec4 %ts %uvw Lod|ConstOffset %f2 %offset3"},
      {"sample grad", "Texture2D", "opcode: ImageSampleExplicitLod, operands: [" + kTexture + kUv + kGrad + "]", k2D, "OpImageSampleExplicitLod %vec4 %ts %uv Grad %dx %zw"},
      {"sample grad of an array", "Texture2DArray", "opcode: ImageSampleExplicitLod, operands: [" + kTexture + kUvw + kGrad + With("ConstOffset", "constant: [1, -2]") + With("MinLod", "constant: 0.5") + "]", "%float 2D 0 1 0 1 Unknown", "OpImageSampleExplicitLod %vec4 %ts %uvw Grad|ConstOffset|MinLod %dx %zw %offset2 %half", 'f', 4, "MinLod"},
      // Comparisons.
      {"compare", "Texture2D", "opcode: ImageSampleDrefImplicitLod, operands: [" + kTexture + kUv + ", " + kW + "]", k2D, "OpImageSampleDrefImplicitLod %float %ts %uv %w", 'f', 1},
      {"compare bias", "Texture2DArray", "opcode: ImageSampleDrefImplicitLod, operands: [" + kTexture + kUvw + ", {constant: 0.5}" + kBias + "]", "%float 2D 0 1 0 1 Unknown", "OpImageSampleDrefImplicitLod %float %ts %uvw %half Bias %m1_5", 'f', 1},
      {"compare level 0", "TextureCube", "opcode: ImageSampleDrefExplicitLod, operands: [" + kTexture + kUvw + ", " + kW + ", {constant: 0}]", "%float Cube 0 0 0 1 Unknown", "OpImageSampleDrefExplicitLod %float %ts %uvw %w Lod %f0", 'f', 1},
      {"compare grad", "Texture2D", "opcode: ImageSampleDrefExplicitLod, operands: [" + kTexture + kUv + ", " + kW + kGrad + "]", k2D, "OpImageSampleDrefExplicitLod %float %ts %uv %w Grad %dx %zw", 'f', 1},
      // Gathers.
      {"gather", "Texture2D", "opcode: ImageGather, operands: [" + kTexture + kUv + ", {constant: 2}]", k2D, "OpImageGather %vec4 %ts %uv %n2"},
      {"gather integers", "Texture2D, element_type: U32", "opcode: ImageGather, operands: [" + kTexture + kUv + ", {constant: 0}]", "%uint 2D 0 0 0 1 Unknown", "OpImageGather %uvec4 %ts %uv %n0", 'u'},
      {"gather offset", "Texture2D", "opcode: ImageGather, operands: [" + kTexture + kUv + ", {constant: 1}" + With("ConstOffset", "constant: [1, -2]") + "]", k2D, "OpImageGather %vec4 %ts %uv %n1 ConstOffset %offset2"},
      {"gather moving offset", "Texture2D", "opcode: ImageGather, operands: [" + kTexture + kUv + ", {constant: 1}, {image_operand: Offset, opcode: ConvertFToS, result_component_type: I32, operands: [{capture: sum, components: zw}]}]", k2D, "OpImageGather %vec4 %ts %uv %n1 Offset %izw", 'f', 4, "ImageGatherExtended"},
      {"gather compare", "TextureCubeArray", "opcode: ImageDrefGather, operands: [" + kTexture + "{capture: sum}, " + kW + "]", "%float Cube 0 1 0 1 Unknown", "OpImageDrefGather %vec4 %ts %color %w", 'f', 4, "SampledCubeArray"},
      {"gather compare offset", "Texture2D", "opcode: ImageDrefGather, operands: [" + kTexture + kUv + ", " + kW + With("ConstOffset", "constant: [1, -2]") + "]", k2D, "OpImageDrefGather %vec4 %ts %uv %w ConstOffset %offset2"},
      // Without a sampler.
      {"fetch", "Texture2D", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("xy") + ", {constant: 1}]", k2D, "OpImageFetch %vec4 %t %iuv Lod %n1"},
      {"fetch level 0", "Texture2DArray", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("xyz") + "]", "%float 2D 0 1 0 1 Unknown", "OpImageFetch %vec4 %t %iuvw"},
      {"fetch offset", "Texture2D, element_type: I32", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("xy") + With("ConstOffset", "constant: [1, -2]") + With("Lod", "constant: 1") + "]", "%int 2D 0 0 0 1 Unknown", "OpImageFetch %ivec4 %t %iuv Lod|ConstOffset %n1 %offset2", 'i'},
      {"fetch sample", "Texture2DMS", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("xy") + With("Sample", "constant: 3") + "]", kMs, "OpImageFetch %vec4 %t %iuv Sample %n3"},
      {"fetch sample offset", "Texture2DMSArray", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("xyz") + With("Sample", "constant: 3") + With("ConstOffset", "constant: [1, -2]") + "]", "%float 2D 0 1 1 1 Unknown", "OpImageFetch %vec4 %t %iuvw ConstOffset|Sample %offset2 %n3"},
      {"fetch buffer", "TypedBuffer, element_type: U32", "opcode: ImageFetch, operands: [{handle: t}, " + Whole("x") + "]", "%uint Buffer 0 0 0 1 Unknown", "OpImageFetch %uvec4 %t %iu", 'u', 4, "SampledBuffer"},
      // Queries.
      {"size", "Texture2D", "opcode: ImageQuerySizeLod, operands: [{handle: t}, {constant: 1}]", k2D, "OpImageQuerySizeLod %uvec2 %t %n1", 'u', 2, "ImageQuery"},
      {"size of a cube array", "TextureCubeArray", "opcode: ImageQuerySizeLod, operands: [{handle: t}, " + Whole("w") + "]", "%float Cube 0 1 0 1 Unknown", "OpImageQuerySizeLod %uvec3 %t %iw", 'u', 3, "ImageQuery\nOpCapability SampledCubeArray"},
      {"size of a 1D texture", "Texture1D", "opcode: ImageQuerySizeLod, operands: [{handle: t}, {constant: 0}]", "%float 1D 0 0 0 1 Unknown", "OpImageQuerySizeLod %uint %t %n0", 'u', 1, "ImageQuery\nOpCapability Sampled1D"},
      {"size with samples", "Texture2DMSArray", "opcode: ImageQuerySize, operands: [{handle: t}]", "%float 2D 0 1 1 1 Unknown", "OpImageQuerySize %uvec3 %t", 'u', 3, "ImageQuery"},
      {"size of a buffer", "TypedBuffer", "opcode: ImageQuerySize, operands: [{handle: t}]", "%float Buffer 0 0 0 1 Unknown", "OpImageQuerySize %uint %t", 'u', 1, "ImageQuery\nOpCapability SampledBuffer"},
      {"levels", "Texture3D", "opcode: ImageQueryLevels, operands: [{handle: t}]", "%float 3D 0 0 0 1 Unknown", "OpImageQueryLevels %uint %t", 'u', 1, "ImageQuery"},
      {"samples", "Texture2DMS", "opcode: ImageQuerySamples, operands: [{handle: t}]", kMs, "OpImageQuerySamples %uint %t", 'u', 1, "ImageQuery"},
      {"level of a sample", "Texture2DArray", "opcode: ImageQueryLod, operands: [" + kTexture + kUv + "]", "%float 2D 0 1 0 1 Unknown", "OpImageQueryLod %vec2 %ts %uv", 'f', 2, "ImageQuery"},
  };
}

/// @brief The cases where `t` is a UAV.
std::vector<Case> StorageCases() {
  const std::string write = "opcode: ImageWrite, operands: [{handle: t}, ";
  return {
      {"read", "Texture2D, format: Rgba16f", "opcode: ImageRead, operands: [{handle: t}, " + Whole("xy") + "]", "%float 2D 0 0 0 2 Rgba16f", "OpImageRead %vec4 %t %iuv"},
      {"read without a format", "Texture3D, format: Unknown, element_type: U32", "opcode: ImageRead, operands: [{handle: t}, " + Whole("xyz") + "]", "%uint 3D 0 0 0 2 Unknown", "OpImageRead %uvec4 %t %iuvw", 'u', 4, "StorageImageReadWithoutFormat"},
      {"read a buffer", "TypedBuffer, format: R32i, element_type: I32", "opcode: ImageRead, operands: [{handle: t}, " + Whole("x") + "]", "%int Buffer 0 0 0 2 R32i", "OpImageRead %ivec4 %t %iu", 'i', 4, "ImageBuffer"},
      {"read a sample", "Texture2DMS, format: R32f", "opcode: ImageRead, operands: [{handle: t}, " + Whole("xy") + With("Sample", "constant: 2") + "]", "%float 2D 0 0 1 2 R32f", "OpImageRead %vec4 %t %iuv Sample %n2", 'f', 4, "StorageImageMultisample"},
      {"write", "Texture2D, format: Rgba16f", write + Whole("xy") + ", {capture: sum}]", "%float 2D 0 0 0 2 Rgba16f", "OpImageWrite %t %iuv %color", '-'},
      {"write one number to all", "Texture2DArray, format: Rgba8", write + Whole("xyz") + ", {constant: 0.5}]", "%float 2D 0 1 0 2 Rgba8", "OpImageWrite %t %iuvw %half4", '-'},
      {"write two numbers", "Texture2D, format: Rg16f", write + Whole("xy") + ", " + kUv + "]", "%float 2D 0 0 0 2 Rg16f", "OpImageWrite %t %iuv %uv", '-', 4, "StorageImageExtendedFormats"},
      {"write one number", "Texture1D, format: R32f", write + Whole("x") + ", " + kW + "]", "%float 1D 0 0 0 2 R32f", "OpImageWrite %t %iu %w", '-', 4, "Image1D"},
      {"write more than there is", "Texture2D, format: R32f", write + Whole("xy") + ", {capture: sum}]", "%float 2D 0 0 0 2 R32f", "OpImageWrite %t %iuv %color", '-'},
      {"write without a format", "Texture2D, format: Unknown", write + Whole("xy") + ", {capture: sum}]", "%float 2D 0 0 0 2 Unknown", "OpImageWrite %t %iuv %color", '-', 4, "StorageImageWriteWithoutFormat"},
      {"write a sample", "Texture2DMSArray, format: R32f", write + Whole("xyz") + ", " + kW + With("Sample", "constant: 1") + "]", "%float 2D 0 1 1 2 R32f", "OpImageWrite %t %iuvw %w Sample %n1", '-', 4, "StorageImageMultisample\nOpCapability ImageMSArray"},
      {"size of a UAV", "Texture3D, format: R32f", "opcode: ImageQuerySize, operands: [{handle: t}]", "%float 3D 0 0 0 2 R32f", "OpImageQuerySize %uvec3 %t", 'u', 3, "ImageQuery"},
      {"exchange floats", "Texture2D, format: R32f", "opcode: AtomicExchange, operands: [{handle: t}, " + Whole("xy") + ", " + kW + "]", "%float 2D 0 0 0 2 R32f", "OpAtomicExchange %float %texel %one %none %w", 'f', 1},
      {"add", "Texture2DArray, format: R32ui, element_type: U32", "opcode: AtomicIAdd, operands: [{handle: t}, " + Whole("xyz") + ", {constant: 4}]", "%uint 2D 0 1 0 2 R32ui", "OpAtomicIAdd %uint %texel %one %none %four", 'u', 1},
      {"signed max", "TypedBuffer, format: R32i, element_type: I32", "opcode: AtomicSMax, operands: [{handle: t}, " + Whole("x") + ", {constant: 4}]", "%int Buffer 0 0 0 2 R32i", "OpAtomicSMax %int %texel %one %none %ifour", 'i', 1, "ImageBuffer"},
      {"compare exchange", "Texture2D, format: R32ui, element_type: U32", "opcode: AtomicCompareExchange, operands: [{handle: t}, " + Whole("xy") + ", {constant: 4}, {constant: 1}]", "%uint 2D 0 0 0 2 R32ui", "OpAtomicCompareExchange %uint %texel %one %none %none %four %one", 'u', 1},
      {"add to a sample", "Texture2DMS, format: R32ui, element_type: U32", "opcode: AtomicIAdd, operands: [{handle: t}, " + Whole("xy") + ", {constant: 4}" + With("Sample", "constant: 2") + "]", "%uint 2D 0 0 1 2 R32ui", "OpAtomicIAdd %uint %texel %one %none %four", 'u', 1, "StorageImageMultisample"},
  };
}

/// @brief Builds the lists that add `t` and `s`.
std::string Image(const std::string& kind, bool storage) {
  return std::format("    {}: [{{handle: t, set: 3, binding: 1, kind: {}{}}}]\n    samplers: [{{handle: s, set: 3, binding: 2}}]\n", storage ? "uavs" : "textures", kind, kind.contains("element_type") ? "" : ", element_type: F32");
}

/// @brief Builds an emit that replaces the color with the result, converted to
/// floats.
std::string Uses(const Case& test) {
  const std::string emit = "      emit:\n        - {" + std::string(test.result == '-' ? "" : "name: x, ") + test.emit + "}\n";
  if (test.result == '-') return emit;
  std::string value = "{capture: x}";
  if (test.result != 'f') value = std::string("{opcode: Convert") + (test.result == 'u' ? "U" : "S") + "ToF, result_component_type: F32, operands: [{capture: x}]}";
  if (test.width > 1) {
    for (uint32_t i = test.width; i < 4; ++i) value += ", {constant: 1}";
    if (test.width < 4) return emit + "        - {opcode: CompositeConstruct, operands: [" + value + "], replace_captured: sum}\n";
  }
  // The multiplication also widens a single component to the whole color.
  return emit + "        - {opcode: FMul, operands: [" + value + ", {constant: 2}], replace_captured: sum}\n";
}

std::string Vector(char result, uint32_t width) {
  const std::string scalar = result == 'f' ? "float" : result == 'u' ? "uint"
                                                                     : "int";
  if (width == 1) return "%" + scalar;
  return "%" + std::string(result == 'f' ? "" : result == 'u' ? "u"
                                                              : "i")
         + "vec" + std::to_string(width);
}

/// @brief Builds the hand-written module that does what the recipe should do.
Bytes Wanted(const Case& test) {
  const bool samples = test.wanted.contains("%ts");
  const bool atomic = test.wanted.contains("%texel");
  std::string globals = R"(%uint = OpTypeInt 32 0
%uvec2 = OpTypeVector %uint 2
%uvec3 = OpTypeVector %uint 3
%uvec4 = OpTypeVector %uint 4
%ivec2 = OpTypeVector %int 2
%ivec3 = OpTypeVector %int 3
%ivec4 = OpTypeVector %int 4
%none = OpConstant %uint 0
%one = OpConstant %uint 1
%four = OpConstant %uint 4
%ifour = OpConstant %int 4
%nm2 = OpConstant %int -2
%m1_5 = OpConstant %float -1.5
%offset2 = OpConstantComposite %ivec2 %n1 %nm2
%offset3 = OpConstantComposite %ivec3 %n1 %nm2 %n3
%dx = OpConstantComposite %vec2 %half %f2
%half4 = OpConstantComposite %vec4 %half %half %half %half
%image = OpTypeImage )" + test.type
                        + R"(
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%t_variable = OpVariable %image_pointer UniformConstant
%s_variable = OpVariable %sampler_pointer UniformConstant
)";
  if (samples) globals += "%sampled = OpTypeSampledImage %image\n";
  if (atomic) globals += "%texel_pointer = OpTypePointer Image " + test.type.substr(0, test.type.find(' ')) + "\n";
  std::string body = R"(%u = OpCompositeExtract %float %color 0
%w = OpCompositeExtract %float %color 3
%uv = OpVectorShuffle %vec2 %color %color 0 1
%zw = OpVectorShuffle %vec2 %color %color 2 3
%uvw = OpVectorShuffle %vec3 %color %color 0 1 2
%iu = OpConvertFToS %int %u
%iw = OpConvertFToS %int %w
%iuv = OpConvertFToS %ivec2 %uv
%izw = OpConvertFToS %ivec2 %zw
%iuvw = OpConvertFToS %ivec3 %uvw
%t = OpLoad %image %t_variable
%s = OpLoad %sampler %s_variable
)";
  if (samples) body += "%ts = OpSampledImage %sampled %t %s\n";
  if (atomic) body += "%texel = OpImageTexelPointer %texel_pointer %t_variable " + std::string(test.emit.contains("xyz") ? "%iuvw" : test.emit.contains("xy") ? "%iuv"
                                                                                                                                                              : "%iu")
                      + (test.emit.contains("Sample") ? " %n2\n" : " %n0\n");
  if (test.result == '-') return Assemble(WithCapability(Added(body + test.wanted + "\nOpStore %out %color\n", globals, "OpDecorate %t_variable DescriptorSet 3\nOpDecorate %t_variable Binding 1\nOpDecorate %s_variable DescriptorSet 3\nOpDecorate %s_variable Binding 2\n"), test.capabilities.empty() ? "Shader" : test.capabilities));
  body += "%x = " + test.wanted + "\n";
  std::string value = "%x";
  if (test.result != 'f') {
    body += std::string("%floats = OpConvert") + (test.result == 'u' ? "U" : "S") + "ToF " + Vector('f', test.width) + " %x\n";
    value = "%floats";
  }
  if (test.width == 4) {
    body += "%all = OpVectorTimesScalar %vec4 " + value + " %f2\n";
  } else if (test.width == 1) {
    body += "%twice = OpFMul %float " + value + " %f2\n%all = OpCompositeConstruct %vec4 %twice %twice %twice %twice\n";
  } else {
    body += "%all = OpCompositeConstruct %vec4 " + value + (test.width == 2 ? " %f1 %f1\n" : " %f1\n");
  }
  return Assemble(WithCapability(Added(body + "OpStore %out %all\n", globals, "OpDecorate %t_variable DescriptorSet 3\nOpDecorate %t_variable Binding 1\nOpDecorate %s_variable DescriptorSet 3\nOpDecorate %s_variable Binding 2\n"), test.capabilities.empty() ? "Shader" : test.capabilities));
}

/// @brief Runs all cases. Wanted() can declare Shader twice, which the
/// specification allows.
void TestCases() {
  for (const bool storage : {false, true}) {
    for (const Case& test : storage ? StorageCases() : Cases()) {
      const Bytes wanted = Wanted(test);
      for (const spv_target_env version : kVersions) {
        const std::string recipe = Additions(Image(test.kind, storage), kSum + Uses(test));
        CheckDoes(recipe, Assemble(Module(Color("OpStore %out %color\n")), version), wanted, test.name);
      }
    }
  }
}

/// @brief Checks that a parameter keeps its role as an image operand in a
/// function, also when the call passes a constant without a component_type.
void TestPassed() {
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  // Names of cases, each with the constant that the call passes to the
  // function.
  const std::pair<std::string, std::string> passed[] = {{"sample bias", "constant: -1.5"}, {"sample offset", "constant: [1, -2]"}, {"sample all", "constant: 0.5"}, {"sample level by its name", "constant: 2"}, {"sample grad", "constant: [0.5, 2]"}};
  for (const auto& [name, constant] : passed) {
    const std::vector<Case> cases = Cases();
    Case test = *std::ranges::find(cases, name, &Case::name);
    const std::string function = "  - kind: declare_function\n    name: read\n    params: [sum, number]\n    return: {" + Replaced(test.emit, constant, "capture: number") + "}\n";
    test.emit = "function: read, operands: [{capture: sum}, {" + constant + "}]";
    CheckDoes(Additions(Image(test.kind, false), kSum + Uses(test), function), module, Wanted(test), name + " in a function that gets the number");
  }
}

// ── The shader's own images ─────────────────────────────────────────────────

const std::string kOwn = "{capture: tex}, {capture: tex}, ";
const std::string kAtReturn = "opcode: Return, entry_point: true";
std::string Own(const std::string& opcode, const std::string& resource, const std::string& more = "{capture: uv}") {
  return "opcode: " + opcode + ", capture: old, operands: [{resource: {" + resource + "}, capture: tex}, " + more + "]";
}

std::vector<OwnCase> OwnCases() {
  const std::string kArray = "opcode: ImageSampleExplicitLod, operands: [" + kOwn + "{capture: uv}, {constant: 2}], replace_captured: old";
  const std::string t0 = "set: 1, binding: 1";
  const std::string added = "    textures: [{handle: t, set: 9, binding: 1}]\n    samplers: [{handle: s, set: 9, binding: 2}]\n";
  return {
      {"DXC: another level", "resources_1", OwnRule(Own("ImageSampleImplicitLod", t0), "opcode: ImageSampleExplicitLod, operands: [" + kOwn + "{capture: uv}, {constant: 0.5}], replace_captured: old"), {{"%140 = OpImageSampleImplicitLod %v4float %139 %127 None", "%140 = OpImageSampleExplicitLod %v4float %139 %127 Lod %float_0_5"}}},
      {"DXC: a gather", "resources_1", OwnRule(Own("ImageSampleImplicitLod", t0), "opcode: ImageGather, operands: [" + kOwn + "{capture: uv}, {constant: 1}], replace_captured: old"), {{"%140 = OpImageSampleImplicitLod %v4float %139 %127 None", "%140 = OpImageGather %v4float %139 %127 %int_1"}}},
      {"DXC: a sample of a fetch", "resources_1", OwnRule(Own("ImageFetch", "set: 1, binding: 3"), "opcode: ImageFetch, operands: [{capture: tex}, {capture: uv}, {image_operand: Sample, constant: 1}], replace_captured: old"), {{"%153 %152 Sample %int_0", "%153 %152 Sample %int_1"}}},
      {"glslang: a combined image with a bias", "resources_3", OwnRule(Own("ImageSampleImplicitLod", "binding: 0"), "opcode: ImageSampleImplicitLod, operands: [" + kOwn + "{capture: uv}, {image_operand: Bias, constant: 2}], replace_captured: old"), {{"OpImageSampleImplicitLod %v4float %14 %18", "OpImageSampleImplicitLod %v4float %14 %18 Bias %float_2"}}},
      {"glslang: the image of a combined one", "resources_3", OwnRule(Own("ImageSampleImplicitLod", "binding: 0", "{capture: uv}"), "opcode: ImageFetch, operands: [{capture: tex}, {opcode: ConvertFToS, result_component_type: I32, operands: [{capture: uv}]}, {constant: 0}], replace_captured: old"), {{"%19 = OpImageSampleImplicitLod %v4float %14 %18", "%x1 = OpImage %10 %14 %x2 = OpConvertFToS %v2int %18 %19 = OpImageFetch %v4float %x1 %x2 Lod %int_0"}}},
      {"glslang: a combined image with another sampler", "resources_3", OwnRule(Own("ImageSampleImplicitLod", "binding: 0"), "opcode: ImageSampleImplicitLod, operands: [{capture: tex}, {handle: s}, {capture: uv}], replace_captured: old"), {{"%19 = OpImageSampleImplicitLod %v4float %14 %18", "%x1 = OpImage %10 %14 %x3 = OpLoad %sampler %s %x2 = OpSampledImage %11 %x1 %x3 %19 = OpImageSampleImplicitLod %v4float %x2 %18"}, {"%main = OpFunction", "%sampler = OpTypeSampler %ps = OpTypePointer UniformConstant %sampler %s = OpVariable %ps UniformConstant %main = OpFunction"}, {"OpDecorate %color_texture Binding 0", "OpDecorate %color_texture Binding 0 OpDecorate %s DescriptorSet 9 OpDecorate %s Binding 2"}}},
      {"DXVK 2: an offset", "dxvk2_1", OwnRule("opcode: ImageSampleImplicitLod, capture: old, operands: [{capture: tex}, {capture: uv}]", "opcode: ImageSampleImplicitLod, operands: [" + kOwn + "{capture: uv, components: xy}, {image_operand: ConstOffset, constant: [1, 1]}], replace_captured: old"), {{"%97 = OpImageSampleImplicitLod %v4float %96 %52", "%97 = OpImageSampleImplicitLod %v4float %96 %52 ConstOffset %x1"}, {"%ps_main = OpFunction", "%x0 = OpConstant %int 1 %x1 = OpConstantComposite %v2int %x0 %x0 %ps_main = OpFunction"}}, {{"ConstOffset", "1"}}},
      {"DXVK 3: another level", "dxvk3_1", OwnRule("opcode: ImageSampleImplicitLod, capture: old, operands: [{capture: tex}, {capture: uv}]", "opcode: ImageSampleImplicitLod, operands: [" + kOwn + "{capture: uv}, {image_operand: Bias, constant: 2}], replace_captured: old"), {{"%47 = OpImageSampleImplicitLod %v4float %46 %44", "%47 = OpImageSampleImplicitLod %v4float %46 %44 Bias %x1"}, {"%main = OpFunction", "%x1 = OpConstant %float 2 %main = OpFunction"}}},
      // An element of an array, with an index that differs between invocations.
      {"DXC: an array", "access_1", OwnRule(Own("ImageSampleExplicitLod", "binding: 0"), kArray), {{"%82 %81 Lod %float_0", "%82 %81 Lod %x1"}, {"%25 NonUniform", "%25 NonUniform OpDecorate %82 NonUniform"}, {"%main = OpFunction", "%x1 = OpConstant %float 2 %main = OpFunction"}}, {{" NonUniform", "2"}, {"Lod %float_2", "1"}}},
      {"DXC: an array and the Vulkan memory model", "access_2", OwnRule(Own("ImageSampleExplicitLod", "binding: 0"), kArray), {{"%83 %82 Lod %float_0", "%83 %82 Lod %x1"}, {"%main = OpFunction", "%x1 = OpConstant %float 2 %main = OpFunction"}}, {{" NonUniform", "2"}, {"Lod %float_2", "1"}}},
      {"glslang: an array", "access_3", OwnRule(Own("ImageSampleExplicitLod", "binding: 0"), kArray), {{"%34 %39 Lod %float_0", "%34 %39 Lod %x1"}, {"%main = OpFunction", "%x1 = OpConstant %float 2 %main = OpFunction"}}, {{" NonUniform", "3"}, {"Lod %float_2", "1"}}},
      {"glslang: the pointer to one of an array", "access_3", OwnRule("opcode: ImageSampleExplicitLod, capture: old, operands: [{capture: tex}, {capture: uv}]", "opcode: ImageGather, operands: [" + kOwn + "{capture: uv}, {constant: 0}], replace_captured: old"), {{"OpImageSampleExplicitLod %v4float %34 %39 Lod %float_0", "OpImageGather %v4float %34 %39 %int_0"}}, {{" NonUniform", "3"}, {"OpImageGather", "1"}}},
      // UAVs.
      {"DXC: a coherent UAV", "access_1", OwnRule("opcode: ImageWrite, operands: [{resource: {binding: 15}, capture: tex}, {capture: at}]", "opcode: ImageWrite, operands: [{capture: tex}, {capture: at}, {constant: 0.125}]", "after"), {{"OpImageWrite %115 %79 %114 None", "OpImageWrite %115 %79 %114 None OpImageWrite %115 %79 %x1"}, {"%main = OpFunction", "%x1 = OpConstantComposite %v4float %float_0_125 %float_0_125 %float_0_125 %float_0_125 %main = OpFunction"}}, {{"OpImageWrite", "2"}}},
      {"DXC: a UAV and the Vulkan memory model", "access_2", OwnRule("opcode: ImageRead, capture: old, operands: [{resource: {binding: 15}, capture: tex}, {capture: at}]", "opcode: ImageRead, operands: [{capture: tex}, {opcode: IAdd, operands: [{capture: at}, {constant: 1}]}], replace_captured: old"), {{"%113 %112 None", "%113 %x1 None"}, {"%113 = OpLoad", "%x1 = OpIAdd %v2uint %112 %x2 %113 = OpLoad"}, {"%main = OpFunction", "%x2 = OpConstantComposite %v2uint %uint_1 %uint_1 %main = OpFunction"}}, {{" NonPrivateTexel", "1"}}},
      {"glslang: a coherent UAV", "access_3", OwnRule("opcode: ImageWrite, operands: [{resource: {binding: 5}, capture: tex}, {capture: at}]", "opcode: AtomicIAdd, operands: [{capture: tex}, {capture: at}, {constant: 4}]", "before"), {{"OpImageWrite %130", "%x1 = OpImageTexelPointer %x3 %counters %133 %uint_0 %x2 = OpAtomicIAdd %uint %x1 %uint_1 %uint_0 %uint_4 OpImageWrite %130"}, {"%main = OpFunction", "%x3 = OpTypePointer Image %uint %main = OpFunction"}}},
      {"glslang: a coherent UAV and the Vulkan memory model", "access_4", OwnRule("opcode: ImageWrite, operands: [{resource: {binding: 5}, capture: tex}, {capture: at}, {capture: value}]", "opcode: ImageWrite, operands: [{capture: tex}, {capture: at}, {opcode: IAdd, operands: [{capture: value}, {constant: 1}]}]", "after"), {{"OpImageWrite %131 %134 %142 MakeTexelAvailable|NonPrivateTexel|ZeroExtend %uint_5", "OpImageWrite %131 %134 %142 MakeTexelAvailable|NonPrivateTexel|ZeroExtend %uint_5 %x1 = OpIAdd %v4uint %142 %x2 OpImageWrite %131 %134 %x1 MakeTexelAvailable|NonPrivateTexel %uint_5"}, {"%main = OpFunction", "%x2 = OpConstantComposite %v4uint %uint_1 %uint_1 %uint_1 %uint_1 %main = OpFunction"}}, {{"MakeTexelAvailable|NonPrivateTexel", "2"}, {"OpImageWrite", "3"}, {"MakeTexelVisible|", "1"}}},
      {"DXC: a texel", "access_1", OwnRule("opcode: AtomicIAdd, operands: [{opcode: ImageTexelPointer, capture: texel, operands: [{resource: {binding: 16}}]}]", "opcode: AtomicUMax, operands: [{capture: texel}, {constant: 7}]", "after"), {{"%110 = OpAtomicIAdd %uint %109 %uint_1 %uint_0 %uint_1", "%110 = OpAtomicIAdd %uint %109 %uint_1 %uint_0 %uint_1 %x1 = OpAtomicUMax %uint %109 %uint_1 %uint_0 %uint_7"}}},
      {"DXC: a texel and the Vulkan memory model", "access_2", OwnRule("opcode: AtomicIAdd, operands: [{opcode: ImageTexelPointer, capture: texel, operands: [{resource: {binding: 16}}]}]", "opcode: AtomicExchange, operands: [{capture: texel}, {constant: 7}]", "after"), {{"%111 = OpAtomicIAdd %uint %110 %uint_5 %uint_0 %uint_1", "%111 = OpAtomicIAdd %uint %110 %uint_5 %uint_0 %uint_1 %x1 = OpAtomicExchange %uint %110 %uint_5 %uint_0 %uint_7"}}},
  };
}

// ── What can't be done ──────────────────────────────────────────────────────

/// @brief One image of each kind. The UAVs are named after their formats.
const std::string kAll = R"(    textures:
      - {handle: t, set: 3, binding: 1}
      - {handle: integers, set: 3, binding: 2, element_type: U32}
      - {handle: samples, set: 3, binding: 3, kind: Texture2DMS}
      - {handle: volume, set: 3, binding: 4, kind: Texture3D}
      - {handle: cube, set: 3, binding: 5, kind: TextureCube}
      - {handle: buffer, set: 3, binding: 6, kind: TypedBuffer}
      - {handle: raw, set: 3, binding: 7, kind: RawBuffer, element_type: U32}
    uavs:
      - {handle: rgba, set: 3, binding: 11, format: Rgba16f}
      - {handle: any, set: 3, binding: 12, format: Unknown}
      - {handle: rg, set: 3, binding: 13, format: Rg32f}
      - {handle: r, set: 3, binding: 14, format: R32f}
      - {handle: ui, set: 3, binding: 15, format: R32ui, element_type: U32}
      - {handle: ui8, set: 3, binding: 16, format: Rgba8ui, element_type: U32}
      - {handle: uisamples, set: 3, binding: 17, format: R32ui, element_type: U32, kind: Texture2DMS}
    samplers: [{handle: s, set: 3, binding: 31}]
)";

void TestErrors(const std::filesystem::path& folder) {
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  const auto fails = [&](const std::string& emit, const std::string& message, bool has_value = true) {
    CheckError(Additions(kAll, kSum + "      emit:\n        - {opcode: " + emit + (has_value ? ", name: x}\n        - {capture: x, components: xxxx, replace_captured: sum}\n" : "}\n")), module, message);
  };
  const std::string implicit = "ImageSampleImplicitLod, operands: [{handle: ";
  const std::string explicit_lod = "ImageSampleExplicitLod, operands: [{handle: ";
  const std::string at = "}, {handle: s}, " + kUv;
  // Operands that are wrong for any module.
  fails(explicit_lod + "t" + at + "]", "'ImageSampleExplicitLod' needs either a level or two operands Grad");
  fails(explicit_lod + "t" + at + ", {constant: 1}" + kGrad + "]", "'ImageSampleExplicitLod' needs either a level or two operands Grad");
  fails(explicit_lod + "t" + at + ", {constant: 1}" + With("Lod", "constant: 1") + "]", "'ImageSampleExplicitLod' has the same image_operand twice");
  fails(explicit_lod + "t" + at + With("Grad", "constant: 1") + "]", "'ImageSampleExplicitLod' needs two operands Grad, the changes from pixel to pixel in x and in y");
  fails(explicit_lod + "t" + at + ", {constant: 1}" + With("MinLod", "constant: 1") + "]", "'ImageSampleExplicitLod' can't have a MinLod with a level");
  fails(explicit_lod + "t" + at + With("Bias", "constant: 1") + "]", "'ImageSampleExplicitLod' can't have the image_operand of operand 3");
  fails(implicit + "t" + at + With("Lod", "constant: 1") + "]", "'ImageSampleImplicitLod' can't have the image_operand of operand 3");
  fails(implicit + "t" + at + With("Offset", "constant: 1") + "]", "'ImageSampleImplicitLod' can't have the image_operand of operand 3");
  fails(implicit + "t}, {handle: s}, {image_operand: Bias, constant: 1}, " + kUv + "]", "'ImageSampleImplicitLod' has its operands with an image_operand at the end");
  fails(implicit + "t" + at + ", {constant: 1}]", "'ImageSampleImplicitLod' has 3 operands, not 4");
  fails("ImageGather, operands: [{handle: t" + at + ", {constant: 1}" + With("ConstOffset", "constant: 1") + With("Offset", "constant: 1") + "]", "'ImageGather' has two offsets");
  fails("ImageFetch, operands: [{handle: t}, {constant: 1}" + With("Grad", "constant: 1") + "]", "'ImageFetch' can't have the image_operand of operand 2");
  fails("ImageQuerySize, operands: [{handle: samples}" + With("Sample", "constant: 1") + "]", "'ImageQuerySize' can't have the image_operand of operand 1");
  fails("FAdd, operands: [{capture: sum}" + With("Bias", "constant: 1") + "]", "'FAdd' has 2 operands, not 1");
  fails("RawBufferLoad, operands: [{handle: raw}, {constant: 0}" + With("Sample", "constant: 1") + "]", "'RawBufferLoad' can't have the image_operand of operand 2");
  fails("ImageWrite, operands: [{handle: rgba}, {constant: 1}, {constant: 1}]", "has no result");
  // Operands of the wrong kind or type.
  fails(implicit + "s" + at + "]", "can't emit 'ImageSampleImplicitLod': 's' isn't a texture");
  fails(implicit + "raw" + at + "]", "can't emit 'ImageSampleImplicitLod': 'raw' isn't a texture");
  fails(implicit + "t}, {handle: t}, " + kUv + "]", "can't emit 'ImageSampleImplicitLod': 't' isn't a sampler");
  fails(implicit + "t}, {capture: sum}, " + kUv + "]", "can't emit 'ImageSampleImplicitLod': 'sum' isn't a sampler");
  fails(implicit + "t}, {handle: s}, {capture: sum}]", "can't emit 'ImageSampleImplicitLod': operand 2 has 4 components, not 2");
  fails(implicit + "t}, {handle: s}, " + Whole("xy") + "]", "can't emit 'ImageSampleImplicitLod': operand 2 has the wrong type");
  fails(implicit + "t" + at + With("ConstOffset", Whole("xy").substr(1, Whole("xy").size() - 2)) + "]", "can't emit 'ImageSampleImplicitLod': operand 3 isn't a constant");
  fails(implicit + "t" + at + With("ConstOffset", "constant: [1, 2, 3]") + "]", "can't emit 'ImageSampleImplicitLod': operand 3 has 3 components, not 2");
  fails("ImageGather, operands: [{handle: t" + at + ", {constant: 4}]", "can't emit 'ImageGather': operand 3 is 4, not 0 to 3");
  fails("ImageGather, operands: [{handle: t" + at + ", " + Whole("x") + "]", "can't emit 'ImageGather': operand 3 isn't a constant");
  fails("ImageFetch, operands: [{handle: t}, " + kUv + "]", "can't emit 'ImageFetch': operand 1 has the wrong type");
  // Accesses that the image does not support.
  fails(implicit + "integers" + at + "]", "can't emit 'ImageSampleImplicitLod': a texture of integers can't be sampled");
  fails(implicit + "samples" + at + "]", "can't emit 'ImageSampleImplicitLod': 'samples' can't be sampled, ImageFetch reads it");
  fails(implicit + "buffer" + at + "]", "can't emit 'ImageSampleImplicitLod': 'buffer' can't be sampled, ImageFetch reads it");
  fails(implicit + "rgba" + at + "]", "can't emit 'ImageSampleImplicitLod': 'rgba' is a UAV, which can't be sampled");
  fails(implicit + "cube}, {handle: s}, " + kUvw + With("ConstOffset", "constant: 1") + "]", "can't emit 'ImageSampleImplicitLod': 'cube' is a cube, which has no offsets");
  fails("ImageGather, operands: [{handle: volume}, {handle: s}, " + kUvw + ", {constant: 0}]", "can't emit 'ImageGather': 'volume' isn't a 2D texture or a cube, others can't be gathered");
  fails("ImageSampleDrefImplicitLod, operands: [{handle: volume}, {handle: s}, " + kUvw + ", {constant: 0}]", "can't emit 'ImageSampleDrefImplicitLod': 'volume' is a 3D texture, which can't be compared");
  fails("ImageFetch, operands: [{handle: cube}, {constant: 0}]", "can't emit 'ImageFetch': 'cube' is a cube, which can only be sampled");
  fails("ImageFetch, operands: [{handle: rgba}, {constant: 0}]", "can't emit 'ImageFetch': 'rgba' is a UAV, ImageRead reads it");
  fails("ImageFetch, operands: [{handle: samples}, {constant: 0}]", "can't emit 'ImageFetch': 'samples' has samples, so it needs the image_operand Sample");
  fails("ImageFetch, operands: [{handle: samples}, {constant: 0}, {constant: 0}]", "can't emit 'ImageFetch': 'samples' has no levels of detail");
  fails("ImageFetch, operands: [{handle: t}, {constant: 0}" + With("Sample", "constant: 0") + "]", "can't emit 'ImageFetch': 't' has no samples");
  fails("ImageFetch, operands: [{handle: buffer}, {constant: 0}" + With("ConstOffset", "constant: 0") + "]", "can't emit 'ImageFetch': 'buffer' is a buffer, which has no offsets");
  fails("ImageQuerySize, operands: [{handle: t}]", "can't emit 'ImageQuerySize': 't' has levels of detail, ImageQuerySizeLod tells the size of one");
  fails("ImageQuerySizeLod, operands: [{handle: samples}, {constant: 0}]", "can't emit 'ImageQuerySizeLod': 'samples' has no levels of detail");
  fails("ImageQueryLevels, operands: [{handle: rgba}]", "can't emit 'ImageQueryLevels': 'rgba' is a UAV, which has no levels of detail");
  fails("ImageQuerySamples, operands: [{handle: t}]", "can't emit 'ImageQuerySamples': 't' has no samples");
  fails("ImageRead, operands: [{handle: t}, {constant: 0}]", "can't emit 'ImageRead': 't' isn't a UAV");
  // Writes and atomics.
  const std::string place = "}, {constant: 0}, ";
  fails("ImageWrite, operands: [{handle: t" + place + "{constant: 0}]", "can't emit 'ImageWrite': 't' isn't a UAV", false);
  fails("ImageWrite, operands: [{handle: rgba" + place + kUvw + "]", "can't emit 'ImageWrite': the value has 3 components, the format of 'rgba' needs 4", false);
  fails("ImageWrite, operands: [{handle: any" + place + kUvw + "]", "can't emit 'ImageWrite': the value has 3 components, the format of 'any' needs 4", false);
  fails("ImageWrite, operands: [{handle: ui" + place + kX + "]", "can't emit 'ImageWrite': the value has another type than 'ui'", false);
  fails("AtomicIAdd, operands: [{handle: rgba" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': atomics only work with the formats R32i, R32ui and R32f, which 'rgba' doesn't have", false);
  fails("AtomicIAdd, operands: [{handle: ui8" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': atomics only work with the formats R32i, R32ui and R32f, which 'ui8' doesn't have", false);
  fails("AtomicIAdd, operands: [{handle: any" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': atomics only work with the formats R32i, R32ui and R32f, which 'any' doesn't have", false);
  fails("AtomicIAdd, operands: [{handle: r" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': it doesn't work with floats", false);
  fails("AtomicCompareExchange, operands: [{handle: r" + place + "{constant: 1}, {constant: 0}]", "can't emit 'AtomicCompareExchange': floats can only be exchanged", false);
  fails("AtomicIAdd, operands: [{handle: integers" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': 'integers' isn't a UAV", false);
  fails("AtomicIAdd, operands: [{handle: ui" + place + "{constant: 0}, {constant: 1}]", "can't emit 'AtomicIAdd': 'ui' is a texture, which takes one coordinate", false);
  fails("AtomicIAdd, operands: [{handle: ui}, {constant: 1}]", "can't emit 'AtomicIAdd': 'ui' is a texture, so it needs a coordinate", false);
  fails("AtomicIAdd, operands: [{handle: ui" + place + kX + "]", "can't emit 'AtomicIAdd': operand 2 has another type than the memory", false);
  fails("AtomicIAdd, operands: [{handle: ui" + place + "{constant: [1, 2]}]", "can't emit 'AtomicIAdd': operand 2 has 2 components, not one", false);
  fails("AtomicIAdd, operands: [{handle: uisamples" + place + "{constant: 1}]", "can't emit 'AtomicIAdd': 'uisamples' has samples, so it needs the image_operand Sample", false);
  fails("AtomicIAdd, operands: [{handle: ui" + place + "{constant: 1}" + With("Sample", "constant: 1") + "]", "can't emit 'AtomicIAdd': 'ui' has no samples", false);

  // The shader's own images.
  const auto own = [&](const std::string& file, const std::string& rules, const std::string& message) {
    CheckError(Steps(rules, "    textures: [{handle: t, set: 9, binding: 1}]\n"), Assemble(ReadText(folder / (file + ".spvasm")), SPV_ENV_UNIVERSAL_1_3), message);
  };
  own("resources_3", OwnRule(Own("ImageRead", "binding: 4"), "opcode: ImageWrite, operands: [{capture: tex}, {capture: uv}, {constant: 1}]", "after"), "can't emit 'ImageWrite': 'tex' is read-only (NonWritable)");
  own("access_3", OwnRule("opcode: ImageWrite, operands: [{resource: {binding: 4}, capture: tex}, {capture: uv}]", "name: x, opcode: ImageRead, operands: [{capture: tex}, {capture: uv}]}\n        - {opcode: ImageWrite, operands: [{capture: tex}, {capture: uv}, {capture: x}]", "after"), "can't emit 'ImageRead': 'tex' can only be written (NonReadable)");
  own("resources_3", OwnRule(Own("ImageSampleImplicitLod", "binding: 0"), "opcode: ImageSampleImplicitLod, operands: [{handle: t}, {capture: tex}, {capture: uv}], replace_captured: old"), "can't emit 'ImageSampleImplicitLod': the sampler of 'tex' only works with its own image");
  own("resources_3", "  - kind: apply_rule\n    name: find\n    rewrite_mode: none\n    rule:\n      match: {opcode: ImageSampleImplicitLod, operands: [{resource: {binding: 0}, capture: other}]}\n" + OwnRule("opcode: ImageSampleDrefImplicitLod, capture: old, operands: [{capture: tex}, {capture: uv}]", "opcode: ImageSampleDrefImplicitLod, operands: [{capture: tex}, {capture: other}, {capture: uv, components: xy}, {constant: 1}], replace_captured: old"), "can't emit 'ImageSampleDrefImplicitLod': the sampler of 'other' only works with its own image");
  own("access_1", OwnRule(Own("ImageSampleExplicitLod", "binding: 0"), "opcode: ImageSampleImplicitLod, operands: [" + kOwn + "{capture: uv}], replace_captured: old"), "can't emit 'ImageSampleImplicitLod': only a pixel shader has an implicit level of detail");
  own("access_1", OwnRule(Own("ImageSampleExplicitLod", "binding: 0"), "name: x, opcode: ImageQueryLod, operands: [" + kOwn + "{capture: uv}]}\n        - {capture: x, components: xyxy, replace_captured: old"), "can't emit 'ImageQueryLod': only a pixel shader has an implicit level of detail");
}

// ── Order, capabilities and memory model ────────────────────────────────────

/// @brief Checks that writes and reads of a UAV keep their order, next to the
/// matched instruction.
void TestOrder() {
  const std::string added = "    uavs: [{handle: u, set: 3, binding: 11, format: Rgba16f}]\n";
  const std::string body = "%twice = OpFAdd %vec4 %input %one4\n";
  const std::string recipe = Steps("  - kind: apply_rule\n    name: rule\n    rewrite_mode: after\n    rule:\n" + kSum + R"(      emit:
        - {opcode: ImageWrite, operands: [{handle: u}, {constant: 1}, {capture: sum}]}
        - {name: old, opcode: ImageRead, operands: [{handle: u}, {constant: 1}]}
        - {opcode: ImageWrite, operands: [{handle: u}, {constant: 1}, {opcode: FMul, operands: [{capture: old}, {constant: 0.5}]}]}
        - {opcode: ImageWrite, operands: [{handle: u}, {constant: 2}, {opcode: ImageRead, operands: [{handle: u}, {constant: 1}]}]}
)",
                                   added);
  const std::string wanted = R"(%u = OpLoad %image %u_variable
OpImageWrite %u %at1 %color
%old = OpImageRead %vec4 %u %at1
%scaled = OpVectorTimesScalar %vec4 %old %half
OpImageWrite %u %at1 %scaled
%new = OpImageRead %vec4 %u %at1
OpImageWrite %u %at2 %new
)";
  const std::string globals = R"(%ivec2 = OpTypeVector %int 2
%at1 = OpConstantComposite %ivec2 %n1 %n1
%at2 = OpConstantComposite %ivec2 %n2 %n2
%image = OpTypeImage %float 2D 0 0 0 2 Rgba16f
%image_pointer = OpTypePointer UniformConstant %image
%u_variable = OpVariable %image_pointer UniformConstant
)";
  const std::string end = body + "OpStore %out %color\n";
  CheckDoes(recipe, Assemble(Module(Color(end))), Assemble(Added(wanted + end, globals, "OpDecorate %u_variable DescriptorSet 3\nOpDecorate %u_variable Binding 11\n")), "writes and reads in their order");
}

void TestCapabilities() {
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  const auto adds = [&](const std::string& emit, const std::vector<std::string>& wanted, bool has_value = true) {
    const auto report = Run(Additions(emit.contains("any") ? "    uavs: [{handle: any, set: 3, binding: 12, format: Unknown}]\n" : Replaced(kAll, "      - {handle: any, set: 3, binding: 12, format: Unknown}\n", ""), kSum + "      emit:\n        - {opcode: " + emit + (has_value ? ", name: x}\n        - {capture: x, components: xxxx, replace_captured: sum}\n" : "}\n")), module);
    Check(report.has_value(), emit + ": " + (report ? "" : report.error()));
    if (!report) return;
    for (const std::string& name : {std::string("ImageGatherExtended"), std::string("MinLod"), std::string("ImageQuery"), std::string("StorageImageReadWithoutFormat"), std::string("StorageImageWriteWithoutFormat")}) {
      Check(std::ranges::contains(report->added_capabilities, name) == std::ranges::contains(wanted, name), std::format("{} {} {}", emit, std::ranges::contains(wanted, name) ? "needs" : "doesn't need", name));
    }
  };
  const std::string sample = "operands: [{handle: t}, {handle: s}, " + kUv;
  adds("ImageSampleImplicitLod, " + sample + With("ConstOffset", "constant: 1") + "]", {});
  adds("ImageSampleImplicitLod, " + sample + With("MinLod", "constant: 1") + "]", {"MinLod"});
  adds("ImageGather, " + sample + ", {constant: 0}" + With("ConstOffset", "constant: 1") + "]", {});
  adds("ImageGather, " + sample + ", {constant: 0}" + With("Offset", "constant: 1") + "]", {"ImageGatherExtended"});
  adds("ImageQueryLod, " + sample + "]", {"ImageQuery"});
  adds("ImageRead, operands: [{handle: rgba}, {constant: 0}]", {});
  adds("ImageRead, operands: [{handle: any}, {constant: 0}]", {"StorageImageReadWithoutFormat", "StorageImageWriteWithoutFormat"});
  adds("ImageWrite, operands: [{handle: any}, {constant: 0}, {constant: 0}]", {"StorageImageReadWithoutFormat", "StorageImageWriteWithoutFormat"}, false);
}

/// @brief Checks a coherent UAV: with the Vulkan memory model each access has
/// the operands for availability and visibility, without it the variable is
/// Coherent.
void TestMemoryModel(const std::filesystem::path& folder) {
  for (const bool is_vulkan : {false, true}) {
    for (const bool coherent : {false, true}) {
      const std::string added = std::format("    uavs: [{{handle: u, set: 9, binding: 1, format: R32f, globally_coherent: {}}}]\n", coherent);
      const std::string recipe = Steps(OwnRule("opcode: ImageSampleImplicitLod, capture: old", R"(name: x, opcode: ImageRead, operands: [{handle: u}, {constant: 1}]}
        - {opcode: ImageWrite, operands: [{handle: u}, {constant: 1}, {capture: x}]}
        - {name: y, opcode: AtomicExchange, operands: [{handle: u}, {constant: 1}, {constant: 0.5}]}
        - {opcode: FMul, operands: [{capture: old}, {capture: y}], replace_captured: old)",
                                               "after"),
                                       added);
      const std::string what = std::format("{} UAV with the {} memory model", coherent ? "a coherent" : "a", is_vulkan ? "Vulkan" : "GLSL450");
      const Bytes module = is_vulkan ? Assemble(ReadText(folder / "dxvk3_1.spvasm"), SPV_ENV_UNIVERSAL_1_6) : Assemble(ReadText(folder / "glslang_1.spvasm"), SPV_ENV_UNIVERSAL_1_3);
      const auto report = Run(recipe, module);
      Check(report.has_value(), what + ": " + (report ? "" : report.error()));
      if (!report) continue;
      CheckValid(report->output_bytes, what);
      const std::string text = TextOf(report->output_bytes);
      const auto has = [&](const std::string& part, bool wanted) { Check(text.contains(part) == wanted, std::format("{}: {} {}", what, wanted ? "it has" : "it doesn't have", part)); };
      has(" Coherent", coherent && !is_vulkan);
      has(" MakeTexelVisible|NonPrivateTexel %uint_5", coherent && is_vulkan);
      has(" MakeTexelAvailable|NonPrivateTexel %uint_5", coherent && is_vulkan);
      Check(Count(text, " NonPrivateTexel") == (is_vulkan && !coherent ? 2U : 0U), what + ": only accesses to a UAV that isn't coherent have NonPrivateTexel alone");
      has(is_vulkan ? "%uint_5 %uint_0 %float_0_5" : "%uint_1 %uint_0 %float_0_5", true);
    }
  }
}

/// @brief Checks a write to an image without a format that the shader only
/// reads. Its module lacks the capability for such a write.
void TestOwnFormat() {
  const std::string globals = R"(%ivec2 = OpTypeVector %int 2
%at = OpConstantComposite %ivec2 %n1 %n1
%image = OpTypeImage %float 2D 0 0 0 2 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%u_variable = OpVariable %image_pointer UniformConstant
)";
  const std::string decorations = "OpDecorate %u_variable DescriptorSet 0\nOpDecorate %u_variable Binding 0\n";
  const std::string read = "%u = OpLoad %image %u_variable\n%old = OpImageRead %vec4 %u %at\n%all = OpFAdd %vec4 %old %color\nOpStore %out %all\n";
  const Bytes module = Assemble(WithCapability(Added(read, globals, decorations), "StorageImageReadWithoutFormat"));
  const Bytes wanted = Assemble(WithCapability(WithCapability(Added(Replaced(read, "%all", "OpImageWrite %u %at %old\n%all"), globals, decorations), "StorageImageReadWithoutFormat"), "StorageImageWriteWithoutFormat"));
  CheckDoes(Steps(OwnRule("opcode: ImageRead, capture: old, operands: [{capture: tex}, {capture: at}]", "opcode: ImageWrite, operands: [{capture: tex}, {capture: at}, {capture: old}]", "after")), module, wanted, "the shader's own image without a format");
}

void TestTable(const std::filesystem::path& folder) {
  std::set<std::string> tested;
  for (const bool storage : {false, true}) {
    for (const Case& test : storage ? StorageCases() : Cases()) AddOpcodes(test.emit, tested);
  }
  CheckTable(folder, tested, [](const std::string& name) { return name.starts_with("Image"); });
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_images_test <folder of the test modules>\n";
    return 1;
  }
  TestCases();
  TestPassed();
  CheckOwn(OwnCases(), argv[1]);
  TestErrors(argv[1]);
  TestOrder();
  TestTable(argv[1]);
  TestCapabilities();
  TestMemoryModel(argv[1]);
  TestOwnFormat();
  if (failures == 0) std::cout << "spirv_images_test passed\n";
  return failures == 0 ? 0 : 1;
}
