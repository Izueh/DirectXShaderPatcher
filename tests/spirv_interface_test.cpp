// Input, output and discard test for dxp::spirv recipes.
//
// The outputs of a patched module are compared with those of a module written
// by hand, or with expected values.

#include <algorithm>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

/// @brief Builds a recipe from the lists of an add_resource step and the steps
/// after it.
std::string Recipes(const std::string& added, const std::string& steps) {
  return "version: 1\nenv: {lane: 2}\nsteps:\n" + (added.empty() ? "" : "  - kind: add_resource\n    name: add\n" + added) + steps;
}

/// @brief Builds an apply_rule step that inserts its emit, by default after the
/// match.
std::string At(const std::string& match, const std::string& emit, const std::string& rewrite_mode = "after", const std::string& name = "rule", const std::string& more = "") {
  return "  - kind: apply_rule\n    name: " + name + "\n    match_mode: match_all\n    rewrite_mode: " + rewrite_mode + "\n" + more + "    rule:\n      match: {" + match + "}\n      emit:\n" + emit;
}

std::string AtEnd(const std::string& emit, const std::string& name = "end") { return At("opcode: Return, entry_point: true", emit, "before", name); }

const std::string kSumMatch = "opcode: FAdd, capture: color";
const std::string kVelocity = "    outputs: [{handle: velocity, location: 1, vector_size: 2}]\n";
const std::string kOut = "    outputs: [{handle: color, location: 0}]\n";
const std::string kDepth = "    outputs: [{handle: depth, built_in: FragDepth}]\n";
const std::string kWriteVelocity = "        - {opcode: StoreOutput, operands: [{handle: velocity}, {capture: color, components: xy}]}\n";
const std::string kWriteDepth = "        - {opcode: StoreOutput, operands: [{handle: depth}, {constant: 0.25}]}\n";
const std::string kVelocityGlobals = "%out_vec2 = OpTypePointer Output %vec2\n%velocity = OpVariable %out_vec2 Output\n";
const std::string kVelocityDecorations = "OpDecorate %velocity Location 1\n";

/// @brief Runs the recipe and checks that the result is valid.
RecipeReport Patch(const std::string& yaml, const Bytes& module, const std::string& what) {
  CheckValid(module, what + ", before");
  auto report = Run(yaml, module);
  Check(report.has_value(), what + ": " + (report ? "" : report.error()));
  if (!report) return {};
  Check(report->modified, what + ": the module is modified");
  CheckValid(report->output_bytes, what);
  return std::move(*report);
}

/// @brief Compares the patched module with one that has the same change written
/// by hand, in SPIR-V 1.0 and 1.6.
void CheckBoth(const std::string& yaml, const std::string& module, const std::string& wanted, const std::string& what, size_t step = 1, uint32_t matches = 1) {
  for (const spv_target_env version : kVersions) CheckSame(yaml, Assemble(module, version), Assemble(wanted, version), what, {}, matches, step);
}

