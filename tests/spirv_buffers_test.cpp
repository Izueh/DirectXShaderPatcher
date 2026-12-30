// Buffer test for dxp::spirv recipes: raw and structured buffers, shared
// memory, atomics and barriers.
//
// Each patched module must do the same as a module written by hand. The
// interpreter compares outputs, writes, atomics and barriers, in order.

#include <algorithm>
#include <array>
#include <format>
#include <iostream>
#include <string>
#include <vector>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

// ── Added buffers ───────────────────────────────────────────────────────────

/// @brief An emit that accesses the added buffer `b`, and the same access
/// written by hand. In the hand-written module `b` is a runtime array of uints,
/// %u0 and so on are constants, and %moving is an index that the shader
/// calculates.
struct Case {
  std::string name;
  std::string kind;
  std::string emit;
  std::string wanted;        ///< The expected instructions. They define %x when there is a `value`.
  std::string value = "%x";  ///< Replaces the color. `%x3` is a vec3, empty is for an emit without a result.
};

const std::string kMoving = "{opcode: ConvertFToU, result_component_type: U32, operands: [{opcode: GLSL.FAbs, operands: [{capture: sum, components: x}]}]}";
const std::string kMovingBytes = "{opcode: IMul, operands: [" + kMoving + ", {constant: 4}]}";
const std::string kRaw = "kind: RawBuffer, element_type: ";
const std::string kItems = "kind: StructuredBuffer, stride: 16, element_type: ";

std::string Uses(const std::string& entry) { return "        - {name: x, " + entry + "}\n        - {opcode: FMul, operands: [{capture: x}, {constant: 2}], replace_captured: sum}\n"; }
std::string Does(const std::string& entry) { return "        - {" + entry + "}\n"; }
/// @brief Builds the access chain to a word of `b` and its load.
std::string Word(const std::string& name, const std::string& index) {
  return "%p" + name + " = OpAccessChain %to_word %b %n0 " + index + "\n%w" + name + " = OpLoad %uint %p" + name + "\n";
}
std::string Pointer(const std::string& name, const std::string& index) { return "%p" + name + " = OpAccessChain %to_word %b %n0 " + index + "\n"; }
std::string Bits(const std::string& name) { return "%b" + name + " = OpBitcast %uint " + "%" + name + "\n"; }

const std::string kFloats4 = "%x4 = OpCompositeConstruct %uvec4 %wa %wb %wc %wd\n%x = OpBitcast %vec4 %x4\n";

std::vector<Case> Cases() {
  const std::string load = "opcode: RawBufferLoad, operands: [{handle: b";
  const std::string store = "opcode: RawBufferStore, operands: [{handle: b";
  const std::string four = Word("a", "%u3") + Word("b", "%u4") + Word("c", "%u5") + Word("d", "%u6") + kFloats4;
  const std::string word3 = "OpCompositeConstruct %vec4 ";
  std::vector<Case> cases = {
      {"four floats", kRaw + "F32", Uses(load + ", components: xyzw}, {constant: 12}]"), four},
      {"one float by default", kRaw + "F32", Uses(load + "}, {constant: 12}]"), Word("a", "%u3") + "%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"other words", kRaw + "F32", Uses(load + ", components: wxyx}, {constant: 12}]"), Word("a", "%u6") + Word("b", "%u3") + Word("c", "%u4") + Word("d", "%u3") + kFloats4},
      {"a moving offset", kRaw + "F32", Uses(load + ", components: xyzw}, " + kMovingBytes + "]"), "%m1 = OpIAdd %uint %moving %u1\n%m2 = OpIAdd %uint %moving %u2\n%m3 = OpIAdd %uint %moving %u3\n" + Word("a", "%moving") + Word("b", "%m1") + Word("c", "%m2") + Word("d", "%m3") + kFloats4},
      {"a signed offset", kRaw + "F32", Uses(load + "}, {opcode: Bitcast, result_component_type: I32, operands: [" + kMovingBytes + "]}]"), Word("a", "%moving") + "%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"unsigned integers", kRaw + "U32", "        - {name: i, " + load + ", components: xy}, {constant: 0}]}\n" + Uses("opcode: ConvertUToF, result_component_type: F32, operands: [{capture: i, components: xyxy}]"), Word("a", "%n0") + Word("b", "%n1") + "%fa = OpConvertUToF %float %wa\n%fb = OpConvertUToF %float %wb\n%x = " + word3 + "%fa %fb %fa %fb\n"},
      {"signed integers", kRaw + "I32", "        - {name: i, " + load + "}, {constant: 4}]}\n" + Uses("opcode: ConvertSToF, result_component_type: F32, operands: [{opcode: SNegate, operands: [{capture: i}]}]"), Word("a", "%n1") + "%i = OpBitcast %int %wa\n%neg = OpSNegate %int %i\n%f = OpConvertSToF %float %neg\n%x = " + word3 + "%f %f %f %f\n"},
      {"an element", kItems + "F32", Uses(load + ", components: xyz}, {constant: 2}, {constant: 4}]"), Word("a", "%u9") + Word("b", "%u10") + Word("c", "%u11") + "%fa = OpBitcast %float %wa\n%fb = OpBitcast %float %wb\n%fc = OpBitcast %float %wc\n%x = OpCompositeConstruct %vec3 %fa %fb %fc\n", "%x3"},
      {"a moving element", kItems + "F32", Uses(load + "}, " + kMoving + ", {constant: 8}]"), "%m4 = OpIMul %uint %moving %u4\n%m6 = OpIAdd %uint %m4 %u2\n" + Word("a", "%m6") + "%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"a moving element and offset", kItems + "F32", Uses(load + "}, " + kMoving + ", {opcode: BitwiseAnd, operands: [" + kMovingBytes + ", {constant: 12}]}]"), "%m4 = OpIMul %uint %moving %u4\n%m5 = OpBitwiseAnd %uint %moving %u3\n%m6 = OpIAdd %uint %m4 %m5\n" + Word("a", "%m6") + "%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      // Writes. TestAgain() reads one back.
      {"write four floats", kRaw + "F32", Does(store + "}, {constant: 12}, {capture: sum}]"), "%four = OpBitcast %uvec4 %color\n%wa = OpCompositeExtract %uint %four 0\n%wb = OpCompositeExtract %uint %four 1\n%wc = OpCompositeExtract %uint %four 2\n%wd = OpCompositeExtract %uint %four 3\n" + Pointer("a", "%u3") + "OpStore %pa %wa\n" + Pointer("b", "%u4") + "OpStore %pb %wb\n" + Pointer("c", "%u5") + "OpStore %pc %wc\n" + Pointer("d", "%u6") + "OpStore %pd %wd\n", ""},
      {"write one number", kRaw + "F32", Does(store + "}, {constant: 0}, {constant: 0.5}]"), "%wa = OpBitcast %uint %half\n" + Pointer("a", "%n0") + "OpStore %pa %wa\n", ""},
      {"write a number to three", kRaw + "U32", Does(store + ", components: xyz}, " + kMovingBytes + ", {constant: 7}]"), "%m1 = OpIAdd %uint %moving %u1\n%m2 = OpIAdd %uint %moving %u2\n" + Pointer("a", "%moving") + "OpStore %pa %u7\n" + Pointer("b", "%m1") + "OpStore %pb %u7\n" + Pointer("c", "%m2") + "OpStore %pc %u7\n", ""},
      {"write other words", kRaw + "F32", Does(store + ", components: wy}, {constant: 4}, {capture: sum, components: xy}]"), "%two = OpVectorShuffle %vec2 %color %color 0 1\n%four = OpBitcast %uvec2 %two\n%wa = OpCompositeExtract %uint %four 0\n%wb = OpCompositeExtract %uint %four 1\n" + Pointer("a", "%u4") + "OpStore %pa %wa\n" + Pointer("b", "%u2") + "OpStore %pb %wb\n", ""},
      {"write to an element", kItems + "I32", Does(store + "}, {constant: 3}, {constant: 4}, {constant: -2}]"), "%wa = OpBitcast %uint %nm2\n" + Pointer("a", "%u13") + "OpStore %pa %wa\n", ""},
      // Atomics. The result is the old value.
      {"exchange floats", kRaw + "F32", Uses("opcode: AtomicExchange, operands: [{handle: b}, {constant: 4}, {capture: sum, components: y}]"), "%y = OpCompositeExtract %float %color 1\n" + Bits("y") + Pointer("a", "%u1") + "%wa = OpAtomicExchange %uint %pa %u1 %u0 %by\n%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"compare exchange floats", kRaw + "F32", Uses("opcode: AtomicCompareExchange, operands: [{handle: b}, {constant: 4}, {constant: 0.5}, {constant: 2}]"), "%h = OpBitcast %uint %half\n%t = OpBitcast %uint %f2\n" + Pointer("a", "%u1") + "%wa = OpAtomicCompareExchange %uint %pa %u1 %u0 %u0 %h %t\n%f = OpBitcast %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"add to a moving word of an element", kItems + "U32", Does("opcode: AtomicIAdd, operands: [{handle: b}, " + kMoving + ", {constant: 12}, {constant: 7}]"), "%m4 = OpIMul %uint %moving %u4\n%m6 = OpIAdd %uint %m4 %u3\n" + Pointer("a", "%m6") + "%wa = OpAtomicIAdd %uint %pa %u1 %u0 %u7\n", ""},
      {"another word", kRaw + "U32", Does("opcode: AtomicIAdd, operands: [{handle: b, components: z}, {constant: 4}, {constant: 7}]"), Pointer("a", "%u3") + "%wa = OpAtomicIAdd %uint %pa %u1 %u0 %u7\n", ""},
      // D3D's IncrementCounter returns the old value, DecrementCounter the new
      // one.
      {"count up", kRaw + "U32", "        - {name: old, opcode: AtomicIAdd, operands: [{handle: b}, {constant: 0}, {constant: 1}]}\n" + Uses("opcode: ConvertUToF, result_component_type: F32, operands: [{capture: old}]"), Pointer("a", "%n0") + "%wa = OpAtomicIAdd %uint %pa %u1 %u0 %u1\n%f = OpConvertUToF %float %wa\n%x = " + word3 + "%f %f %f %f\n"},
      {"count down", kRaw + "U32", "        - {name: old, opcode: AtomicIAdd, operands: [{handle: b}, {constant: 0}, {constant: 4294967295}]}\n" + Uses("opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: ISub, operands: [{capture: old}, {constant: 1}]}]"), Pointer("a", "%n0") + "%wa = OpAtomicIAdd %uint %pa %u1 %u0 %umax\n%new = OpISub %uint %wa %u1\n%f = OpConvertUToF %float %new\n%x = " + word3 + "%f %f %f %f\n"},
      {"how long it is", kRaw + "U32", "        - {name: words, opcode: ArrayLength, operands: [{handle: b}]}\n" + Uses("opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: IMul, operands: [{capture: words}, {constant: 4}]}]"), "%length = OpArrayLength %uint %b 0\n%bytes = OpIMul %uint %length %u4\n%f = OpConvertUToF %float %bytes\n%x = " + word3 + "%f %f %f %f\n"},
  };
  for (const std::string op : {"IAdd", "SMin", "UMin", "SMax", "UMax", "And", "Or", "Xor", "Exchange"}) {
    const bool is_signed = op.starts_with('S');
    cases.push_back({op, kRaw + (is_signed ? "I32" : "U32"), "        - {name: old, opcode: Atomic" + op + ", operands: [{handle: b}, {constant: 8}, {constant: " + (is_signed ? "-2" : "7") + "}]}\n" + Uses(std::string("opcode: Convert") + (is_signed ? "S" : "U") + "ToF, result_component_type: F32, operands: [{capture: old}]"),
                     Pointer("a", "%u2") + (is_signed ? "%m2 = OpBitcast %uint %nm2\n" : "") + "%wa = OpAtomic" + op + " %uint %pa %u1 %u0 " + (is_signed ? "%m2" : "%u7") + "\n" + (is_signed ? "%i = OpBitcast %int %wa\n%f = OpConvertSToF %float %i\n" : "%f = OpConvertUToF %float %wa\n") + "%x = " + word3 + "%f %f %f %f\n"});
  }
  return cases;
}

const std::string kGlobals = R"(%uint = OpTypeInt 32 0
%uvec2 = OpTypeVector %uint 2
%uvec4 = OpTypeVector %uint 4
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u2 = OpConstant %uint 2
%u3 = OpConstant %uint 3
%u4 = OpConstant %uint 4
%u5 = OpConstant %uint 5
%u6 = OpConstant %uint 6
%u7 = OpConstant %uint 7
%u9 = OpConstant %uint 9
%u10 = OpConstant %uint 10
%u11 = OpConstant %uint 11
%u13 = OpConstant %uint 13
%umax = OpConstant %uint 4294967295
%nm2 = OpConstant %int -2
%words = OpTypeRuntimeArray %uint
%block = OpTypeStruct %words
%to_block = OpTypePointer Uniform %block
%to_word = OpTypePointer Uniform %uint
%b = OpVariable %to_block Uniform
)";
const std::string kDecorations = "OpDecorate %words ArrayStride 4\nOpDecorate %block BufferBlock\nOpMemberDecorate %block 0 Offset 0\nOpDecorate %b DescriptorSet 3\nOpDecorate %b Binding 1\n";
const std::string kIndex = "%first = OpCompositeExtract %float %color 0\n%size = OpExtInst %float %glsl FAbs %first\n%moving = OpConvertFToU %uint %size\n";

std::string ByHand(const std::string& body, const std::string& value) {
  std::string all = kIndex + body;
  if (value == "%x3") all += "%z = OpCompositeExtract %float %x 2\n%xx = OpCompositeConstruct %vec4 %x %z\n%all = OpVectorTimesScalar %vec4 %xx %f2\nOpStore %out %all\n";
  if (value == "%x") all += "%all = OpVectorTimesScalar %vec4 %x %f2\nOpStore %out %all\n";
  if (value.empty()) all += "OpStore %out %color\n";
  return Added(all, kGlobals, kDecorations);
}

void TestCases() {
  for (const Case& test : Cases()) {
    std::string emit = test.emit;
    if (test.value == "%x3") emit = Replaced(emit, "operands: [{capture: x}", "operands: [{capture: x, components: xyzz}");
    const bool writes = !test.emit.contains("RawBufferLoad");
    const std::string recipe = Additions(std::format("    {}: [{{handle: b, set: 3, binding: 1, {}}}]\n", writes ? "uavs" : "textures", test.kind), kSum + "      emit:\n" + emit);
    for (const spv_target_env version : kVersions) CheckDoes(recipe, Assemble(Module(Color("OpStore %out %color\n")), version), Assemble(ByHand(test.wanted, test.value)), test.name);
  }
}

/// @brief Checks that a later rule reads what an earlier one has written to a
/// buffer, with the writes in order.
void TestAgain() {
  const std::string added = "    uavs: [{handle: b, set: 3, binding: 1, kind: StructuredBuffer, stride: 32, element_type: F32}]\n    outputs: [{handle: o, location: 0}]\n";
  const std::string step = "  - kind: apply_rule\n    rewrite_mode: ";
  const std::string recipe = Steps(step + "after\n    name: write\n    rule:\n" + kSum + R"(      emit:
        - {opcode: RawBufferStore, operands: [{handle: b}, {constant: 1}, {constant: 16}, {capture: sum}]}
        - {opcode: RawBufferStore, operands: [{handle: b, components: y}, {constant: 1}, {constant: 16}, {constant: 3}]}
)" + step + "after\n    name: read\n    rule:\n      match: {opcode: Store, operands: [{output: {location: 0}}, {capture: drawn}]}\n"
                                       + R"(      emit:
        - {name: x, opcode: RawBufferLoad, operands: [{handle: b, components: xyzw}, {constant: 1}, {constant: 16}]}
        - {opcode: StoreOutput, operands: [{handle: o}, {opcode: FAdd, operands: [{capture: x}, {constant: 1}]}]}
)",
                                   added);
  const std::string wanted = "%new = OpCompositeInsert %vec4 %three %color 1\n%all = OpFAdd %vec4 %new %one4\nOpStore %out %all\n";
  const std::string module = Module(Color("OpStore %out %color\n"));
  for (const spv_target_env version : kVersions) CheckSame(recipe, Assemble(module, version), Assemble(Added(wanted, "%three = OpConstant %float 3\n", ""), version), "a buffer is read again", {}, 1, 1);
}