std::map<uint32_t, std::vector<double>> Outputs(const Bytes& module, uint32_t seed) {
  std::map<uint32_t, std::vector<double>> outputs;
  const auto program = ShaderProgram::FromBytes(module);
  try {
    for (const auto& [id, value] : Interpreter(*program, seed).Run()) Flatten(value, outputs[id]);
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return outputs;
}

bool IsDiscarded(const Bytes& module, uint32_t seed) {
  const auto program = ShaderProgram::FromBytes(module);
  Interpreter interpreter(*program, seed);
  try {
    interpreter.Run();
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return interpreter.Discarded();
}

const std::string kColor = Module(Color("OpStore %out %color\n"));

std::string Stage(const std::string& stage, const std::string& mode = "", const std::string& capabilities = "") {
  return capabilities + "OpCapability Shader\nOpMemoryModel Logical GLSL450\nOpEntryPoint " + stage + " %main \"main\"\n" + mode + "%void = OpTypeVoid\n%main_type = OpTypeFunction %void\n%main = OpFunction %void None %main_type\n%entry = OpLabel\nOpReturn\nOpFunctionEnd\n";
}

// ── Inputs ──────────────────────────────────────────────────────────────────

void CheckInputs() {
  const std::string added = "    inputs: [{handle: position, built_in: FragCoord}, {handle: motion, location: 5, vector_size: 2, interp_mode: linear}, {handle: own, location: 0}]\n";
  const std::string rule = At(kSumMatch,
                              "        - {name: moved, opcode: FMul, operands: [{handle: position, components: zyxw}, {handle: motion, components: y}]}\n"
                              "        - {opcode: FSub, operands: [{capture: moved}, {handle: own, components: wwxy}], replace_captured: color}\n");
  const std::string wanted = Added(R"(%all = OpLoad %vec4 %position
%turned = OpVectorShuffle %vec4 %all %all 2 1 0 3
%both = OpLoad %vec2 %motion
%y = OpCompositeExtract %float %both 1
%moved = OpVectorTimesScalar %vec4 %turned %y
%old = OpLoad %vec4 %in
%picked = OpVectorShuffle %vec4 %old %old 3 3 0 1
%new = OpFSub %vec4 %moved %picked
OpStore %out %new
)",
                                   "%in_vec2 = OpTypePointer Input %vec2\n%position = OpVariable %in_pointer Input\n%motion = OpVariable %in_vec2 Input\n",
                                   "OpDecorate %position BuiltIn FragCoord\nOpDecorate %motion Location 5\n", " %position %motion");
  CheckBoth(Recipes(added, rule), kColor, wanted, "inputs are read whole and by component");
}

/// @brief Checks the wave built-ins: the index of the invocation and the size
/// of its wave.
void CheckLanes() {
  const std::string added = "    inputs: [{handle: lane, built_in: SubgroupLocalInvocationId}, {handle: lanes, built_in: SubgroupSize}]\n    uavs: [{handle: result, kind: RawBuffer}]\n";
  const std::string touch = At("opcode: Label", "        - {opcode: Nop}\n");
  for (const auto& [stage, mode] : {std::pair("Vertex", ""), std::pair("Fragment", "OpExecutionMode %main OriginUpperLeft\n"), std::pair("GLCompute", "OpExecutionMode %main LocalSize 8 8 1\n")}) {
    const std::string module = Stage(stage, mode);
    for (const spv_target_env version : {SPV_ENV_UNIVERSAL_1_3, SPV_ENV_UNIVERSAL_1_6}) {
      const RecipeReport report = Patch(Recipes(added, touch), Assemble(module, version), std::string("lanes of ") + stage);
      const std::string text = TextOf(report.output_bytes);
      Check(Count(text, "BuiltIn SubgroupLocalInvocationId\n") == 1 && Count(text, "BuiltIn SubgroupSize\n") == 1, "each wave built-in is declared once");
      Check(Count(text, " Flat\n") == (std::string(stage) == "Fragment" ? 2U : 0U), "only the integer inputs of a pixel shader are Flat");
      Check(report.added_capabilities == std::vector<std::string>{"GroupNonUniform"}, "the wave built-ins add GroupNonUniform");
    }
    CheckError(Recipes(added, touch), Assemble(module, SPV_ENV_UNIVERSAL_1_0), "'lane': it needs SPIR-V 1.3, the module has 1.0");
  }
  const std::string old = Stage("Vertex", "", "OpCapability SubgroupBallotKHR\n");
  const auto report = Run(Recipes(added, touch), Assemble(Replaced(old, "OpMemoryModel", "OpExtension \"SPV_KHR_shader_ballot\"\nOpMemoryModel"), SPV_ENV_UNIVERSAL_1_0));
  Check(report && report->added_capabilities.empty(), "SPV_KHR_shader_ballot allows the wave built-ins before SPIR-V 1.3");
  const std::string rays = "OpCapability RayTracingKHR\nOpExtension \"SPV_KHR_ray_tracing\"\nOpMemoryModel Logical GLSL450\nOpEntryPoint RayGenerationKHR %main \"main\"\n" + Stage("").substr(Stage("").find("%void"));
  CheckError(Recipes(added, touch), Assemble(rays, SPV_ENV_UNIVERSAL_1_6), "'SubgroupLocalInvocationId' isn't an input of this shader stage");

  // The interpreter runs the third of four invocations, so the index is 2.
  const std::string scale = At(kSumMatch, "        - {name: index, opcode: ConvertUToF, operands: [{handle: lane}], result_component_type: F32}\n        - {opcode: FMul, operands: [{capture: color}, {capture: index}], replace_captured: color}\n");
  const std::string wanted = Module(Color("%scaled = OpVectorTimesScalar %vec4 %color %f2\nOpStore %out %scaled\n"));
  const std::string lane = "    inputs: [{handle: lane, built_in: SubgroupLocalInvocationId}]\n";
  for (const spv_target_env version : {SPV_ENV_UNIVERSAL_1_3, SPV_ENV_UNIVERSAL_1_6}) CheckSame(Recipes(lane, scale), Assemble(kColor, version), Assemble(wanted, version), "the lane's index", {}, 1, 1);

  // QuadReadLaneAt with a dynamic index, as in docs/spirv_arithmetic.md.
  std::string emit = "        - {name: lane, opcode: ConvertFToU, operands: [{opcode: saturate, operands: [{capture: color, components: x}]}], result_component_type: U32}\n        - {name: read, opcode: GroupNonUniformQuadBroadcast, operands: [{capture: color}, {constant: 0}]}\n";
  for (const std::string i : {"1", "2", "3"}) {
    emit += "        - {name: read" + i + ", opcode: Select, operands: [{opcode: IEqual, operands: [{capture: lane}, {constant: " + i + "}]}, {opcode: GroupNonUniformQuadBroadcast, operands: [{capture: color}, {constant: " + i + "}]}, {capture: read" + (i == "1" ? "" : std::to_string(std::stoi(i) - 1)) + "}]}\n";
  }
  emit += "        - {opcode: FMul, operands: [{capture: read3}, {constant: 2}], replace_captured: color}\n";
  for (const spv_target_env version : {SPV_ENV_UNIVERSAL_1_3, SPV_ENV_UNIVERSAL_1_6}) {
    CheckSame(Recipes("", At(kSumMatch, emit)), Assemble(kColor, version), Assemble(wanted, version), "a lane of the quad", {}, 1, 0);
    Check(Count(TextOf(Patch(Recipes("", At(kSumMatch, emit)), Assemble(kColor, version), "a lane of the quad").output_bytes), "OpGroupNonUniformQuadBroadcast") == 4, "each lane of the quad is read");
  }
}

// ── Writing ─────────────────────────────────────────────────────────────────

void CheckStores() {
  CheckBoth(Recipes(kVelocity, At(kSumMatch, kWriteVelocity)), kColor,
            Added("%xy = OpVectorShuffle %vec2 %color %color 0 1\nOpStore %velocity %xy\nOpStore %out %color\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "an added output is written");
  // By component: in another order, and one at a time at the end of the shader.
  CheckBoth(Recipes(kVelocity, At(kSumMatch, "        - {opcode: StoreOutput, operands: [{handle: velocity, components: yx}, {capture: color, components: zw}]}\n")), kColor,
            Added("%yx = OpVectorShuffle %vec2 %color %color 3 2\nOpStore %velocity %yx\nOpStore %out %color\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "the components of an output in another order");
  const std::string both = AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity, components: x}, {constant: 0.5}]}\n        - {opcode: StoreOutput, operands: [{handle: velocity, components: y}, {constant: 2}]}\n");
  CheckBoth(Recipes(kVelocity, both), kColor, Added("OpStore %out %color\n%x = OpCompositeConstruct %vec2 %half %f2\nOpStore %velocity %x\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "an output is written by component");
  // Constants, for all components and for each.
  CheckBoth(Recipes(kVelocity, AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity}, {constant: 2}]}\n")), kColor,
            Added("OpStore %out %color\n%x = OpCompositeConstruct %vec2 %f2 %f2\nOpStore %velocity %x\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "a constant for all components");
  CheckBoth(Recipes(kVelocity, AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity}, {constant: [2, 0.5]}]}\n")), kColor,
            Added("OpStore %out %color\n%x = OpCompositeConstruct %vec2 %f2 %half\nOpStore %velocity %x\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "a constant for each component");

  // The shader's own output keeps the components that are not written.
  const std::string alpha = "        - {opcode: StoreOutput, operands: [{handle: color, components: w}, {constant: 0.5}]}\n";
  CheckBoth(Recipes(kOut, AtEnd(alpha)), kColor, Module(Color("%new = OpCompositeInsert %vec4 %half %color 3\nOpStore %out %new\n")), "a component of the shader's own output");
  const std::string two = "        - {opcode: StoreOutput, operands: [{handle: color, components: zx}, {capture: color2, components: yw}]}\n";
  CheckBoth(Recipes(kOut, At("opcode: Store, operands: [{output: {location: 0}}, {capture: color2}]", two)), kColor, Module(Color("%new = OpVectorShuffle %vec4 %color %color 3 1 1 3\nOpStore %out %new\n")), "two components of the shader's own output");

  // Each element of an array of outputs has its own location.
  const std::string targets = Module(Color("%second = OpAccessChain %out_vec4 %out %n1\n%first = OpAccessChain %out_vec4 %out %n0\nOpStore %first %input\nOpStore %second %color\n"), "", "%targets");
  const std::string changed = Module(Color("%second = OpAccessChain %out_vec4 %out %n1\n%first = OpAccessChain %out_vec4 %out %n0\nOpStore %first %input\nOpStore %second %one4\n"), "", "%targets");
  CheckBoth(Recipes("    outputs: [{handle: second, location: 1}]\n", AtEnd("        - {opcode: StoreOutput, operands: [{handle: second}, {constant: 1}]}\n")), targets, changed, "an element of an array of outputs");

  // SampleMask is an array of integers, and the handle stands for its first
  // element.
  const std::string mask = "    outputs: [{handle: mask, built_in: SampleMask}]\n";
  for (const spv_target_env version : kVersions) {
    const RecipeReport report = Patch(Recipes(mask, AtEnd("        - {opcode: StoreOutput, operands: [{handle: mask}, {constant: 5}]}\n")), Assemble(kColor, version), "the sample mask");
    Check(Outputs(report.output_bytes, 1).rbegin()->second == std::vector{5.0}, "the first element of the sample mask is written");
  }
}

/// @brief Checks writes to outputs that a pattern captures.
void CheckCaptured() {
  const std::string half = "        - {opcode: StoreOutput, operands: [{capture: target}, {opcode: FMul, operands: [{capture: value}, {constant: 0.5}]}]}\n";
  const std::string store = "opcode: Store, operands: [{output: {location: 0}, capture: target}, {capture: value}]";
  const std::string wanted = Module(Color("%new = OpVectorTimesScalar %vec4 %color %half\nOpStore %out %new\n"));
  for (const std::string mode : {"replace", "after"}) CheckBoth(Recipes("", At(store, half, mode)), kColor, wanted, "a found output is written, " + mode, 0);
  const std::string text = TextOf(Patch(Recipes("", At(store, half, "replace")), Assemble(kColor), "a store is replaced").output_bytes);
  Check(Count(text, "OpStore") == 1, "the emitted store replaces the matched one");

  const std::string component = "        - {opcode: StoreOutput, operands: [{capture: target, components: y}, {constant: 0.5}]}\n";
  CheckBoth(Recipes("", At(store, component)), kColor, Module(Color("%new = OpCompositeInsert %vec4 %half %color 1\nOpStore %out %new\n")), "a component of a found output", 0);
  // A captured pointer to one component, used by the same rule and by a later
  // step.
  const std::string parts = Module(Color("OpStore %out %color\n%y = OpAccessChain %out_float %out %n1\nOpStore %y %f2\n"));
  const std::string wanted_parts = Module(Color("%new = OpCompositeInsert %vec4 %half %color 1\nOpStore %out %new\n"));
  const std::string one = "opcode: Store, operands: [{output: {location: 0, components: y}, capture: target}, {constant: 2}]";
  CheckBoth(Recipes("", At(one, "        - {opcode: StoreOutput, operands: [{capture: target}, {constant: 0.5}]}\n")), parts, wanted_parts, "a pointer to a component", 0);
  CheckBoth(Recipes("", "  - kind: apply_rule\n    name: find\n    rule: {match: {" + one + "}}\n" + AtEnd("        - {opcode: StoreOutput, operands: [{capture: target}, {constant: 0.5}]}\n")), parts, wanted_parts, "an output that an earlier step has found", 1);
}

// ── Reading back ────────────────────────────────────────────────────────────

void CheckReads() {
  const std::string halve = "        - {name: old, opcode: LoadOutput, operands: [{handle: color}]}\n        - {opcode: StoreOutput, operands: [{handle: color}, {opcode: FMul, operands: [{capture: old}, {constant: 0.5}]}]}\n";
  CheckBoth(Recipes(kOut, AtEnd(halve)), kColor, Module(Color("%new = OpVectorTimesScalar %vec4 %color %half\nOpStore %out %new\n")), "an output is read back and written");

  // LoadOutput reads what the shader and the rule itself have written up to
  // that point. Later stores do not count.
  const std::string twice = Module(Color("OpStore %out %color\nOpStore %out %one4\n"));
  const std::string copy = "    outputs: [{handle: color, location: 0}, {handle: other, location: 4}]\n";
  const std::string read = "        - {opcode: StoreOutput, operands: [{handle: other}, {opcode: LoadOutput, operands: [{handle: color}]}]}\n";
  const std::string first = "opcode: Store, operands: [{output: {location: 0}}, {opcode: FAdd}]";
  CheckBoth(Recipes(copy, At(first, read)), twice, Module(Color("OpStore %out %one4\nOpStore %out1 %color\n")), "between two stores the first one counts");
  CheckBoth(Recipes(copy, AtEnd(read)), twice, Module(Color("OpStore %out %one4\nOpStore %out1 %one4\n")), "at the end the last store counts");
  CheckBoth(Recipes(copy, AtEnd("        - {name: old, opcode: LoadOutput, operands: [{handle: color}]}\n        - {opcode: StoreOutput, operands: [{handle: color}, {constant: 0.5}]}\n        - {opcode: StoreOutput, operands: [{handle: other}, {capture: old}]}\n")), kColor,
            Module(Color("%halves = OpCompositeConstruct %vec4 %half %half %half %half\nOpStore %out %halves\nOpStore %out1 %color\n")), "a value that is read keeps what the output held before the next store");
  CheckBoth(Recipes(copy, AtEnd("        - {opcode: StoreOutput, operands: [{handle: color}, {constant: 0.5}]}\n" + read)), kColor,
            Module(Color("%halves = OpCompositeConstruct %vec4 %half %half %half %half\nOpStore %out %halves\nOpStore %out1 %halves\n")), "a rule reads what it has written");

  // A read that replaces a value, with a swizzle.
  const std::string later = Module(Color("OpStore %out %color\n%product = OpFMul %vec4 %color %color\nOpStore %out1 %product\n"));
  CheckBoth(Recipes(kOut, "  - kind: apply_rule\n    name: rule\n    rule:\n      match: {opcode: FMul, capture: product}\n      emit: [{opcode: LoadOutput, operands: [{handle: color, components: wzyx}], replace_captured: product}]\n"), later,
            Module(Color("OpStore %out %color\n%turned = OpVectorShuffle %vec4 %color %color 3 2 1 0\nOpStore %out1 %turned\n")), "a value that is read back replaces another one");
  // The load must stay at the matched instruction: where `early` is defined,
  // the output still has an earlier value.
  const std::string earlier = Module(Color("OpStore %out %one4\n%early = OpFAdd %vec4 %color %input\nOpStore %out %color\n%product = OpFMul %vec4 %early %early\nOpStore %out1 %product\n"));
  CheckError(Recipes(kOut, "  - kind: apply_rule\n    name: rule\n    rule:\n      match: {opcode: FMul, operands: [{opcode: FAdd, capture: early}]}\n      emit: [{opcode: LoadOutput, operands: [{handle: color}], replace_captured: early}]\n"), Assemble(earlier),
             "can't replace 'early': the replaced value is also used before the instruction that replaces it");
  const std::string part = Module(Color("%y = OpAccessChain %out_float %out %n1\nOpStore %y %f2\n%product = OpFMul %vec4 %color %color\nOpStore %out1 %product\n"));
  const auto read_part = [&](const std::string& components) { return Recipes(kOut, At("opcode: FMul, capture: product", "        - {name: old, opcode: LoadOutput, operands: [{handle: color" + components + "}]}\n        - {opcode: FMul, operands: [{capture: color}, {capture: old, components: x}], replace_captured: product}\n", "after").insert(0, "  - kind: apply_rule\n    name: find\n    rule: {match: {" + kSumMatch + "}}\n")); };
  CheckBoth(read_part(", components: y"), part, Module(Color("%y = OpAccessChain %out_float %out %n1\nOpStore %y %f2\n%product = OpVectorTimesScalar %vec4 %color %f2\nOpStore %out1 %product\n")), "a component that is written", 2);
  CheckError(read_part(""), Assemble(part), "the output 'color' is read where it isn't written on every way (components xzw)");
  CheckError(read_part(", components: xy"), Assemble(part), "the output 'color' is read where it isn't written on every way (component x)");
  CheckError(Recipes(copy, At(kSumMatch, read)), Assemble(kColor), "the output 'color' is read where it isn't written on every way (components xyzw)");
  const std::string captured = "opcode: Store, operands: [{output: {location: 0}, capture: target}]";
  CheckError(Recipes(copy, At(captured, "        - {opcode: StoreOutput, operands: [{handle: other}, {opcode: LoadOutput, operands: [{capture: target}]}]}\n", "before")), Assemble(kColor), "the output 'target' is read where it isn't written on every way");
  CheckBoth(Recipes(copy, At(captured, "        - {opcode: StoreOutput, operands: [{handle: other}, {opcode: LoadOutput, operands: [{capture: target}]}]}\n")), kColor, Module(Color("OpStore %out %color\nOpStore %out1 %color\n")), "a found output is read");

  // In a called function, what LoadOutput reads depends on what the callers have
  // written.
  const std::string functions = "%calculate = OpFunction %void None %main_type\n%calculate_entry = OpLabel\n%second = OpLoad %vec4 %in\n%product = OpFMul %vec4 %second %second\nOpStore %out1 %product\nOpReturn\nOpFunctionEnd\n";
  const std::string in_function = Recipes(copy, At("opcode: FMul, capture: product", "        - {opcode: LoadOutput, operands: [{handle: color}], replace_captured: product}\n"));
  CheckBoth(in_function, Module(Color("OpStore %out %color\n%done = OpFunctionCall %void %calculate\n"), "", "%vec4", functions), Module(Color("OpStore %out %color\nOpStore %out1 %color\n")), "a called function reads what the caller has written");
  const std::string writer = "%calculate = OpFunction %void None %main_type\n%calculate_entry = OpLabel\nOpStore %out %one4\nOpReturn\nOpFunctionEnd\n";
  CheckError(in_function, Assemble(Module(Color("%product = OpFMul %vec4 %color %color\nOpStore %out1 %product\n%done = OpFunctionCall %void %calculate\n"), "", "%vec4", writer)), "the output 'color' is read where it isn't written on every way");
  CheckBoth(in_function, Module(Color("%done = OpFunctionCall %void %calculate\n%product = OpFMul %vec4 %color %color\nOpStore %out1 %product\n"), "", "%vec4", writer), Module(Color("OpStore %out %one4\nOpStore %out1 %one4\n")), "a called function has written the output");
  CheckError(in_function, Assemble(Module(Color("%done = OpFunctionCall %void %calculate\nOpStore %out %color\n%again = OpFunctionCall %void %calculate\n"), "", "%vec4", functions)), "the output 'color' is read where it isn't written on every way");
}

// ── Inputs at another place in the pixel ────────────────────────────────────

void CheckInterpolation() {
  const std::string interpolates = "OpCapability InterpolationFunction\n%glsl =";
  const auto by_hand = [&](const std::string& body, const std::string& globals = "", const std::string& decorations = "", const std::string& interface = "") { return Replaced(Added(body, globals, decorations, interface), "%glsl =", interpolates); };
  const auto on_sum = [](const std::string& value) { return At("opcode: FAdd, capture: sum, operands: [{capture: color}]", "        - {opcode: FMul, operands: [{capture: sum}, " + value + "], replace_captured: sum}\n"); };
  const std::string uv = "    inputs: [{handle: uv, location: 2, vector_size: 2}]\n";
  const std::string uv_globals = "%in_vec2 = OpTypePointer Input %vec2\n%uv = OpVariable %in_vec2 Input\n%offset = OpConstantComposite %vec2 %half %tenth\n";
  const auto of_uv = [&](const std::string& what, const std::string& components) {
    return by_hand("%there = OpExtInst %vec2 %glsl " + what + "\n%wide = OpVectorShuffle %vec4 %there %there " + components + "\n%product = OpFMul %vec4 %color %wide\nOpStore %out %product\n", uv_globals, "OpDecorate %uv Location 2\n", " %uv");
  };
  CheckBoth(Recipes(uv, on_sum("{opcode: GLSL.InterpolateAtCentroid, operands: [{handle: uv}], components: xyxy}")), kColor, of_uv("InterpolateAtCentroid %uv", "0 1 0 1"), "an added input at the centroid");
  CheckBoth(Recipes(uv, on_sum("{opcode: GLSL.InterpolateAtSample, operands: [{handle: uv, components: yxxy}, {constant: lane}]}")), kColor, of_uv("InterpolateAtSample %uv %n2", "1 0 0 1"), "an added input at a sample");
  CheckBoth(Recipes(uv, on_sum("{opcode: GLSL.InterpolateAtOffset, operands: [{handle: uv}, {constant: [0.5, 0.1]}], components: xyxy}")), kColor, of_uv("InterpolateAtOffset %uv %offset", "0 1 0 1"), "an added input at an offset");

  // The shader's own inputs: the capture is a loaded value, which is traced
  // back to its input.
  const auto of_color = [&](const std::string& instruction) { return by_hand("%there = OpExtInst %vec4 %glsl " + instruction + "\n%product = OpFMul %vec4 %color %there\nOpStore %out %product\n", "%offset = OpConstantComposite %vec2 %half %half\n"); };
  CheckBoth(Recipes("", on_sum("{opcode: GLSL.InterpolateAtSample, operands: [{capture: color}, {constant: 1}]}")), kColor, of_color("InterpolateAtSample %in %n1"), "an input that a pattern has found", 0);
  CheckBoth(Recipes("", on_sum("{opcode: GLSL.InterpolateAtOffset, operands: [{capture: color}, {constant: 0.5}]}")), kColor, of_color("InterpolateAtOffset %in %offset"), "one number is an offset in both directions", 0);
  CheckBoth(Recipes("", on_sum("{opcode: GLSL.InterpolateAtOffset, operands: [{capture: color}, {opcode: FMul, operands: [{capture: color, components: xy}, {constant: 0.1}]}]}")), kColor,
            by_hand("%xy = OpVectorShuffle %vec2 %input %input 0 1\n%at = OpVectorTimesScalar %vec2 %xy %tenth\n%there = OpExtInst %vec4 %glsl InterpolateAtOffset %in %at\n%product = OpFMul %vec4 %color %there\nOpStore %out %product\n"), "an offset that is calculated", 0);
  // Some components, through access chains and structures. The whole vector is
  // interpolated, then the components are taken.
  const std::string globals = "%block_type = OpTypeStruct %float %vec3\n%to_block = OpTypePointer Input %block_type\n%to_vec3 = OpTypePointer Input %vec3\n%to_float = OpTypePointer Input %float\n%block = OpVariable %to_block Input\n%index_type = OpTypePointer Input %int\n%index = OpVariable %index_type Input\n%list_type = OpTypeArray %vec4 %n2\n%to_list = OpTypePointer Input %list_type\n%list = OpVariable %to_list Input\n";
  const std::string decorations = "OpDecorate %block_type Block\nOpDecorate %block Location 5\nOpDecorate %index Location 1\nOpDecorate %index Flat\nOpDecorate %list Location 8\n";
  const std::string body = "%place = OpAccessChain %to_vec3 %block %n1\n%read = OpLoad %vec3 %place\n%zx = OpVectorShuffle %vec2 %read %read 2 0\n%half_zx = OpVectorTimesScalar %vec2 %zx %half\n%shown = OpVectorShuffle %vec4 %half_zx %half_zx 0 1 0 1\nOpStore %out %shown\n";
  const std::string wanted = "%place = OpAccessChain %to_vec3 %block %n1\n%there = OpExtInst %vec3 %glsl InterpolateAtCentroid %place\n%shown = OpVectorShuffle %vec4 %there %there 2 0 2 0\nOpStore %out %shown\n";
  const auto module = [&](const std::string& text) { return Added(text, globals, decorations, " %block %index %list"); };
  const auto replaces = [](const std::string& operand, const std::string& components = "") { return At("opcode: FMul, capture: product, operands: [{capture: found}, {constant: 0.5}]", "        - {opcode: GLSL.InterpolateAtCentroid, operands: [{" + operand + "}]" + components + ", replace_captured: product}\n"); };
  CheckBoth(Recipes("", replaces("capture: found")), module(body), by_hand(wanted, globals, decorations, " %block %index %list"), "components of a member of a block", 0);
  const std::string find = "  - kind: apply_rule\n    name: find\n    rule: {match: {opcode: Load, operands: [{input: {location: 6}, capture: pointer}]}}\n";
  CheckBoth(Recipes("", find + replaces("capture: pointer, components: zx")), module(body), by_hand(wanted, globals, decorations, " %block %index %list"), "a pointer to an input", 1);
  const std::string one = "%place = OpAccessChain %to_float %block %n1 %n2\n%read = OpLoad %float %place\n%half_read = OpFMul %float %read %half\n%shown = OpCompositeConstruct %vec4 %half_read %half_read %half_read %half_read\nOpStore %out %shown\n";
  const std::string wanted_one = "%place = OpAccessChain %to_vec3 %block %n1\n%there = OpExtInst %vec3 %glsl InterpolateAtCentroid %place\n%shown = OpVectorShuffle %vec4 %there %there 2 2 2 2\nOpStore %out %shown\n";
  CheckBoth(Recipes("", replaces("capture: found")), module(one), by_hand(wanted_one, globals, decorations, " %block %index %list"), "a component that is loaded alone", 0);
  CheckBoth(Recipes("", Replaced(find, "location: 6", "location: 6, components: z") + replaces("capture: pointer")), module(one), by_hand(wanted_one, globals, decorations, " %block %index %list"), "a pointer to a component", 1);
  const std::string lone = "%place = OpAccessChain %to_float %block %n0\n%read = OpLoad %float %place\n%half_read = OpFMul %float %read %half\n%shown = OpCompositeConstruct %vec4 %half_read %half_read %half_read %half_read\nOpStore %out %shown\n";
  CheckBoth(Recipes("", replaces("capture: found")), module(lone),
            by_hand("%place = OpAccessChain %to_float %block %n0\n%there = OpExtInst %float %glsl InterpolateAtCentroid %place\n%shown = OpCompositeConstruct %vec4 %there %there %there %there\nOpStore %out %shown\n", globals, decorations, " %block %index %list"), "an input that is one number", 0);

  const RecipeReport report = Patch(Recipes("", on_sum("{opcode: GLSL.InterpolateAtCentroid, operands: [{capture: color}]}")), Assemble(kColor), "the capability");
  Check(std::ranges::contains(report.added_capabilities, "InterpolationFunction"), "InterpolationFunction is in added_capabilities");
  // In a declared function, whose parameter is a loaded value.
  const std::string function = "  - kind: declare_function\n    name: there\n    params: [value]\n    return: {opcode: GLSL.InterpolateAtSample, operands: [{capture: value}, {constant: 1}]}\n";
  CheckBoth(Recipes("", function + on_sum("{function: there, operands: [{capture: color}]}")), kColor, of_color("InterpolateAtSample %in %n1"), "in a function", 1);

  // An interpolation has no side effect, so a rule must use its result.
  CheckError(Recipes("", At(kSumMatch, "        - {name: there, opcode: GLSL.InterpolateAtCentroid, operands: [{capture: color}]}\n")), Assemble(kColor), "emit replaces nothing: one needs replace_captured");

  // What cannot be interpolated.
  const std::string nop = "        - {opcode: Nop}\n";
  const auto fails = [&](const std::string& operand, const std::string& message, const std::string& text = kColor, const std::string& match = "opcode: FAdd, capture: sum") {
    CheckError(Recipes("    textures: [{handle: lut}]\n    inputs: [{handle: position, built_in: FragCoord}, {handle: number, location: 3, comp_type: U32}, {handle: uv, location: 2, vector_size: 2}]\n", At(match, "        - {name: there, opcode: GLSL.InterpolateAtCentroid, operands: [" + operand + "]}\n" + nop)), Assemble(text), "can't emit 'GLSL.InterpolateAtCentroid': " + message);
  };
  fails("{handle: position}", "'position' is a built-in, only an input with a location can be interpolated at another place");
  fails("{handle: number}", "'number' isn't a 32 bit float or a vector of them");
  fails("{handle: lut}", "'lut' isn't an input");
  fails("{handle: uv, components: xz}", "'uv' has 2 components and no 'z'");
  fails("{constant: 1}", "operand 0 isn't an input");
  fails("{capture: sum}", "'sum' isn't read from an input");
  fails("{capture: target}", "'target' isn't read from an input", kColor, "opcode: Store, operands: [{output: {}, capture: target}]");
  const std::string dynamic = "%i = OpLoad %int %index\n%to_vec4 = OpAccessChain %in_pointer %list %i\n%read = OpLoad %vec4 %to_vec4\n%product = OpFMul %vec4 %read %color\nOpStore %out %product\n";
  fails("{capture: found}", "'found' is read with an index that isn't constant", module(dynamic), "opcode: FMul, operands: [{input: {}, capture: found}]");
  const std::string mixed = "%place = OpAccessChain %to_float %block %n0\n%one = OpLoad %float %place\n%x = OpCompositeExtract %float %input 0\n%pair = OpCompositeConstruct %vec2 %one %x\n%product = OpVectorTimesScalar %vec2 %pair %half\n%shown = OpVectorShuffle %vec4 %product %product 0 1 0 1\nOpStore %out %shown\n";
  fails("{capture: found}", "'found' is read from several inputs", module(mixed), "opcode: FMul, operands: [{capture: found}, {constant: 0.5}]");
  fails("{capture: found}", "'found' is read from several inputs", module(Replaced(mixed, "%x = OpCompositeExtract %float %input 0\n", "%z = OpAccessChain %to_float %block %n1 %n2\n%x = OpLoad %float %z\n")), "opcode: FMul, operands: [{capture: found}, {constant: 0.5}]");
  CheckError(Recipes("    required: false\n    inputs: [{handle: uv, location: 0, comp_type: U32}]\n", At(kSumMatch, "        - {name: there, opcode: GLSL.InterpolateAtCentroid, operands: [{handle: uv}]}\n" + nop)), Assemble(kColor), "can't emit 'GLSL.InterpolateAtCentroid': 'uv' wasn't added, its step didn't run");
  const auto at = [&](const std::string& name, const std::string& where, const std::string& message) {
    CheckError(Recipes("", At(kSumMatch, "        - {name: there, opcode: GLSL.InterpolateAt" + name + ", operands: [{capture: color}" + where + "]}\n" + nop)), Assemble(kColor), message);
  };
  const std::string own = "opcode: FAdd, capture: sum, operands: [{capture: color}]";
  const auto at_input = [&](const std::string& name, const std::string& where, const std::string& message) {
    CheckError(Recipes("", At(own, "        - {name: there, opcode: GLSL.InterpolateAt" + name + ", operands: [{capture: color}, " + where + "]}\n" + nop)), Assemble(kColor), "can't emit 'GLSL.InterpolateAt" + name + "': " + message);
  };
  at_input("Sample", "{capture: color, components: x}", "operand 1 has the wrong type");
  at_input("Sample", "{constant: [1, 2]}", "operand 1 has 2 components, not 1");
  at_input("Offset", "{constant: [1, 2], component_type: I32}", "operand 1 has the wrong type");
  at_input("Offset", "{capture: color}", "operand 1 has 4 components, not 2");
  at("Centroid", ", {constant: 1}", "'GLSL.InterpolateAtCentroid' has 1 operands, not 2");
  at("Offset", "", "'GLSL.InterpolateAtOffset' has 2 operands, not 1");
  CheckError(Recipes("", At("opcode: Label", "        - {name: there, opcode: GLSL.InterpolateAtCentroid, operands: [{constant: 1}]}\n" + nop)), Assemble(Stage("Vertex")), "can't emit 'GLSL.InterpolateAtCentroid': only a pixel shader has interpolated inputs");
}

// ── Discarding ──────────────────────────────────────────────────────────────

void CheckKill() {
  const std::string condition = "{opcode: FOrdLessThan, operands: [{capture: color, components: x}, {constant: 1}]}";
  const std::string rule = At(kSumMatch, "        - {opcode: Kill, operands: [" + condition + "]}\n");
  const std::string by_hand = "%x = OpCompositeExtract %float %color 0\n%less = OpFOrdLessThan %bool %x %f1\nOpSelectionMerge %go_on None\nOpBranchConditional %less %kill %go_on\n%kill = OpLabel\nOpKill\n%go_on = OpLabel\nOpStore %out %color\n";
  CheckBoth(Recipes("", rule), kColor, Module(Color(by_hand)), "a pixel is discarded", 0);
  const std::string demotes = Replaced(kColor, "%glsl =", "OpCapability DemoteToHelperInvocation\nOpExtension \"SPV_EXT_demote_to_helper_invocation\"\n%glsl =");
  for (const spv_target_env version : kVersions) {
    const Bytes wanted = Assemble(Module(Color(by_hand)), version);
    const RecipeReport kills = Patch(Recipes("", rule), Assemble(kColor, version), "OpKill");
    const RecipeReport demoted = Patch(Recipes("", rule), Assemble(demotes, version), "a pixel is demoted");
    Check(Count(TextOf(kills.output_bytes), "OpKill\n") == 1 && kills.added_capabilities.empty(), "a module without DemoteToHelperInvocation gets OpKill");
    const std::string text = TextOf(demoted.output_bytes);
    Check(Count(text, "OpDemoteToHelperInvocation\n") == 1 && Count(text, "OpKill") == 0, "a module with DemoteToHelperInvocation demotes");
    size_t count = 0;
    for (uint32_t seed = 1; seed <= 24; ++seed) {
      const bool discarded = IsDiscarded(wanted, seed);
      count += discarded ? 1 : 0;
      Check(IsDiscarded(kills.output_bytes, seed) == discarded && IsDiscarded(demoted.output_bytes, seed) == discarded, "the right pixels are discarded");
      Check(discarded || Draw(demoted.output_bytes, seed) == Draw(wanted, seed), "the other pixels keep their values");
    }
    Check(count > 0 && count < 24, "some pixels are discarded");
  }
  // The condition can be a constant from an env variable.
  Check(IsDiscarded(Patch(Recipes("", At(kSumMatch, "        - {opcode: Kill, operands: [{constant: lane}]}\n")), Assemble(kColor), "all pixels").output_bytes, 1), "a constant discards all pixels");
  // A rule can insert before the shader's own OpKill.
  const std::string killed = Module(Color(by_hand));
  Patch(Recipes("", At("opcode: Kill", "        - {opcode: Nop}\n", "before")), Assemble(killed), "something before the shader's own OpKill");

  const auto kill = [&](const std::string& operand) { return Recipes("", At("opcode: Label", "        - {opcode: Kill, operands: [" + operand + "]}\n")); };
  CheckError(kill("{constant: 1}"), Assemble(Stage("Vertex")), "can't emit 'Kill': only a pixel shader can discard its pixel");
  CheckError(kill("{constant: 1, component_type: F32}"), Assemble(kColor), "can't emit 'Kill': operand 0 has the wrong type");
  CheckError(kill("{constant: [1, 0]}"), Assemble(kColor), "can't emit 'Kill': operand 0 has 2 components, not one");
}

// ── Every path through the shader ───────────────────────────────────────────

/// @brief Checks that an added output must be written on every path. The rule
/// writes it at each OpFMul, e.g. at %written.
void CheckWays() {
  const std::string flag = "%x = OpCompositeExtract %float %color 0\n%flag = OpFOrdLessThan %bool %x %f1\n";
  const std::string flag_end = flag + "%other = OpFOrdLessThan %bool %x %f2\n";
  const std::string written = "%written = OpFMul %vec4 %color %color\n";
  const std::string branch = "OpSelectionMerge %end None\nOpBranchConditional %flag %yes %no\n%yes = OpLabel\n";
  const std::string calls = "%write = OpFunction %void None %main_type\n%write_entry = OpLabel\n%second = OpLoad %vec4 %in\n%written = OpFMul %vec4 %second %second\nOpReturn\nOpFunctionEnd\n";
  const std::string sometimes = "%write = OpFunction %void None %main_type\n%write_entry = OpLabel\n%second = OpLoad %vec4 %in\n%part = OpCompositeExtract %float %second 0\n%less = OpFOrdLessThan %bool %part %f1\nOpSelectionMerge %after None\nOpBranchConditional %less %then %after\n%then = OpLabel\nOpReturn\n%after = OpLabel\n%written = OpFMul %vec4 %second %second\nOpReturn\nOpFunctionEnd\n";
  const std::string outer = "%outer = OpFunction %void None %main_type\n%outer_entry = OpLabel\n%inner = OpFunctionCall %void %write\nOpReturn\nOpFunctionEnd\n";
  struct Case {
    const char* what;
    bool every;
    std::string body;
    std::string functions;
  };
  const std::vector<Case> cases = {
      {"in a straight line", true, written},
      {"on one branch", false, flag + branch + written + "OpBranch %end\n%no = OpLabel\nOpBranch %end\n%end = OpLabel\n"},
      {"on both branches", true, flag + branch + written + "OpBranch %end\n%no = OpLabel\n%again = OpFMul %vec4 %color %one4\nOpBranch %end\n%end = OpLabel\n"},
      {"on one branch, the other kills", true, flag + branch + written + "OpBranch %end\n%no = OpLabel\nOpKill\n%end = OpLabel\n"},
      {"on one branch, the other demotes", true, flag + branch + written + "OpBranch %end\n%no = OpLabel\nOpDemoteToHelperInvocation\nOpBranch %end\n%end = OpLabel\n"},
      {"before a kill only", false, flag + branch + written + "OpKill\n%no = OpLabel\nOpBranch %end\n%end = OpLabel\n"},
      {"behind an early return", false, flag + "OpSelectionMerge %end None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\nOpReturn\n%end = OpLabel\n" + written},
      {"before a return on a branch", true, written + flag + "OpSelectionMerge %end None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\nOpReturn\n%end = OpLabel\n"},
      {"in a loop that may not run", false, flag + "OpBranch %head\n%head = OpLabel\nOpLoopMerge %end %next None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\n" + written + "OpBranch %next\n%next = OpLabel\nOpBranch %head\n%end = OpLabel\n"},
      {"in a loop that runs once at least", true, flag + "OpBranch %head\n%head = OpLabel\n" + written + "OpLoopMerge %end %next None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\nOpBranch %next\n%next = OpLabel\nOpBranch %head\n%end = OpLabel\n"},
      {"in a called function", true, "%done = OpFunctionCall %void %write\n", calls},
      {"in a function of a function", true, "%done = OpFunctionCall %void %outer\n", calls + outer},
      {"in a function that one branch calls", false, flag + branch + "%done = OpFunctionCall %void %write\nOpBranch %end\n%no = OpLabel\nOpBranch %end\n%end = OpLabel\n", calls},
      {"on one way through a function", false, "%done = OpFunctionCall %void %write\n", sometimes},
      {"on one way through a function of a function", false, "%done = OpFunctionCall %void %outer\n", sometimes + outer},
      {"on both of two ways to different ends", true, flag_end + branch + written + "OpReturn\n%no = OpLabel\n%again = OpFMul %vec4 %color %one4\nOpReturn\n%end = OpLabel\nOpUnreachable\n%never = OpLabel\n"},
  };
  const std::string recipe = Recipes(kVelocity, At("opcode: FMul, capture: color", kWriteVelocity));
  for (const Case& test : cases) {
    const std::string text = WithCapability(Module(Color("OpStore %out %color\n" + test.body), "", "%vec4", test.functions), "DemoteToHelperInvocation\nOpExtension \"SPV_EXT_demote_to_helper_invocation\"");
    for (const spv_target_env version : kVersions) {
      const Bytes module = Assemble(text, version);
      CheckValid(module, test.what);
      if (test.every) {
        Patch(recipe, module, std::string("an output is written ") + test.what);
      } else {
        const auto report = Run(recipe, module);
        Check(!report && report.error() == "the added output 'velocity' isn't written on every way through the shader (components xy)", std::string("an output is only written ") + test.what + ": " + (report ? "no error" : report.error()));
      }
    }
  }

  // Several rules can write the output together.
  const std::string x = At("opcode: FAdd", "        - {opcode: StoreOutput, operands: [{handle: velocity, components: x}, {constant: 1}]}\n", "after", "x");
  const std::string y = AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity, components: y}, {constant: 1}]}\n", "y");
  Patch(Recipes(kVelocity, x + y), Assemble(kColor), "two rules write an output");
  CheckError(Recipes(kVelocity, x), Assemble(kColor), "the added output 'velocity' isn't written on every way through the shader (component y)");
  CheckError(Recipes(kDepth, AtEnd("        - {opcode: Nop}\n")), Assemble(kColor), "the added output 'depth' isn't written on every way through the shader");
  // A step that does not run or match writes nothing.
  const auto skipped = [&](const std::string& more, const std::string& match) { return Recipes(kVelocity, x + At(match, "        - {opcode: StoreOutput, operands: [{handle: velocity, components: y}, {constant: 1}]}\n", "after", "y", more)); };
  CheckError(skipped("    condition: {is: x, not: true}\n", "opcode: FAdd"), Assemble(kColor), "the added output 'velocity' isn't written on every way through the shader (component y)");
  CheckError(skipped("    required: false\n", "opcode: FDiv"), Assemble(kColor), "the added output 'velocity' isn't written on every way through the shader (component y)");
  CheckError(skipped("", "opcode: FDiv"), Assemble(kColor), "the added output 'velocity' isn't written on every way through the shader (component y)");
  // When no rule matches, the module is returned unchanged, so nothing has to
  // write the output.
  const auto unchanged = Run(Recipes(kVelocity, At("opcode: FDiv", "        - {opcode: StoreOutput, operands: [{handle: velocity}, {constant: 1}]}\n")), Assemble(kColor));
  Check(unchanged && !unchanged->modified && unchanged->output_bytes == Assemble(kColor), "a recipe that changes nothing needs no output");
  // The shader's own output does not have to be written on every path.
  const std::string own = Module(Color(flag + "OpSelectionMerge %end None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\nOpStore %out %color\nOpBranch %end\n%end = OpLabel\n"));
  Patch(Recipes(kOut, At("opcode: Store, operands: [{output: {location: 0}}]", "        - {opcode: StoreOutput, operands: [{handle: color}, {constant: 1}]}\n")), Assemble(own), "the shader's own output on one way");
  // An output that an earlier step added does not become the shader's own when
  // a second step adds it again.
  CheckError(Recipes(kVelocity, "  - kind: add_resource\n    name: again\n    outputs: [{handle: same, location: 1, vector_size: 2}]\n" + x), Assemble(kColor), "the added output 'same' isn't written on every way through the shader (component y)");
}

// ── Depth ───────────────────────────────────────────────────────────────────

void CheckDepth() {
  const std::string writes = "OpStore %out %color\nOpStore %depth %half\n";
  const std::string plain = Replaced(Added(writes, "%depth = OpVariable %out_float Output\n", "OpDecorate %depth BuiltIn FragDepth\n", " %depth"), "OpExecutionMode %main OriginUpperLeft\n", "OpExecutionMode %main OriginUpperLeft\nOpExecutionMode %main DepthReplacing\n");
  const auto with = [&](const std::string& mode) { return Replaced(plain, "OpExecutionMode %main DepthReplacing\n", "OpExecutionMode %main DepthReplacing\nOpExecutionMode %main " + mode + "\n"); };
  const std::string add = Recipes(kDepth, AtEnd(kWriteDepth));
  for (const spv_target_env version : kVersions) {
    const std::string text = TextOf(Patch(add, Assemble(kColor, version), "an added depth").output_bytes);
    Check(Count(text, "DepthReplacing\n") == 1, "an added depth declares DepthReplacing once");
    for (const std::string mode : {"DepthGreater", "DepthLess", "DepthUnchanged"}) {
      const Bytes module = Assemble(with(mode), version);
      CheckValid(module, mode);
      const auto is_kept = [&](const std::string& recipe, const std::string& what) {
        const std::string changed = TextOf(Patch(recipe, module, mode + ", " + what).output_bytes);
        Check(Count(changed, "DepthReplacing\n") == 1, "DepthReplacing stays declared once");
        return Count(changed, mode) == 1;
      };
      Check(!is_kept(add, "another depth"), mode + ": the depth mode is removed when a recipe writes another depth");
      Check(!is_kept(Recipes("", At("opcode: Store, operands: [{output: {built_in: FragDepth}, capture: target}, {capture: value}]", "        - {opcode: StoreOutput, operands: [{capture: target}, {opcode: FMul, operands: [{capture: value}, {constant: 0.5}]}]}\n", "replace")), "a found depth"), mode + ": the depth mode is removed when a recipe replaces the shader's store");
      Check(is_kept(Recipes(kDepth, AtEnd("        - {name: old, opcode: LoadOutput, operands: [{handle: depth}]}\n        - {opcode: Kill, operands: [{opcode: FOrdLessThan, operands: [{capture: old}, {constant: 0.1}]}]}\n")), "a depth that is read"), mode + ": the depth mode stays when the depth is only read");
      Check(is_kept(Recipes(kVelocity, AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity}, {constant: 1}]}\n")), "another output"), mode + ": the depth mode stays when another output is written");
    }
    CheckError(add, Assemble(with("EarlyFragmentTests"), version), "can't emit 'StoreOutput': the depth test comes before the shader (EarlyFragmentTests), so 'FragDepth' would do nothing");
    const std::string both = Replaced(with("DepthLess\nOpExecutionMode %main EarlyAndLateFragmentTestsAMD"), "%glsl =", "OpExtension \"SPV_AMD_shader_early_and_late_fragment_tests\"\n%glsl =");
    const std::string changed = TextOf(Patch(add, Assemble(both, version), "early and late tests").output_bytes);
    Check(Count(changed, "DepthLess") == 0 && Count(changed, "EarlyAndLate") == 0, "EarlyAndLateFragmentTestsAMD is removed with the depth mode");
  }
}

// ── Later steps ─────────────────────────────────────────────────────────────

/// @brief `feeds` follows an output that an earlier step has written.
void CheckFeeds() {
  const std::string half = "  - kind: apply_rule\n    name: halve\n    rule:\n      match: {opcode: FAdd, capture: sum, feeds: {output: 1, components: xy}}\n      emit: [{opcode: FMul, operands: [{capture: sum}, {constant: 0.5}], replace_captured: sum}]\n";
  const std::string wanted = Added("%scaled = OpVectorTimesScalar %vec4 %color %half\n%xy = OpVectorShuffle %vec2 %scaled %scaled 0 1\nOpStore %velocity %xy\nOpStore %out %color\n", kVelocityGlobals, kVelocityDecorations, " %velocity");
  CheckBoth(Recipes(kVelocity, At(kSumMatch, kWriteVelocity) + half), kColor, wanted, "feeds follows an added output", 2);
  const std::string parts = At(kSumMatch, "        - {opcode: StoreOutput, operands: [{handle: velocity, components: x}, {capture: color, components: x}]}\n        - {opcode: StoreOutput, operands: [{handle: velocity, components: y}, {capture: color, components: y}]}\n");
  CheckBoth(Recipes(kVelocity, parts + half), kColor, wanted, "feeds follows an output that is written by component", 2);
  // Also through a LoadOutput.
  const std::string back = AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity}, {opcode: LoadOutput, operands: [{handle: color, components: xy}]}]}\n");
  CheckBoth(Recipes("    outputs: [{handle: velocity, location: 1, vector_size: 2}, {handle: color, location: 0}]\n", back + half), kColor, wanted, "feeds follows an output that is read back", 2);
  CheckBoth(Recipes(kVelocity, At(kSumMatch, kWriteVelocity) + "  - kind: apply_rule\n    name: again\n    rewrite_mode: replace\n    rule:\n      match: {opcode: Store, operands: [{output: {location: 1}, capture: target}, {capture: value}]}\n      emit: [{opcode: StoreOutput, operands: [{capture: target}, {opcode: FMul, operands: [{capture: value}, {constant: 0.5}]}]}]\n"), kColor, wanted, "a pattern finds an added output", 2);
}

// ── Vertex shaders ──────────────────────────────────────────────────────────

void CheckVertex(const std::filesystem::path& folder) {
  // Position is a member of gl_PerVertex.
  const std::string vertex = ReadText(folder / "interface_vert.spvasm");
  const std::string added = "    outputs: [{handle: position, built_in: Position}]\n";
  const std::string flip = "        - {name: clip, opcode: LoadOutput, operands: [{handle: position}]}\n        - {opcode: StoreOutput, operands: [{handle: position, components: z}, {opcode: FSub, operands: [{capture: clip, components: w}, {capture: clip, components: z}]}]}\n";
  const std::string by_hand = "%whole = OpAccessChain %_ptr_Output_v4float %_ %int_0\n%clip = OpLoad %v4float %whole\n%z = OpCompositeExtract %float %clip 2\n%w = OpCompositeExtract %float %clip 3\n%flipped = OpFSub %float %w %z\n%new = OpCompositeInsert %v4float %flipped %clip 2\nOpStore %whole %new\nOpReturn";
  CheckBoth(Recipes(added, AtEnd(flip)), vertex, Replaced(vertex, "OpReturn", by_hand), "the position of a block");
  const std::string found = "  - kind: apply_rule\n    name: rule\n    rewrite_mode: after\n    rule:\n      match: {opcode: Store, operands: [{output: {built_in: Position}, capture: position}, {opcode: FMul}]}\n      emit: [{opcode: StoreOutput, operands: [{capture: position, components: w}, {constant: 1}]}]\n";
  const std::string wanted = Replaced(vertex, "OpStore %22 %20", "%new = OpCompositeInsert %v4float %float_1 %20 3\nOpStore %22 %new");
  CheckBoth(Recipes("", found), vertex, wanted, "a found position of a block", 0);

  for (const spv_target_env version : kVersions) {
    const RecipeReport report = Patch(Recipes("    outputs: [{handle: slice, built_in: Layer}]\n", AtEnd("        - {opcode: StoreOutput, operands: [{handle: slice}, {constant: 2}]}\n")), Assemble(vertex, version), "a layer");
    Check(Outputs(report.output_bytes, 1).rbegin()->second == std::vector{2.0}, "a vertex shader chooses the layer");
  }
}