/// @brief Checks where a load is inserted. A read-only buffer can be loaded
/// where the value is needed, a writable one only at the matched instruction.
void TestPlace() {
  const std::string body = "%x = OpCompositeExtract %float %color 0\n%flag = OpFOrdLessThan %bool %x %f1\nOpSelectionMerge %end None\nOpBranchConditional %flag %yes %end\n%yes = OpLabel\n%more = OpFMul %vec4 %color %color\nOpBranch %end\n%end = OpLabel\n%all = OpPhi %vec4 %color %entry %more %yes\nOpStore %out %all\n";
  const Bytes module = Assemble(Module(Color(body)));
  for (const bool writable : {false, true}) {
    // The match is in the branch, so the load must be there too.
    const std::string recipe = Steps("  - kind: apply_rule\n    name: rule\n    rule:\n      match: {opcode: FMul, capture: product}\n      emit:\n        - {name: x, opcode: RawBufferLoad, operands: [{handle: b, components: xyzw}, {constant: 0}]}\n        - {opcode: FAdd, operands: [{capture: product}, {capture: x}], replace_captured: product}\n", std::format("    {}: [{{handle: b, set: 3, binding: 1, kind: RawBuffer, element_type: F32}}]\n", writable ? "uavs" : "textures"));
    const auto report = Run(recipe, module);
    Check(report.has_value(), report ? "" : report.error());
    if (!report) continue;
    CheckValid(report->output_bytes, "a read in a branch");
    const std::string text = TextOf(report->output_bytes);
    Check(text.find("OpFMul") < text.find("OpAccessChain") && text.find("OpAccessChain") < text.find("OpPhi"), "the load is inserted in the branch");
  }
  // The replaced value is also used before the matched instruction, so a load
  // that must stay at the match comes too late.
  const std::string early = "%half4 = OpFMul %vec4 %color %color\n%sum2 = OpFAdd %vec4 %half4 %one4\nOpStore %out1 %half4\nOpStore %out %sum2\n";
  for (const bool writable : {false, true}) {
    const std::string recipe = Steps("  - kind: apply_rule\n    name: rule\n    rule:\n      match: {opcode: FAdd, operands: [{capture: product, opcode: FMul}, {constant: 1}]}\n      emit:\n        - {opcode: RawBufferLoad, operands: [{handle: b, components: xyzw}, {constant: 0}], replace_captured: product}\n", std::format("    {}: [{{handle: b, set: 3, binding: 1, kind: RawBuffer, element_type: F32}}]\n", writable ? "uavs" : "textures"));
    const auto report = Run(recipe, Assemble(Module(Color(early))));
    Check(writable ? !report && report.error().contains("can't replace 'product': the replaced value is also used before the instruction that replaces it") : report.has_value(), std::format("a {} buffer: {}", writable ? "writable" : "read-only", report ? "it is read early" : report.error()));
  }
}

// ── The shader's own ────────────────────────────────────────────────────────

std::string AtEnd(const std::string& emit) { return OwnRule("opcode: Return, entry_point: true", emit, "before"); }
/// @brief Builds a rule that only captures, for a later rule.
std::string Finds(const std::string& match, const std::string& name = "find") { return "  - kind: apply_rule\n    name: " + name + "\n    rewrite_mode: none\n    required: true\n    rule:\n      match: {" + match + "}\n"; }