// ── Errors ──────────────────────────────────────────────────────────────────

void CheckErrors() {
  const std::string added = "    textures: [{handle: lut}]\n    inputs: [{handle: position, built_in: FragCoord}]\n    outputs: [{handle: velocity, location: 1, vector_size: 2}]\n";
  const auto fails = [&](const std::string& emit, const std::string& message, const std::string& match = kSumMatch) { CheckError(Recipes(added, At(match, "        - " + emit + "\n")), Assemble(kColor), message); };
  const auto store = [](const std::string& output, const std::string& value) { return "{opcode: StoreOutput, operands: [" + output + ", " + value + "]}"; };
  fails(store("{handle: position}", "{constant: 1}"), "can't emit 'StoreOutput': 'position' isn't an output");
  fails(store("{handle: lut}", "{constant: 1}"), "can't emit 'StoreOutput': 'lut' isn't an output");
  fails(store("{constant: 1}", "{constant: 1}"), "can't emit 'StoreOutput': operand 0 isn't an output");
  fails(store("{capture: color}", "{constant: 1}"), "can't emit 'StoreOutput': 'color' isn't a pointer to an output");
  fails(store("{handle: velocity}", "{capture: color}"), "can't emit 'StoreOutput': the value has 4 components, not 2");
  fails(store("{handle: velocity, components: x}", "{constant: [1, 2]}"), "can't emit 'StoreOutput': the value has 2 components, not 1");
  fails(store("{handle: velocity}", "{constant: 1, component_type: I32}"), "can't emit 'StoreOutput': the value has another type than the output");
  fails(store("{handle: velocity, components: z}", "{constant: 1}"), "can't emit 'StoreOutput': 'velocity' has 2 components and no 'z'");
  fails(store("{handle: velocity, components: xx}", "{constant: 1}"), "can't emit 'StoreOutput': 'velocity' has the component 'x' twice");
  fails(store("{handle: velocity}", "{handle: velocity}"), "'velocity' is an output, only LoadOutput reads one");
  fails(store("{handle: nothing}", "{constant: 1}"), "the resource 'nothing' isn't added before");
  fails("{opcode: StoreOutput, operands: [{handle: velocity}]}", "'StoreOutput' has 2 operands, not 1");
  fails("{opcode: StoreOutput, name: x, operands: [{handle: velocity}, {constant: 1}]}", "'StoreOutput' has no result, so it can't have a name or replace a value");
  fails("{opcode: LoadOutput, name: x, operands: [{handle: position}]}", "can't emit 'LoadOutput': 'position' isn't an output");
  fails("{opcode: Kill}", "'Kill' has 1 operands, not 0");
  fails(store("{capture: target}", "{constant: 1}"), "can't emit 'StoreOutput': 'target' isn't a pointer to an output", "opcode: Load, operands: [{input: {location: 0}, capture: target}]");
  CheckError(Recipes(added, At(kSumMatch, "        - {name: value, opcode: FMul, operands: [{capture: color}, {constant: 2}]}\n        - " + store("{capture: value}", "{constant: 1}") + "\n")), Assemble(kColor), "can't emit 'StoreOutput': 'value' is a value, not an output");
  // An output that a skipped step would have added.
  CheckError(Recipes("    required: false\n    outputs: [{handle: mask, location: 0, comp_type: U32}]\n", At(kSumMatch, "        - " + store("{handle: mask}", "{constant: 1}") + "\n")), Assemble(kColor), "can't emit 'StoreOutput': 'mask' wasn't added, its step didn't run");
  // A declared function can write added outputs, but its parameters are values.
  const std::string function = "  - kind: declare_function\n    name: write\n    params: [value]\n    emit:\n      - {opcode: StoreOutput, operands: [{handle: velocity}, {capture: value}]}\n";
  CheckBoth(Recipes(kVelocity, function + At(kSumMatch, "        - {function: write, operands: [{capture: color, components: xy}]}\n")), kColor,
            Added("%xy = OpVectorShuffle %vec2 %color %color 0 1\nOpStore %velocity %xy\nOpStore %out %color\n", kVelocityGlobals, kVelocityDecorations, " %velocity"), "a function writes an output", 2);
  CheckError(Recipes(kVelocity, "  - kind: declare_function\n    name: write\n    params: [target]\n    emit:\n      - {opcode: StoreOutput, operands: [{capture: target}, {constant: 1}]}\n" + At(kSumMatch, "        - {function: write, operands: [{capture: color}]}\n")), Assemble(kColor), "'target' is a value, not an output");
}

// ── Modules of compilers ────────────────────────────────────────────────────

const std::string kEverything = Recipes("    inputs: [{handle: position, built_in: FragCoord}]\n    outputs: [{handle: velocity, location: 6, vector_size: 2}, {handle: depth, built_in: FragDepth}]\n",
                                        AtEnd("        - {opcode: StoreOutput, operands: [{handle: velocity}, {handle: position, components: yx}]}\n"
                                              "        - {opcode: StoreOutput, operands: [{handle: depth}, {handle: position, components: z}]}\n"
                                              "        - {opcode: Kill, operands: [{opcode: FOrdLessThan, operands: [{handle: position, components: x}, {constant: 0}]}]}\n"));

void CheckCompilers(const std::filesystem::path& folder) {
  for (const std::string name : {"dxc_1", "dxc_2", "glslang_1", "glslang_3", "dxvk2_1", "dxvk3_1", "dxvk3_3", "calls_1", "calls_4", "calls_5", "material", "resources_1", "resources_2", "resources_4"}) {
    const std::string text = ReadText(folder / (name + ".spvasm"));
    const size_t minor = text.find("; Version: 1.") + 13;
    const Bytes module = Assemble(text, text[minor] == '0' ? SPV_ENV_UNIVERSAL_1_0 : text[minor] == '3' ? SPV_ENV_UNIVERSAL_1_3
                                                                                                        : SPV_ENV_UNIVERSAL_1_6);
    const RecipeReport report = Patch(kEverything, module, name);
    if (name.starts_with("resources")) continue;  // The interpreter does not support all of their reads.
    for (uint32_t seed = 1; seed <= 8; ++seed) {
      std::vector<double> before = Draw(module, seed);
      const std::vector<double> after = Draw(report.output_bytes, seed);
      if (after.empty()) {
        Check(IsDiscarded(report.output_bytes, seed), name + ": the pixel is discarded");
        continue;
      }
      if (after.size() != before.size() + 3) {
        Check(false, std::format("{}: {} numbers become {}", name, before.size(), after.size()));
        break;
      }
      // The interpreter makes up FragCoord, so the added outputs are only
      // checked against each other: a pixel is killed when x is negative.
      Check(std::equal(before.begin(), before.end(), after.begin(), IsClose), name + ": the shader's own outputs keep their values");
      Check(IsDiscarded(report.output_bytes, seed) || after[before.size() + 1] >= 0.0, name + ": the right pixels are discarded");
      Check(after[before.size()] != after[before.size() + 1], name + ": the added outputs are written");
    }
  }
  // Halves the color, in all forms that compilers use to write it.
  for (const std::string name : {"dxc_1", "glslang_1", "dxvk2_1", "dxvk3_1", "calls_1", "calls_5", "material"}) {
    const Bytes module = Assemble(ReadText(folder / (name + ".spvasm")), name == "dxvk3_1" ? SPV_ENV_UNIVERSAL_1_6 : SPV_ENV_UNIVERSAL_1_3);
    const std::string half = Recipes(kOut, AtEnd("        - {opcode: StoreOutput, operands: [{handle: color, components: xyz}, {opcode: FMul, operands: [{opcode: LoadOutput, operands: [{handle: color, components: xyz}]}, {constant: 0.5}]}]}\n"));
    const RecipeReport report = Patch(half, module, name + ", half of the color");
    if (report.output_bytes.empty()) continue;
    const auto program = ShaderProgram::FromBytes(module);
    uint32_t color = 0;
    for (const auto& instruction : program->Instructions()) {
      if (instruction.opcode == SpvOpVariable && instruction.operands[0] == SpvStorageClassOutput && program->FindDecoration(instruction.id, SpvDecorationLocation) == 0U) color = instruction.id;
    }
    for (uint32_t seed = 1; seed <= 8; ++seed) {
      std::vector<double> wanted = Outputs(module, seed)[color];
      for (size_t i = 0; i < 3 && i < wanted.size(); ++i) wanted[i] *= 0.5;
      Check(std::ranges::equal(Outputs(report.output_bytes, seed)[color], wanted, IsClose), name + ": half of the color");
    }
  }
}