std::vector<OwnCase> OwnCases() {
  const std::string main = "%main = OpFunction";
  const std::string one = "%x9 = OpConstant %float 9 ";
  // A store uses the component types that the module declares for the buffer.
  const auto writes = [&](const std::string& name, const std::string& file, const std::string& found, const std::string& operands, const std::string& lines, const std::string& globals, const std::string& end = "OpReturn") {
    return OwnCase{name, file, Finds(found) + AtEnd("opcode: RawBufferStore, operands: [" + operands + "]"), {{end, lines + " " + end}, {main, globals + main}}};
  };
  const std::string item_target = "opcode: Load, operands: [{resource: {set: 1, binding: 14}, capture: buffer}]";
  const std::string raw_target = "opcode: Load, operands: [{resource: {set: 1, binding: 13}, capture: buffer}]";
  return {
      // Addressed by byte offset, through members of any type.
      writes("DXC: a member of an element", "resources_1", item_target, "{capture: buffer}, {constant: 2}, {constant: 20}, {constant: 9}", "%x1 = OpAccessChain %x5 %item_target %int_0 %int_2 %int_1 %int_1 OpStore %x1 %x9", one + "%x5 = OpTypePointer Uniform %float "),
      writes("DXC: two members of an element", "resources_1", item_target, "{capture: buffer, components: xy}, {constant: 2}, {constant: 24}, {constant: 9}", "%x1 = OpAccessChain %_ptr_Uniform_uint %item_target %int_0 %int_2 %int_2 OpStore %x1 %x9 %x2 = OpAccessChain %_ptr_Uniform_uint %item_target %int_0 %int_2 %int_3 OpStore %x2 %x9", "%x9 = OpConstant %uint 9 "),
      writes("DXC: a raw buffer", "resources_1", raw_target, "{capture: buffer}, {constant: 12}, {constant: 9}", "%x1 = OpAccessChain %_ptr_Uniform_uint %raw_target %int_0 %int_3 OpStore %x1 %x9", "%x9 = OpConstant %uint 9 "),
      {"DXC: a buffer that is only read", "resources_1", OwnRule("opcode: Load, capture: old, operands: [{resource: {set: 1, binding: 10}, capture: buffer}]", "opcode: RawBufferLoad, operands: [{capture: buffer, components: xyzw}, {constant: 5}, {constant: 0}], replace_captured: old"), {{"%items %int_0 %uint_2 %int_0", "%items %int_0 %uint_5 %int_0"}}},
      {"DXC: a value that is loaded", "resources_1", OwnRule("opcode: VectorTimesScalar, operands: [{resource: {set: 1, binding: 10}, capture: color}]", "opcode: RawBufferLoad, operands: [{capture: color, components: xyzw}, {constant: 5}, {constant: 0}], replace_captured: color"), {{"%items %int_0 %uint_2 %int_0", "%items %int_0 %uint_5 %int_0"}}},
      {"DXC: a cbuffer", "resources_1", OwnRule("opcode: Load, capture: old, operands: [{resource: {set: 1, binding: 16}, capture: buffer}]", "opcode: RawBufferLoad, operands: [{capture: buffer, components: xyzw}, {constant: 16}], replace_captured: old"), {{"%230 = OpLoad %v4float %229", "%y0 = OpAccessChain %x5 %Settings %int_1 %int_0 %y1 = OpAccessChain %x5 %Settings %int_1 %int_1 %y2 = OpAccessChain %x5 %Settings %int_2 %int_0 %y3 = OpAccessChain %x5 %Settings %int_2 %int_1 %z0 = OpLoad %float %y0 %z1 = OpLoad %float %y1 %z2 = OpLoad %float %y2 %z3 = OpLoad %float %y3 %230 = OpCompositeConstruct %v4float %z0 %z1 %z2 %z3"}, {main, "%x5 = OpTypePointer Uniform %float " + main}}},
      writes("DXC: a row major matrix", "access_1", "opcode: Load, operands: [{resource: {binding: 13}, capture: buffer}]", "{capture: buffer, components: xyzw}, {constant: 1}, {constant: 24}, {constant: 9}", "%y0 = OpAccessChain %x5 %plain %int_0 %int_1 %uint_2 %int_0 %int_0 OpStore %y0 %x9 %y1 = OpAccessChain %x5 %plain %int_0 %int_1 %uint_2 %int_1 %int_0 OpStore %y1 %x9 %y2 = OpAccessChain %x5 %plain %int_0 %int_1 %uint_2 %int_0 %int_1 OpStore %y2 %x9 %y3 = OpAccessChain %x5 %plain %int_0 %int_1 %uint_2 %int_1 %int_1 OpStore %y3 %x9", one + "%x5 = OpTypePointer Uniform %float "),
      writes("glslang: a block with a matrix and an array", "access_3", "opcode: Store, operands: [{resource: {binding: 1}, capture: buffer}]", "{capture: buffer, components: xy}, {constant: 32}, {constant: 9}", "%y0 = OpAccessChain %_ptr_Uniform_float %header %int_1 %int_0 %int_1 OpStore %y0 %x9 %y1 = OpAccessChain %_ptr_Uniform_float %header %int_1 %int_1 %int_1 OpStore %y1 %x9", one),
      writes("glslang: an array after another member", "access_3", "opcode: Store, operands: [{resource: {binding: 1}, capture: buffer}]", "{capture: buffer}, {constant: 72}, {constant: 9}", "%y0 = OpAccessChain %_ptr_Uniform_float %header %int_2 %int_1 %int_2 OpStore %y0 %x9", one),
      writes("glslang: one buffer of an array", "access_3", "opcode: Store, operands: [{resource: {binding: 3}, capture: buffer}]", "{capture: buffer}, {constant: 8}, {constant: 9}", "%y0 = OpAccessChain %_ptr_Uniform_uint %many %int_1 %int_0 %int_2 OpStore %y0 %x9", "%x9 = OpConstant %uint 9 "),
      // Through a captured pointer, without an offset.
      {"glslang: what a pointer points to", "access_3", OwnRule("opcode: Store, operands: [{resource: {binding: 3}, capture: place}, {capture: value}]", "opcode: Store, operands: [{capture: place}, {opcode: IAdd, operands: [{opcode: Load, operands: [{capture: place}]}, {constant: 4}]}]", "after"), {{"OpStore %92 %91", "OpStore %92 %91 %x1 = OpLoad %uint %92 %x2 = OpIAdd %uint %x1 %uint_4 OpStore %92 %x2"}}},
      {"DXC: some components of a pointer", "resources_1", OwnRule("opcode: Store, operands: [{resource: {set: 1, binding: 14}, capture: place}, {capture: value}]", "opcode: Store, operands: [{capture: place, components: y}, {constant: 9}]", "after"), {{"OpStore %248 %247", "OpStore %248 %247 %x1 = OpAccessChain %x5 %248 %int_1 OpStore %x1 %x9"}, {main, one + "%x5 = OpTypePointer Uniform %float " + main}}},
      {"DXC: an atomic on a pointer", "resources_1", OwnRule("opcode: Store, operands: [{resource: {set: 1, binding: 13}, capture: place}]", "opcode: AtomicUMax, operands: [{capture: place}, {constant: 6}]", "after"), {{"OpStore %246 %uint_7", "OpStore %246 %uint_7 %x1 = OpAtomicUMax %uint %246 %uint_1 %uint_0 %uint_6"}}},
      {"DXC: an atomic on another word", "resources_1", Finds(raw_target) + AtEnd("opcode: AtomicIAdd, operands: [{capture: buffer}, {constant: 28}, {constant: 6}]"), {{"OpReturn", "%x1 = OpAccessChain %_ptr_Uniform_uint %raw_target %int_0 %uint_7 %x2 = OpAtomicIAdd %uint %x1 %uint_1 %uint_0 %uint_6 OpReturn"}}},
      {"DXC: exchange a float", "resources_1", Finds(item_target) + AtEnd("opcode: AtomicExchange, operands: [{capture: buffer}, {constant: 1}, {constant: 0}, {constant: 9}]"), {{"OpReturn", "%x1 = OpAccessChain %x5 %item_target %int_0 %int_1 %int_0 %int_0 %x2 = OpAtomicExchange %float %x1 %uint_1 %uint_0 %x9 OpReturn"}, {main, one + "%x5 = OpTypePointer Uniform %float " + main}}},
      // The length of a runtime array, also of one that follows another member.
      {"DXC: a number of elements", "resources_1", Finds("opcode: Load, operands: [{resource: {set: 1, binding: 10}, capture: buffer}]") + AtEnd("opcode: RawBufferStore, operands: [{capture: out}, {constant: 0}, {opcode: ArrayLength, operands: [{capture: buffer}]}]").insert(0, Finds(Replaced(raw_target, "capture: buffer", "capture: out"), "out")), {{"OpReturn", "%x1 = OpArrayLength %uint %items 0 %x2 = OpAccessChain %_ptr_Uniform_uint %raw_target %int_0 %int_0 OpStore %x2 %x1 OpReturn"}}},
      {"glslang: a number of elements after another member", "access_3", Finds("opcode: Store, operands: [{resource: {binding: 1}, capture: buffer}]") + AtEnd("opcode: Store, operands: [{capture: buffer}, {opcode: ArrayLength, operands: [{capture: buffer}]}]"), {{"OpReturn", "%x1 = OpArrayLength %uint %header 2 OpStore %81 %x1 OpReturn"}}},
      // Shared memory.
      {"DXC: shared memory", "access_1", OwnRule("opcode: AtomicIAdd, capture: old, operands: [{capture: count}, {constant: 2}]", "opcode: AtomicUMax, operands: [{capture: count}, {constant: 9}]", "after"), {{"%92 = OpAtomicIAdd %uint %shared_count %uint_2 %uint_0 %uint_1", "%92 = OpAtomicIAdd %uint %shared_count %uint_2 %uint_0 %uint_1 %x1 = OpAtomicUMax %uint %shared_count %uint_2 %uint_0 %x9"}, {main, "%x9 = OpConstant %uint 9 " + main}}},
      {"DXC: write shared memory", "access_1", OwnRule("opcode: Store, operands: [{capture: place}, {opcode: FAdd}]", "opcode: Store, operands: [{capture: place, components: z}, {opcode: Load, operands: [{capture: place, components: x}]}]", "after"), {{"OpStore %91 %90", "OpStore %91 %90 %x1 = OpAccessChain %x5 %91 %uint_0 %x2 = OpAccessChain %x5 %91 %uint_2 %x3 = OpLoad %float %x1 OpStore %x2 %x3"}, {main, "%x5 = OpTypePointer Workgroup %float " + main}}, {{"PointerWorkgroup", "0"}}},
      {"DXC: write shared memory with the Vulkan memory model", "access_2", OwnRule("opcode: Store, operands: [{capture: place}, {opcode: FAdd}]", "opcode: Store, operands: [{capture: place, components: z}, {opcode: Load, operands: [{capture: place, components: x}]}]", "after"), {{"OpStore %92 %91 MakePointerAvailable|NonPrivatePointer %uint_2", "OpStore %92 %91 MakePointerAvailable|NonPrivatePointer %uint_2 %x1 = OpAccessChain %x5 %92 %uint_0 %x2 = OpAccessChain %x5 %92 %uint_2 %x3 = OpLoad %float %x1 MakePointerVisible|NonPrivatePointer %uint_2 OpStore %x2 %x3 MakePointerAvailable|NonPrivatePointer %uint_2"}, {main, "%x5 = OpTypePointer Workgroup %float " + main}}, {{"MakePointerAvailable|NonPrivatePointer %uint_2", "2"}, {"MakePointerVisible|NonPrivatePointer %uint_2", "3"}}},
      // With the Vulkan memory model, an access must have the same memory
      // operands as the shader's own.
      {"DXC: a coherent buffer and the Vulkan memory model", "access_2", Finds("opcode: Load, operands: [{resource: {binding: 12}, capture: buffer}]") + AtEnd("opcode: RawBufferStore, operands: [{capture: buffer}, {constant: 1}, {constant: 16}, {constant: 9}]"), {{"OpReturn", "%y0 = OpAccessChain %_ptr_StorageBuffer_uint %items %int_0 %int_1 %int_1 %int_0 OpStore %y0 %x9 MakePointerAvailable|NonPrivatePointer %uint_5 OpReturn"}, {main, "%x9 = OpConstant %uint 9 " + main}}, {{"MakePointerAvailable|NonPrivatePointer %uint_5", "2"}}},
      {"DXC: another buffer and the Vulkan memory model", "access_2", Finds("opcode: Load, operands: [{resource: {binding: 13}, capture: buffer}]") + AtEnd("opcode: RawBufferStore, operands: [{capture: buffer}, {constant: 1}, {constant: 16}, {constant: 9}]"), {{"OpReturn", "%y0 = OpAccessChain %_ptr_StorageBuffer_uint %plain %int_0 %int_1 %int_1 %int_0 OpStore %y0 %x9 NonPrivatePointer OpReturn"}, {main, "%x9 = OpConstant %uint 9 " + main}}, {{"MakePointerAvailable|NonPrivatePointer %uint_5", "1"}, {" NonPrivatePointer", "1"}}},
      {"DXC: a buffer that is only read and the Vulkan memory model", "access_2", OwnRule("opcode: Load, capture: old, operands: [{resource: {binding: 8}, capture: buffer}]", "opcode: RawBufferLoad, operands: [{capture: buffer}, {constant: 8}], replace_captured: old"), {{"%raws %25 %uint_0 %86", "%raws %25 %uint_0 %uint_2"}}, {{" NonPrivatePointer", "0"}, {" NonUniform", "4"}}},
      {"glslang: a coherent buffer of an array", "access_4", Finds("opcode: Store, operands: [{resource: {binding: 3}, capture: buffer}]") + AtEnd("opcode: AtomicIAdd, operands: [{capture: buffer}, {constant: 8}, {constant: 9}]"), {{"OpReturn", "%y0 = OpAccessChain %_ptr_StorageBuffer_uint %many %int_1 %int_0 %int_2 %y1 = OpAtomicIAdd %uint %y0 %uint_5 %uint_0 %x9 OpReturn"}, {main, "%x9 = OpConstant %uint 9 " + main}}},
  };
}

/// @brief Builds a module that has its own buffer, UAV and texture. `writable`
/// is for the buffer.
std::string WithOwn(const std::string& body, bool writable = true) {
  const std::string globals = R"(%uint = OpTypeInt 32 0
%ivec2 = OpTypeVector %int 2
%u0 = OpConstant %uint 0
%at = OpConstantComposite %ivec2 %n1 %n1
%mat2 = OpTypeMatrix %vec2 2
%colors = OpTypeRuntimeArray %vec4
%block = OpTypeStruct %uint %mat2 %colors
%to_block = OpTypePointer Uniform %block
%to_vec4 = OpTypePointer Uniform %vec4
%to_uint = OpTypePointer Uniform %uint
%own = OpVariable %to_block Uniform
%image = OpTypeImage %float 2D 0 0 0 2 R32f
%to_image = OpTypePointer UniformConstant %image
%target = OpVariable %to_image UniformConstant
%texture = OpTypeImage %float 2D 0 0 0 1 Unknown
%sampled = OpTypeSampledImage %texture
%to_sampled = OpTypePointer UniformConstant %sampled
%tex = OpVariable %to_sampled UniformConstant
)";
  std::string decorations = R"(OpDecorate %colors ArrayStride 16
OpDecorate %block BufferBlock
OpMemberDecorate %block 0 Offset 0
OpMemberDecorate %block 1 Offset 16
OpMemberDecorate %block 1 MatrixStride 16
OpMemberDecorate %block 1 RowMajor
OpMemberDecorate %block 2 Offset 48
OpDecorate %own DescriptorSet 0
OpDecorate %own Binding 0
OpDecorate %target DescriptorSet 0
OpDecorate %target Binding 1
OpDecorate %tex DescriptorSet 0
OpDecorate %tex Binding 2
)";
  if (!writable) decorations += "OpDecorate %own NonWritable\n";
  return Added(body, globals, decorations);
}

const std::string kReadsOwn = "%place = OpAccessChain %to_vec4 %own %n2 %n1\n%stored = OpLoad %vec4 %place\n%product = OpFMul %vec4 %stored %color\n%all = OpFAdd %vec4 %product %one4\n";

/// @brief Checks where a load is inserted, as TestPlace() does, for a buffer of
/// the shader that the rule captures.
void TestOwnPlace() {
  for (const bool writable : {false, true}) {
    const std::string recipe = Steps(OwnRule("opcode: FAdd, operands: [{opcode: FMul, capture: product, operands: [{resource: {binding: 0}, capture: buffer}]}, {constant: 1}]", "opcode: RawBufferLoad, operands: [{capture: buffer, components: xyzw}, {constant: 48}], replace_captured: product"));
    const Bytes module = Assemble(WithOwn((kReadsOwn + "OpStore %out %all\n"), writable));
    const Bytes early = Assemble(WithOwn((Replaced(kReadsOwn, "%all", "OpStore %out1 %product\n%all") + "OpStore %out %all\n"), writable));
    const auto report = Run(Replaced(recipe, "opcode: FAdd, operands: [{opcode: FMul, capture: product, operands: [{resource: {binding: 0}, capture: buffer}]}, {constant: 1}]", "opcode: FMul, capture: product, operands: [{resource: {binding: 0}, capture: buffer}]"), module);
    Check(report && report->modified, "a buffer of the shader is read" + (report ? "" : ": " + report.error()));
    if (writable)
      CheckError(recipe, early, "can't replace 'product': the replaced value is also used before the instruction that replaces it");
    else
      Check(Run(recipe, early).has_value(), "a buffer that is only read can be read early");
  }
}

/// @brief Matches the shader's writable buffer and a read-only one with the
/// same rule. The insertion point must be right for each match.
void TestPlaceOfEachMatch() {
  const auto module = [](const std::string& body, const std::string& functions = "", const std::string& end = "") {
    const std::string text = Replaced(Replaced(WithOwn(body), "%own = OpVariable", "%two4 = OpConstantComposite %vec4 %f2 %f2 %f2 %f2\n%helper_type = OpTypeFunction %vec4 %vec4\n%plain = OpVariable %to_block Uniform\n%own = OpVariable"), "%main = OpFunction", functions + "%main = OpFunction");
    return Assemble(Replaced(text, "OpDecorate %own Binding 0\n", "OpDecorate %own Binding 0\nOpDecorate %plain DescriptorSet 0\nOpDecorate %plain Binding 3\nOpDecorate %plain NonWritable\n") + end);
  };
  const std::string read = "%plain_place = OpAccessChain %to_vec4 %plain %n2 %n1\n%read = OpLoad %vec4 %plain_place\n";
  const std::string load = "%place = OpAccessChain %to_vec4 %own %n2 %n1\n%stored = OpLoad %vec4 %place\n";
  const auto all = [](const std::string& match, const std::string& emit) { return Steps(Replaced(OwnRule(match, emit), "required: true", "required: true\n    match_mode: match_all")); };
  // The load of a writable buffer must stay at the subtraction, which uses the
  // product itself. The load of a read-only buffer can move up to the product.
  const std::string early = all("opcode: FSub, operands: [{opcode: FMul, capture: product}, {resource: {resource_kind: StructuredBuffer}, capture: value}]", "opcode: Load, operands: [{capture: value}], replace_captured: product");
  const std::string plain = read + "%product1 = OpFMul %vec4 %color %color\n%rest1 = OpFSub %vec4 %product1 %read\n";
  const std::string own = load + "%product2 = OpFMul %vec4 %color %input\nOpStore %place %one4\n%rest2 = OpFSub %vec4 %product2 %stored\n";
  const std::string both = "%all = OpFAdd %vec4 %rest1 %rest2\nOpStore %out %all\n";
  for (const std::string& body : {plain + own, own + plain}) CheckError(early, module(body + both), "can't replace 'product': the replaced value is also used before the instruction that replaces it");
  CheckDoes(early, module(plain + "OpStore %out %rest1\n"), module("OpStore %out %zero4\n"), "only a buffer that isn't written");

  // The function is also called with other values, so the emit can only go
  // after the call. That is allowed for the read-only buffer.
  const std::string sum = all("opcode: FAdd, capture: sum, operands: [{resource: {resource_kind: StructuredBuffer}, capture: value}, {constant: 1}]", "opcode: FMul, operands: [{opcode: Load, operands: [{capture: value}]}, {constant: 2}], replace_captured: sum");
  const auto helper = [](const std::string& then) { return "%helper = OpFunction %vec4 None %helper_type\n%value = OpFunctionParameter %vec4\n%start = OpLabel\n%helped = OpFAdd %vec4 %value %one4\n" + then + "OpReturnValue %helped\nOpFunctionEnd\n"; };
  const std::string calls = read + "%call1 = OpFunctionCall %vec4 %helper %read\n%call2 = OpFunctionCall %vec4 %helper %color\n%calls = OpFAdd %vec4 %call1 %call2\n" + load + "OpStore %place %color\n%sum = OpFAdd %vec4 %stored %one4\n%all = OpFAdd %vec4 %calls %sum\nOpStore %out %all\n";
  const std::string wanted = Replaced(Replaced(calls, "%call1 = OpFunctionCall %vec4 %helper %read", "%call1 = OpFMul %vec4 %read %two4"), "%sum = OpFAdd %vec4 %stored %one4", "%again = OpLoad %vec4 %place\n%sum = OpFMul %vec4 %again %two4");
  CheckDoes(sum, module(calls, helper("")), module(wanted, helper("")), "a function before the shader's main");
  CheckDoes(sum, module(calls, "", helper("")), module(wanted, "", helper("")), "a function after the shader's main");

  // The function writes the buffer that the caller has loaded from, so a load
  // after the call would come too late.
  const std::string writes = helper("%inside = OpAccessChain %to_vec4 %own %n2 %n1\nOpStore %inside %one4\n");
  const std::string call1 = "%call1 = OpFunctionCall %vec4 %helper %read\n";
  const std::string call2 = "%call2 = OpFunctionCall %vec4 %helper %stored\n";
  for (const std::string& body : {call1 + call2, call2 + call1}) {
    CheckError(sum, module(read + load + body + "%all = OpFAdd %vec4 %call1 %call2\nOpStore %out %all\n", writes), "apply_rule 'rule': can't emit 'Load': 'value' isn't a pointer to a buffer or to shared memory");
  }
}