/// @brief Corrupts single words of a module. The recipe may patch it or fail,
/// but it must return, and an error must have a message. If the corrupted module
/// is still valid, the patched one must be valid too.
void CheckBroken() {
  const std::string body = Color("%x = OpCompositeExtract %float %color 0\n%flag = OpFOrdLessThan %bool %x %f1\nOpStore %out %color\nOpSelectionMerge %end None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\n%done = OpFunctionCall %void %write\nOpBranch %end\n%end = OpLabel\n");
  const std::string module = Module(body, "", "%vec4", "%write = OpFunction %void None %main_type\n%write_entry = OpLabel\nOpStore %out1 %one4\nOpReturn\nOpFunctionEnd\n");
  const auto recipe = Recipe::ParseFromText(Recipes("    outputs: [{handle: color, location: 0}, {handle: depth, built_in: FragDepth}]\n",
                                                    At("opcode: Store, operands: [{output: {}, capture: target}]", "        - {opcode: StoreOutput, operands: [{capture: target, components: x}, {opcode: LoadOutput, operands: [{capture: target, components: y}]}]}\n") + AtEnd("        - {opcode: StoreOutput, operands: [{handle: depth}, {opcode: LoadOutput, operands: [{handle: color, components: x}]}]}\n        - {opcode: Kill, operands: [{constant: 1}]}\n")));
  if (!recipe) return Check(false, recipe.error());
  const std::vector<uint32_t> words = ToWords(Assemble(module));
  Check(recipe->Execute(ToBytes(words)).has_value(), "the module works before it is broken");
  size_t patched = 0;
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      const auto report = recipe->Execute(ToBytes(changed));
      if (!report) Check(!report.error().empty(), "the error for a corrupted module has a message");
      if (!report || !IsValid(ToBytes(changed))) continue;
      ++patched;
      CheckValid(report->output_bytes, std::format("a module that stays valid with word {} as {}", i, value));
    }
  }
  Check(patched > 100, "more than 100 corrupted modules are still valid and patched");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_interface_test <folder of the test modules>\n";
    return 1;
  }
  CheckInputs();
  CheckLanes();
  CheckStores();
  CheckCaptured();
  CheckReads();
  CheckInterpolation();
  CheckKill();
  CheckWays();
  CheckDepth();
  CheckFeeds();
  CheckVertex(argv[1]);
  CheckErrors();
  CheckCompilers(argv[1]);
  CheckBroken();
  if (failures == 0) std::cout << "spirv_interface_test passed\n";
  return failures == 0 ? 0 : 1;
}