/// @brief Checks accesses through a capture that holds only some components of
/// what the shader loads. The other components must not be read or written.
void TestOwnNumbers() {
  const auto recipe = [](const std::string& emit, bool replaces = false, const std::string& resource = "resource: {binding: 0}, ") {
    return Steps(OwnRule("opcode: FMul, capture: product, operands: [{" + resource + "capture: part}, {constant: 2}]", emit + (replaces ? ", replace_captured: product" : ""), replaces ? "replace" : "after"));
  };
  const auto body = [](const std::string& part, const std::string& scale, const std::string& then, const std::string& result = "%product") {
    const bool one = scale == "%f2";
    return "%place = OpAccessChain %to_vec4 %own %n2 %n1\n%stored = OpLoad %vec4 %place\n%part = " + part + "\n%product = OpFMul " + (one ? "%float" : "%vec2") + " %part " + scale + "\n" + then + (one ? "%all = OpCompositeConstruct %vec4 " + result + " %f1 %f1 %f1\n" : "%all = OpCompositeConstruct %vec4 " + result + " %f1 %f1\n") + "OpStore %out %all\n";
  };
  const auto module = [](const std::string& text) { return Assemble(Replaced(WithOwn(text), "%own = OpVariable", "%two = OpConstantComposite %vec2 %f2 %f2\n%f9 = OpConstant %float 9\n%f3 = OpConstant %float 3\n%to_float = OpTypePointer Uniform %float\n%u1 = OpConstant %uint 1\n%own = OpVariable")); };
  const std::string y = "OpCompositeExtract %float %stored 1";
  const std::string zy = "OpVectorShuffle %vec2 %stored %stored 2 1";
  const std::string to_y = "%py = OpAccessChain %to_float %place %n1\n";
  const std::string to_z = "%pz = OpAccessChain %to_float %place %n2\n";
  const auto one = [&](const std::string& emit, bool replaces, const std::string& then, const std::string& result = "%product") { CheckDoes(recipe(emit, replaces), module(body(y, "%f2", "")), module(body(y, "%f2", then, result)), emit); };
  const auto two = [&](const std::string& emit, bool replaces, const std::string& then, const std::string& result = "%product") { CheckDoes(recipe(emit, replaces), module(body(zy, "%two", "")), module(body(zy, "%two", then, result)), emit); };
  one("opcode: Store, operands: [{capture: part}, {constant: 9}]", false, to_y + "OpStore %py %f9\n");
  one("opcode: Store, operands: [{capture: part, components: x}, {capture: product}]", false, to_y + "OpStore %py %product\n");
  for (const std::string components : {"", ", components: x"}) one("opcode: Load, operands: [{capture: part" + components + "}]", true, to_y + "%read = OpLoad %float %py\n", "%read");
  one("opcode: AtomicExchange, operands: [{capture: part}, {constant: 9}]", false, to_y + "%old = OpAtomicExchange %float %py %u1 %u0 %f9\n");
  two("opcode: Store, operands: [{capture: part}, {constant: [9, 3]}]", false, to_z + to_y + "OpStore %pz %f9\nOpStore %py %f3\n");
  two("opcode: Store, operands: [{capture: part, components: y}, {constant: 9}]", false, to_y + "OpStore %py %f9\n");
  two("opcode: Load, operands: [{capture: part}]", true, to_z + to_y + "%rz = OpLoad %float %pz\n%ry = OpLoad %float %py\n%read = OpCompositeConstruct %vec2 %rz %ry\n", "%read");
  two("opcode: AtomicExchange, operands: [{capture: part, components: y}, {constant: 9}]", false, to_y + "%old = OpAtomicExchange %float %py %u1 %u0 %f9\n");
  // A component of a matrix that is loaded whole, and of a structure element.
  const std::string pointers = "%to_mat2 = OpTypePointer Uniform %mat2\n%own = OpVariable";
  const auto with_matrix = [&](const std::string& then) { return Assemble(Replaced(Replaced(WithOwn("%place = OpAccessChain %to_mat2 %own %n1\n%stored = OpLoad %mat2 %place\n%part = OpCompositeExtract %float %stored 1 0\n%product = OpFMul %float %part %f2\n" + then + "%all = OpCompositeConstruct %vec4 %product %f1 %f1 %f1\nOpStore %out %all\n"), "%own = OpVariable", pointers), "%own = OpVariable", "%f9 = OpConstant %float 9\n%to_float = OpTypePointer Uniform %float\n%own = OpVariable")); };
  const std::string nine = "opcode: Store, operands: [{capture: part}, {constant: 9}]";
  CheckDoes(recipe(nine), with_matrix(""), with_matrix("%number = OpAccessChain %to_float %place %n1 %n0\nOpStore %number %f9\n"), "a number of a matrix");
  const auto with_item = [&](const std::string& part, const std::string& then, const std::string& decoration = "") {
    const std::string text = WithOwn("%place = OpAccessChain %to_item %own %n2 %n1\n%stored = OpLoad %item %place\n%part = OpCompositeExtract %float %stored " + part + "\n%product = OpFMul %float %part %f2\n" + then + "%all = OpCompositeConstruct %vec4 %product %f1 %f1 %f1\nOpStore %out %all\n");
    const std::string typed = Replaced(Replaced(text, "%colors = OpTypeRuntimeArray %vec4", "%item = OpTypeStruct %vec3 %float\n%colors = OpTypeRuntimeArray %item"), "%own = OpVariable", "%to_item = OpTypePointer Uniform %item\n%f9 = OpConstant %float 9\n%to_float = OpTypePointer Uniform %float\n%own = OpVariable");
    return Assemble(Replaced(typed, "OpDecorate %block BufferBlock\n", "OpDecorate %block BufferBlock\nOpMemberDecorate %item 0 Offset 0\nOpMemberDecorate %item 1 Offset 12\n" + decoration));
  };
  CheckDoes(recipe(nine), with_item("1", ""), with_item("1", "%number = OpAccessChain %to_float %place %n1\nOpStore %number %f9\n"), "a member of an element");
  CheckDoes(recipe(nine), with_item("0 2", ""), with_item("0 2", "%number = OpAccessChain %to_float %place %n0 %n2\nOpStore %number %f9\n"), "a number of an element's member");
  // A block that is loaded whole, with a NonWritable member.
  const auto with_block = [&](const std::string& part) {
    const std::string text = Replaced(WithOwn("%stored = OpLoad %block %own\n%part = OpCompositeExtract %float %stored " + part + "\n%product = OpFMul %float %part %f2\n%all = OpCompositeConstruct %vec4 %product %f1 %f1 %f1\nOpStore %out %all\n"), "%colors = OpTypeRuntimeArray %vec4", "%colors = OpTypeArray %vec4 %n2");
    return Assemble(Replaced(text, "OpMemberDecorate %block 2 Offset 48\n", "OpMemberDecorate %block 2 Offset 48\nOpMemberDecorate %block 2 NonWritable\n"));
  };
  Check(Run(recipe(nine), with_block("1 0 1")).has_value(), "a member of a loaded block is written");
  CheckError(recipe(nine), with_block("2 1 3"), "apply_rule 'rule': can't emit 'Store': 'part' is read-only (NonWritable)");

  const auto fails = [&](const std::string& emit, const std::string& part, const std::string& message) { CheckError(recipe(emit, false, ""), module(body(part, part.contains("%vec2") ? "%two" : "%f2", "")), "apply_rule 'rule': can't emit " + message); };
  fails("opcode: Store, operands: [{capture: part, components: y}, {constant: 9}]", y, "'Store': 'part' has 1 components and no 'y'");
  fails("opcode: Store, operands: [{capture: part}, {constant: [1, 2]}]", y, "'Store': the value has 2 components, not 1");
  fails("opcode: AtomicExchange, operands: [{capture: part}, {constant: 9}]", zy, "'AtomicExchange': 'part' is a vector, components picks one of its numbers");
  fails(nine, "OpVectorShuffle %vec2 %stored %stored 1 1", "'Store': 'part' has the same number twice");
  fails(nine, "OpVectorShuffle %vec2 %stored %color 1 4", "'Store': 'part' is made of parts of other values");
  fails(nine, "OpCompositeConstruct %vec2 %f1 %f2", "'Store': 'part' isn't a pointer to a buffer or to shared memory");
}

// ── Barriers ────────────────────────────────────────────────────────────────

/// @brief Checks the counterparts of D3D's `sync`, with the scopes and
/// semantics that DXC emits.
void TestBarriers(const std::filesystem::path& folder) {
  struct Barrier {
    std::string sync;
    std::string operands;
    std::string glsl;  ///< The expected instruction, with literals for the ids of constants.
    std::string vulkan;
  };
  const Barrier barriers[] = {
      {"sync_g_t", "ControlBarrier, operands: [{constant: 2}, {constant: 2}, {constant: 264}]", "OpControlBarrier 2 2 264", "OpControlBarrier 2 2 24840"},
      {"sync_ugroup_t", "ControlBarrier, operands: [{constant: 2}, {constant: 2}, {constant: 2120}]", "OpControlBarrier 2 2 2120", "OpControlBarrier 2 2 26696"},
      {"sync_uglobal_g_t", "ControlBarrier, operands: [{constant: 2}, {constant: 1}, {constant: 2376}]", "OpControlBarrier 2 1 2376", "OpControlBarrier 2 5 26952"},
      {"sync_t", "ControlBarrier, operands: [{constant: 2}, {constant: 2}, {constant: 0}]", "OpControlBarrier 2 2 0", "OpControlBarrier 2 2 0"},
      {"sync_g", "MemoryBarrier, operands: [{constant: 2}, {constant: 264}]", "OpMemoryBarrier 2 264", "OpMemoryBarrier 2 24840"},
      {"sync_uglobal", "MemoryBarrier, operands: [{constant: 1}, {constant: 2120}]", "OpMemoryBarrier 1 2120", "OpMemoryBarrier 5 26696"},
      {"an acquire", "MemoryBarrier, operands: [{constant: 1}, {constant: 66}]", "OpMemoryBarrier 1 66", "OpMemoryBarrier 5 16450"},
      {"a release", "MemoryBarrier, operands: [{constant: 1}, {constant: 68}]", "OpMemoryBarrier 1 68", "OpMemoryBarrier 5 8260"},
  };
  for (const Barrier& barrier : barriers) {
    const std::string recipe = Steps(OwnRule("opcode: ControlBarrier", "opcode: " + barrier.operands, "after"));
    for (const bool is_vulkan : {false, true}) {
      const spv_target_env version = is_vulkan ? SPV_ENV_UNIVERSAL_1_6 : SPV_ENV_UNIVERSAL_1_0;
      const std::string text = ReadText(folder / (is_vulkan ? "access_2.spvasm" : "access_3.spvasm"));
      std::string wanted;
      std::string constants;
      int count = 0;
      for (const char letter : (is_vulkan ? barrier.vulkan : barrier.glsl) + " ") {
        if (letter >= '0' && letter <= '9' && wanted.ends_with(' ')) {
          ++count;
          wanted += "%y" + std::to_string(count);
          constants += "%y" + std::to_string(count) + " = OpConstant %uint ";
        }
        (count != 0 ? constants : wanted) += letter;
        if (letter == ' ' && count != 0) wanted += ' ';
      }
      const std::string before = "OpControlBarrier %uint_2 %uint_2 %uint_264";
      CheckDoes(recipe, Assemble(text, version), Assemble(Replaced(Replaced(text, before, before + " " + wanted), "%main = OpFunction", constants + " %main = OpFunction"), version), barrier.sync);
    }
  }
  // Other stages have no workgroups, but can use a barrier with device scope.
  const Bytes pixel = Assemble(Module(Color("OpStore %out %color\n")));
  const auto barrier = [&](const std::string& emit) { return Rule(kSum + "      emit: [{opcode: " + emit + "}]\n"); };
  const auto made = Run(barrier("MemoryBarrier, operands: [{constant: 1}, {constant: 2120}]"), pixel);
  Check(made.has_value(), made ? "" : made.error());
  if (made) CheckValid(made->output_bytes, "a barrier in a pixel shader");
  CheckError(barrier("ControlBarrier, operands: [{constant: 2}, {constant: 2}, {constant: 264}]"), pixel, "can't emit 'ControlBarrier': only a compute shader has groups");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 2}, {constant: 264}]"), pixel, "can't emit 'MemoryBarrier': only a compute shader has groups");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 5}, {constant: 72}]"), pixel, "can't emit 'MemoryBarrier': the scope 5 (queue family) needs the Vulkan memory model, 1 is the device");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 3}, {constant: 72}]"), pixel, "can't emit 'MemoryBarrier': operand 0 is 3, not the scope 1 (device) or 2 (group)");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 1}, {constant: 0}]"), pixel, "can't emit 'MemoryBarrier': operand 1 is 0, not an order (2, 4 or 8) and the memory it is for (64: buffers, 256: shared memory, 2048: textures)");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 1}, {constant: 8}]"), pixel, "can't emit 'MemoryBarrier': operand 1 is 8, not an order");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 1}, {constant: 76}]"), pixel, "can't emit 'MemoryBarrier': operand 1 is 76, not an order");
  CheckError(barrier("MemoryBarrier, operands: [{constant: 1}, {constant: 1096}]"), pixel, "can't emit 'MemoryBarrier': operand 1 is 1096, not an order");
  CheckError(barrier("MemoryBarrier, operands: [" + kMoving + ", {constant: 72}]"), pixel, "can't emit 'MemoryBarrier': operand 0 isn't a constant");
  const Bytes compute = Assemble(ReadText(folder / "access_1.spvasm"));
  CheckError(Steps(OwnRule("opcode: ControlBarrier", "opcode: ControlBarrier, operands: [{constant: 1}, {constant: 1}, {constant: 72}]", "after")), compute, "can't emit 'ControlBarrier': operand 0 is 1, threads can only wait for their group (2)");
}

// ── What can't be done ──────────────────────────────────────────────────────

void TestErrors(const std::filesystem::path& folder) {
  const std::string added = R"(    textures:
      - {handle: read, set: 3, binding: 1, kind: RawBuffer, element_type: U32}
      - {handle: t, set: 3, binding: 2}
    uavs:
      - {handle: raw, set: 3, binding: 3, kind: RawBuffer, element_type: U32}
      - {handle: floats, set: 3, binding: 4, kind: RawBuffer, element_type: F32}
      - {handle: items, set: 3, binding: 5, kind: StructuredBuffer, stride: 16, element_type: F32}
)";
  const Bytes module = Assemble(WithOwn((kReadsOwn + "OpStore %out %all\n")));
  const auto fails = [&](const std::string& emit, const std::string& message) { CheckError(Additions(added, kSum + "      emit: [{opcode: " + emit + "}]\n"), module, message); };
  const auto loads = [&](const std::string& operands, const std::string& message) {
    CheckError(Additions(added, kSum + "      emit: [{opcode: RawBufferLoad, operands: [" + operands + "], replace_captured: sum}]\n"), module, "can't emit 'RawBufferLoad': " + message);
  };
  loads("{handle: t}, {constant: 0}", "'t' isn't a buffer");
  loads("{capture: sum}, {constant: 0}", "'sum' isn't a buffer");
  loads("{constant: 0}, {constant: 0}", "operand 0 isn't a buffer");
  loads("{handle: read}, {constant: 0}, {constant: 0}", "'read' has no elements, so it only needs an offset");
  loads("{handle: items}, {constant: 0}", "'items' has elements, so it needs an element and an offset in it");
  loads("{handle: items}, {constant: 0}, {constant: 16}", "the offset 16 is outside of an element of 'items', which has 16 bytes");
  loads("{handle: items, components: xyzw}, {constant: 0}, {constant: 8}", "'items': there is no number at the offset 16");
  loads("{handle: read}, {constant: 2}", "'read': there is no number at the offset 2");
  loads("{handle: read}, {constant: -4}", "operand 1 is -4, below 0");
  loads("{handle: read}, {constant: [0, 4]}", "operand 1 has 2 components, not one");
  loads("{handle: read}, {capture: sum, components: x}", "operand 1 has the wrong type");
  fails("RawBufferStore, operands: [{handle: read}, {constant: 0}, {constant: 0}]", "can't emit 'RawBufferStore': 'read' is read-only (NonWritable)");
  fails("RawBufferStore, operands: [{handle: raw}, {constant: 0}, {capture: sum}]", "can't emit 'RawBufferStore': the value has another type than 'raw'");
  fails("RawBufferStore, operands: [{handle: floats, components: xyz}, {constant: 0}, {capture: sum}]", "can't emit 'RawBufferStore': the value has 4 components, not 3");
  fails("RawBufferStore, operands: [{handle: floats, components: xx}, {constant: 0}, {constant: 0}]", "can't emit 'RawBufferStore': 'floats' has the component 'x' twice");
  fails("Store, operands: [{handle: raw}, {constant: 0}]", "can't emit 'Store': 'raw' is a whole buffer, only RawBufferLoad and RawBufferStore take one");
  fails("Store, operands: [{capture: sum}, {constant: 0}]", "can't emit 'Store': 'sum' isn't a pointer to a buffer or to shared memory");
  fails("AtomicIAdd, operands: [{handle: read}, {constant: 0}, {constant: 1}]", "can't emit 'AtomicIAdd': 'read' is read-only (NonWritable)");
  fails("AtomicIAdd, operands: [{handle: floats}, {constant: 0}, {constant: 1}]", "can't emit 'AtomicIAdd': it doesn't work with floats");
  fails("AtomicIAdd, operands: [{handle: raw, components: xy}, {constant: 0}, {constant: 1}]", "can't emit 'AtomicIAdd': it works with one number");
  fails("AtomicIAdd, operands: [{handle: raw}, {constant: 1}]", "can't emit 'AtomicIAdd': 'raw' is a whole buffer, only RawBufferLoad and RawBufferStore take one");
  fails("AtomicIAdd, operands: [{handle: raw}, {constant: 0}, {constant: 1}, {image_operand: Sample, constant: 0}]", "can't emit 'AtomicIAdd': only a texture has samples");
  fails("AtomicIAdd, operands: [{handle: raw}]", "'AtomicIAdd' has 2 to 4 operands, not 1");
  fails("AtomicISub, operands: [{handle: raw}, {constant: 0}, {constant: 1}]", "'AtomicISub' can't be emitted");
  CheckError(Additions(added, kSum + "      emit: [{opcode: ArrayLength, operands: [{handle: t}], replace_captured: sum}]\n"), module, "can't emit 'ArrayLength': 't' isn't a buffer");

  // The shader's own buffers.
  const auto own = [&](const std::string& emit, const std::string& message, const std::string& match = "opcode: Load, operands: [{resource: {binding: 0}, capture: buffer}]") {
    CheckError(Steps(OwnRule(match, "opcode: " + emit, "after")), module, message);
  };
  own("RawBufferStore, operands: [{capture: buffer}, " + Replaced(kMovingBytes, "{capture: sum, components: x}", "{opcode: Load, operands: [{capture: buffer, components: x}]}") + ", {constant: 1}]", "operand 1 isn't a constant, which it has to be as 'buffer' has other things than an array of numbers of 4 bytes");
  own("RawBufferStore, operands: [{capture: buffer}, {constant: 4}, {constant: 1}]", "can't emit 'RawBufferStore': 'buffer': there is no number at the offset 4");
  own("RawBufferStore, operands: [{capture: buffer}, {constant: 24}, {constant: 1}]", "can't emit 'RawBufferStore': 'buffer': there is no number at the offset 24");
  own("RawBufferStore, operands: [{capture: buffer, components: xy}, {constant: 0}, {constant: 1}]", "can't emit 'RawBufferStore': 'buffer': there is no number at the offset 4");
  own("AtomicExchange, operands: [{capture: buffer}, {constant: 1}]", "can't emit 'AtomicExchange': 'buffer' is a vector, components picks one of its numbers");
  own("AtomicCompareExchange, operands: [{capture: buffer, components: x}, {constant: 1}, {constant: 0}]", "can't emit 'AtomicCompareExchange': floats can only be exchanged");
  const auto file = [&](const std::string& name, const std::string& rules, const std::string& message) { CheckError(Steps(rules), Assemble(ReadText(folder / (name + ".spvasm")), SPV_ENV_UNIVERSAL_1_3), message); };
  const std::string cbuffer = "opcode: Load, operands: [{resource: {set: 1, binding: 16}, capture: buffer}]";
  file("resources_1", OwnRule(cbuffer, "opcode: RawBufferStore, operands: [{capture: buffer}, {constant: 0}, {constant: 1}]", "after"), "can't emit 'RawBufferStore': 'buffer' is in a cbuffer, which can't be written");
  file("resources_1", OwnRule(cbuffer, "opcode: Store, operands: [{capture: buffer}, {constant: 1}]", "after"), "can't emit 'Store': 'buffer' is in a cbuffer, which can't be written");
  file("resources_1", OwnRule("opcode: Load, operands: [{resource: {set: 1, binding: 10}, capture: buffer}]", "opcode: RawBufferStore, operands: [{capture: buffer}, {constant: 0}, {constant: 0}, {constant: 1}]", "after"), "can't emit 'RawBufferStore': 'buffer' is read-only (NonWritable)");
  file("access_3", OwnRule("opcode: Store, operands: [{resource: {binding: 2}, capture: buffer}]", "opcode: AtomicExchange, operands: [{capture: buffer, components: x}, {constant: 1}]", "after"), "can't emit 'AtomicExchange': 'buffer' can only be written (NonReadable)");
  file("access_3", OwnRule("opcode: Store, operands: [{resource: {binding: 2}, capture: buffer}]", "opcode: Store, operands: [{capture: buffer, components: x}, {opcode: ArrayLength, operands: [{capture: buffer}]}]", "after"), "can't emit 'ArrayLength': 'buffer' has no array without a length");
  // A block whose last member is NonWritable.
  const Bytes mixed = Assemble(Replaced(WithOwn(kReadsOwn + "OpStore %out %all\n"), "OpMemberDecorate %block 2 Offset 48", "OpMemberDecorate %block 2 Offset 48\nOpMemberDecorate %block 2 NonWritable"));
  CheckValid(mixed, "a block with a member that is only read");
  const auto writes = [](const std::string& offset) { return Steps(OwnRule("opcode: Load, operands: [{resource: {binding: 0}, capture: buffer}]", "opcode: RawBufferStore, operands: [{capture: buffer}, {constant: " + offset + "}, {constant: 1}]", "after")); };
  CheckError(writes("48"), mixed, "can't emit 'RawBufferStore': 'buffer' is read-only (NonWritable)");
  const auto first = Run(writes("0"), mixed);
  Check(first.has_value(), "another member can be written" + (first ? "" : ": " + first.error()));
  if (first) CheckValid(first->output_bytes, "another member can be written");
  file("access_1", OwnRule("opcode: ImageTexelPointer, capture: texel", "opcode: Store, operands: [{capture: texel}, {constant: 1}]", "after"), "can't emit 'Store': 'texel' is a texel, ImageWrite writes one");
}

/// @brief Checks that an access to shared memory has the Workgroup scope, also
/// when the shader's own accesses have no memory operands.
void TestSharedScope(const std::filesystem::path& folder) {
  std::string text = ReadText(folder / "access_2.spvasm");
  for (const std::string access : {"%92 %91 MakePointerAvailable|NonPrivatePointer %uint_2", "%95 MakePointerVisible|NonPrivatePointer %uint_2"}) text = Replaced(text, access, access.substr(0, access.find(" Make")));
  const std::string recipe = Steps(OwnRule("opcode: Store, operands: [{capture: place}, {opcode: FAdd}]", "opcode: Store, operands: [{capture: place, components: z}, {constant: 1}]", "after"));
  const auto report = Run(recipe, Assemble(text, SPV_ENV_UNIVERSAL_1_6));
  Check(report.has_value(), report ? "" : report.error());
  if (!report) return;
  CheckValid(report->output_bytes, "shared memory");
  Check(Count(TextOf(report->output_bytes), "MakePointerAvailable|NonPrivatePointer %uint_2") == 1, "a write to shared memory has the Workgroup scope");
}

void TestTable(const std::filesystem::path& folder) {
  std::set<std::string> tested;
  for (const Case& test : Cases()) AddOpcodes(test.emit, tested);
  for (const OwnCase& test : OwnCases()) AddOpcodes(test.rules, tested);
  // TestBarriers() covers these.
  tested.insert({"ControlBarrier", "MemoryBarrier"});
  CheckTable(folder, tested, [](const std::string& name) { return name.starts_with("Atomic") || name.starts_with("RawBuffer") || name.ends_with("Barrier") || name == "Load" || name == "Store" || name == "ArrayLength"; });
}

/// @brief Corrupts single words of a module. The recipe may patch it or fail,
/// but it must return, and an error must have a message. If the corrupted module
/// is still valid, the patched one must be valid too.
void TestBroken() {
  const std::string body = (kReadsOwn + "%i = OpLoad %image %target\n%old = OpImageRead %vec4 %i %at\n%ts = OpLoad %sampled %tex\n%uv = OpVectorShuffle %vec2 %color %color 0 1\n%drawn = OpImageSampleImplicitLod %vec4 %ts %uv\n%both = OpFAdd %vec4 %all %drawn\nOpStore %out %both\n");
  const auto step = [](const std::string& name, const std::string& match, const std::string& emit) { return "  - kind: apply_rule\n    name: " + name + "\n    rewrite_mode: after\n    rule:\n      match: {" + match + "}\n      emit:\n" + emit; };
  const auto recipe = Recipe::ParseFromText(Steps(
      step("buffers", "opcode: Load, operands: [{resource: {binding: 0}, capture: buffer}]", R"(        - {name: x, opcode: RawBufferLoad, operands: [{capture: buffer, components: xy}, {constant: 16}]}
        - {opcode: RawBufferStore, operands: [{capture: buffer, components: zy}, {constant: 48}, {capture: x}]}
        - {name: count, opcode: ArrayLength, operands: [{capture: buffer}]}
        - {opcode: AtomicIAdd, operands: [{capture: buffer}, {constant: 0}, {capture: count}]}
        - {opcode: Store, operands: [{capture: buffer, components: w}, {constant: 1}]}
)") + step("images", "opcode: ImageRead, operands: [{capture: image}, {capture: at}]", R"(        - {name: y, opcode: AtomicExchange, operands: [{capture: image}, {capture: at}, {constant: 1}]}
        - {opcode: ImageWrite, operands: [{capture: image}, {capture: at}, {capture: y}]}
)") + step("textures", "opcode: ImageSampleImplicitLod, operands: [{capture: tex}, {capture: uv}]", R"(        - {name: size, opcode: ImageQuerySizeLod, operands: [{capture: tex}, {constant: 0}]}
        - {name: z, opcode: ImageGather, operands: [{capture: tex}, {capture: tex}, {capture: uv}, {constant: 0}]}
        - {opcode: StoreOutput, operands: [{handle: o}, {capture: z}]}
        - {opcode: MemoryBarrier, operands: [{constant: 1}, {constant: 72}]}
)"),
      "    outputs: [{handle: o, location: 4}]\n"));
  if (!recipe) return Check(false, recipe.error());
  const std::vector<uint32_t> words = ToWords(Assemble(WithOwn(body)));
  const auto whole = recipe->Execute(ToBytes(words));
  Check(whole.has_value(), whole ? "" : "the module works before it is broken: " + whole.error());
  if (whole) CheckValid(whole->output_bytes, "the module before it is broken");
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
    std::cerr << "Usage: spirv_buffers_test <folder of the test modules>\n";
    return 1;
  }
  TestCases();
  TestAgain();
  TestPlace();
  TestOwnPlace();
  TestPlaceOfEachMatch();
  TestOwnNumbers();
  CheckOwn(OwnCases(), argv[1]);
  TestBarriers(argv[1]);
  TestErrors(argv[1]);
  TestSharedScope(argv[1]);
  TestTable(argv[1]);
  TestBroken();
  if (failures == 0) std::cout << "spirv_buffers_test passed\n";
  return failures == 0 ? 0 : 1;
}
