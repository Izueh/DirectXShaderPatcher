// Placement test for dxp::spirv::Recipe: where each rewrite mode inserts what a rule
// emits, in blocks, loops and functions.
//
// Nop stands for an instruction with an effect: it has no result, so it shows the
// insertion point in the instruction order.

#include <algorithm>
#include <array>
#include <format>
#include <iostream>
#include <ranges>

#include <spirv/unified1/spirv.h>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

/// @brief Builds a recipe with a rewrite mode from the lines below `rule:`.
std::string Placed(const std::string& mode, const std::string& rule, const std::string& matches = "match_all") {
  return Replaced(Rule(rule, matches), "    rule:\n", "    rewrite_mode: " + mode + "\n    rule:\n");
}

std::string Match(const std::string& match, const std::string& emit = "[{opcode: Nop}]") {
  return "      match: " + match + "\n      emit: " + emit + "\n";
}

/// @brief Returns the names of all instructions in the function bodies, in order.
std::string Order(const Bytes& module) {
  std::string names;
  const auto program = ShaderProgram::FromBytes(module);
  if (!program) return "broken";
  for (const auto& it : program->Instructions().subspan(program->FirstFunction())) {
    if (it.opcode != SpvOpFunction && it.opcode != SpvOpFunctionEnd) names += std::format("{} ", dxp::spirv::FindInstructionInfo(it.opcode)->name);
  }
  return names;
}

ptrdiff_t CountEffects(const Bytes& module) {
  const auto program = ShaderProgram::FromBytes(module);
  return program ? std::ranges::count(program->Instructions(), static_cast<uint32_t>(SpvOpNop), &dxp::spirv::Instruction::opcode) : -1;
}

/// @brief Checks that the patched module contains the sequence of instruction names
/// `wanted`.
void CheckOrder(const std::string& recipe, const Bytes& module, const std::string& wanted, const std::string& what, uint32_t matches = 1) {
  CheckValid(module, what);
  const RecipeReport report = Apply(recipe, module, what, matches);
  const std::string order = Order(report.output_bytes);
  Check(order.contains(wanted), std::format("{}: expected \"{}\" in \"{}\"", what, wanted, order));
}

/// @brief Checks the order in the oldest SPIR-V version and in one from 1.4 on.
void CheckOrder(const std::string& recipe, const std::string& text, const std::string& wanted, const std::string& what, uint32_t matches = 1) {
  for (const spv_target_env version : kVersions) CheckOrder(recipe, Assemble(text, version), wanted, what, matches);
}

/// @brief Replaces each Nop with an access to memory: the second output accumulates what
/// the first one holds at that point. The pixels then show between which stores, how
/// often and in which calls an inserted effect runs.
Bytes WithAccesses(const Bytes& bytes) {
  auto program = ShaderProgram::FromBytes(bytes);
  std::array<uint32_t, 2> outputs{};
  for (const auto& it : program->Instructions()) {
    if (it.opcode == SpvOpVariable && it.operands[0] == SpvStorageClassOutput) outputs[program->FindDecoration(it.id, SpvDecorationLocation) == 0U ? 0 : 1] = it.id;
  }
  const auto pointer = program->Instructions()[program->FindDefinition(program->TypeOf(outputs[1]))];
  const uint32_t type = pointer.operands[1];
  for (uint32_t i = 0; i < program->Instructions().size(); ++i) {
    if (program->Instructions()[i].opcode != SpvOpNop) continue;
    const uint32_t first = program->Insert(i, SpvOpLoad, type, {outputs[0]});
    const uint32_t second = program->Insert(i, SpvOpLoad, type, {outputs[1]});
    program->Insert(i, SpvOpStore, 0, {outputs[1], program->Insert(i, SpvOpFAdd, type, {first, second})});
    program->Remove(i);
  }
  const auto committed = program->Commit();
  Check(committed.has_value(), "inserting the accesses should succeed: " + (committed ? "" : committed.error()));
  return program->Serialize();
}

const std::string kAccess = "%first{0} = OpLoad %vec4 %out\n%second{0} = OpLoad %vec4 %out1\n%both{0} = OpFAdd %vec4 %first{0} %second{0}\nOpStore %out1 %both{0}\n";

/// @brief Compares with a module that has the accesses of WithAccesses() at each "@" in
/// `text`. `taken` is what the input module has there instead.
void CheckAccesses(const std::string& recipe, std::string text, const std::string& what, uint32_t matches = 1, const std::string& taken = "") {
  std::string wanted = text;
  for (int i = 0; wanted.contains('@'); ++i) wanted = Replaced(wanted, "@", std::vformat(kAccess, std::make_format_args(i)));
  while (text.contains('@')) text = Replaced(text, "@", taken);
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(text, version);
    CheckValid(module, what);
    const Bytes changed = WithAccesses(Apply(recipe, module, what, matches).output_bytes);
    CheckValid(changed, what);
    const Bytes expected = Assemble(wanted, version);
    for (uint32_t seed = 1; seed <= 12; ++seed) Check(std::ranges::equal(Draw(changed, seed), Draw(expected, seed), IsClose), std::format("{}: the accesses of pixel {} should be in the expected order", what, seed));
  }
}

const std::string kStores = "OpStore %out %input\n%product = OpFMul %vec4 %color %input\nOpStore %out %product\n%last = OpFSub %vec4 %product %one4\nOpStore %out %last\n";

// ── Modes ───────────────────────────────────────────────────────────────────

void CheckModes() {
  const std::string text = Module(Color(kStores));
  CheckOrder(Placed("before", Match("{opcode: Store}")), text, "Nop Store FMul Nop Store FSub Nop Store Return", "before stores", 3);
  CheckOrder(Placed("after", Match("{opcode: Store}")), text, "Store Nop FMul Store Nop FSub Store Nop Return", "after stores", 3);
  CheckOrder(Placed("before", Match("{opcode: Store}"), "first"), text, "Nop Store FMul Store FSub Store Return", "before the first store");
  CheckOrder(Placed("after", Match("{opcode: Store}"), "last"), text, "Store FMul Store FSub Store Nop Return", "after the last store");
  CheckOrder(Placed("before", Match("{opcode: FMul}")), text, "Store Nop FMul Store", "before a calculation");
  CheckOrder(Placed("after", Match("{opcode: FMul}")), text, "Store FMul Nop Store", "after a calculation");
  CheckOrder(Placed("replace", Match("{opcode: FMul}")), text, "Store FMul Nop Store", "an effect that replaces no value");
  CheckOrder(Rule(Match("{opcode: FMul}")), text, "Store FMul Nop Store", "replace is the default");
  CheckOrder(Placed("before", Match("{opcode: Return}")), text, "Store Nop Return", "before a return");

  CheckAccesses(Placed("before", Match("{opcode: Store}")), Module(Color("@OpStore %out %input\n%product = OpFMul %vec4 %color %input\n@OpStore %out %product\n")), "accesses before stores", 2);
  CheckAccesses(Placed("after", Match("{opcode: Store}")), Module(Color("OpStore %out %input\n@%product = OpFMul %vec4 %color %input\nOpStore %out %product\n@")), "accesses after stores", 2);
  CheckAccesses(Placed("before", Match("{opcode: Return}")), Module(Color("OpStore %out %input\nOpStore %out %color\n@")), "accesses before the return");

  // Effects and values keep the order of the emits.
  const std::string both = "[{opcode: Nop}, {name: x, opcode: FNegate, operands: [{capture: color}]}, {opcode: Nop}, {opcode: FMul, operands: [{capture: x}, {constant: 0.5}], replace_captured: color}, {opcode: Nop}]";
  const std::string store = Match("{opcode: Store, operands: [{}, {opcode: FAdd, capture: color}]}", both);
  CheckOrder(Placed("before", store), Module(Color("OpStore %out %input\nOpStore %out %color\n")), "FAdd Store Nop FNegate Nop FMul Nop Store Return", "the order of effects and values");

  // `none` matches and captures without emitting. Later steps can use the captures.
  const Bytes module = Assemble(text);
  const auto found = Run(Placed("none", Match("{opcode: FMul, capture: product}", "[{opcode: Nop}]")) + "  - kind: apply_rule\n    name: later\n    rewrite_mode: before\n    rule:\n" + Match("{opcode: Store, operands: [{}, {opcode: FSub, capture: last, operands: [{match_capture: product}]}]}", "[{opcode: FNegate, operands: [{capture: product}], replace_captured: last}]"), module);
  Check(found.has_value(), "a step with rewrite_mode none should succeed: " + (found ? "" : found.error()));
  if (found) {
    const auto results = std::get<dxp::ApplyRuleResults>(found->steps[0].results);
    Check(results.match_count == 1 && results.applied_count == 0 && CountEffects(found->output_bytes) == 0, "rewrite_mode none should match without applying");
    CheckValid(found->output_bytes, "rewrite_mode none");
    CheckPixels(module, found->output_bytes, "a capture of a step that emits nothing", [](std::vector<double> old, const auto&) {
      for (size_t i = 0; i < 4; ++i) old[i] = -(old[i] + 1.0);
      return old;
    });
  }
  const auto only = Run(Placed("none", Match("{opcode: FMul}")), module);
  Check(only && !only->modified && only->output_bytes == module, "rewrite_mode none should leave the module unchanged");

  CheckError(Placed("replace_range", Match("{opcode: Store}")), module, "parse: ");
  CheckError(Replaced(Placed("before", Match("{opcode: Store}")), "    rule:\n", "    insert_index: 0\n    rule:\n"), module, "insert_index");
  CheckError(Replaced(Placed("before", Match("{opcode: Store}")), "    rule:\n", "    range_start_offset: 0\n    rule:\n"), module, "range_start_offset");
  for (const std::string mode : {"before", "after"}) {
    CheckError(Placed(mode, Match("{opcode: FMul, capture: x}", "[{opcode: FNegate, operands: [{capture: x}]}]")), module, "emit replaces nothing: one needs replace_captured");
  }
}

// ── Values ──────────────────────────────────────────────────────────────────

void CheckValues() {
  const Bytes module = Assemble(Module(Color("%product = OpFMul %vec4 %color %color\nOpStore %out %product\nOpStore %out1 %color\n")));
  const std::string twice = "[{opcode: FMul, operands: [{capture: color}, {constant: 2}], replace_captured: color}]";
  const auto pixels = [&](const std::string& recipe, const std::string& what, double first, double second) {
    const RecipeReport report = Apply(recipe, module, what);
    if (!report.modified) return Check(false, what + ": the rule should change the module");
    CheckPixels(module, report.output_bytes, what, [&](std::vector<double> old, const auto&) {
      for (size_t i = 0; i < 8; ++i) old[i] *= i < 4 ? first : second;
      return old;
    });
  };
  const std::string product = "{opcode: FMul, capture: product, operands: [{capture: color}, {match_capture: color}]}";
  pixels(Placed("before", Match(product, twice)), "an operand that is replaced before the instruction", 4.0, 2.0);
  pixels(Placed("after", Match("{opcode: FMul, capture: product, operands: [{capture: color}]}", "[{opcode: FMul, operands: [{capture: product}, {constant: 2}], replace_captured: product}]")), "a result that is replaced after the instruction", 2.0, 1.0);
  // Without a rewrite mode the value is replaced for all of its uses, also those
  // before the matched store. The store stays and writes the new value.
  pixels(Rule(Match("{opcode: Store, operands: [{}, {opcode: FAdd, capture: color}]}", twice)), "a stored value that is replaced for all uses", 4.0, 2.0);

  const Bytes stored = Assemble(Module(Color("OpStore %out %color\nOpStore %out1 %color\n")));
  const RecipeReport last = Apply(Placed("before", Match("{opcode: Store, operands: [{}, {opcode: FAdd, capture: color}]}", twice), "first"), stored, "a stored value");
  CheckPixels(stored, last.output_bytes, "a stored value", [](std::vector<double> old, const auto&) {
    for (double& number : old) number *= 2.0;
    return old;
  });
  CheckError(Placed("before", Match("{opcode: Store, operands: [{}, {opcode: FAdd, capture: color}]}", twice)), module, "can't replace 'color': the replaced value is also used before the instruction that replaces it");
  CheckError(Placed("after", Match(product, twice)), module, "can't replace 'color': the replaced value is also used before the instruction that replaces it");
  CheckError(Placed("before", Match("{opcode: FMul, capture: product}", "[{opcode: FNegate, operands: [{capture: product}], replace_captured: product}]")), module, "'product' isn't known before the matched instruction, where the emit goes");
  CheckError(Rule(Match(product, "[{opcode: Nop}, " + twice.substr(1))), module, "can't replace 'color': the replaced value is also used before the instruction that replaces it");
}

// ── Instructions without a result ───────────────────────────────────────────

void CheckTakenOut() {
  const std::string text = Module(Color(kStores));
  const std::string store = "{opcode: Store, operands: [{}, {opcode: FSub}]}";
  CheckOrder(Placed("replace", Match(store)), text, "Store FMul Store Nop Return", "an effect that replaces a store and removes its unused value");
  CheckAccesses(Placed("replace", Match(store)), Replaced(Module(Color(kStores)), "OpStore %out %last\n", "@"), "accesses that replace a store", 1, "OpStore %out %last\n");
  const auto kept = Run(Placed("replace", Match("{opcode: Store, operands: [{}, {opcode: FSub, capture: last}]}")) + "  - kind: apply_rule\n    name: later\n    rewrite_mode: before\n    rule:\n" + Match("{opcode: Store, operands: [{}, {opcode: FAdd, capture: x}]}"), Assemble(text));
  Check(kept && kept->modified, "a value that a removed store used should stay when it is captured");

  const Bytes module = Assemble(text);
  CheckError(Rule(Match("{opcode: Store, operands: [{}, {opcode: FMul, capture: x}]}", "[{opcode: Nop}, {opcode: FNegate, operands: [{capture: x}], replace_captured: x}]")), module, "a rule that replaces a value leaves 'Store' in the shader, so its other instructions need rewrite_mode before or after");
  CheckError(Rule(Match("{opcode: Store, feeds: {output: 0}}")), module, "'Store' has no value that feeds an output");

  // Discards, and image writes with captured operands.
  const std::string discard = "%x = OpCompositeExtract %float %input 0\n%small = OpFOrdLessThan %bool %x %f0\nOpSelectionMerge %end None\nOpBranchConditional %small %drop %end\n%drop = OpLabel\nOpKill\n%end = OpLabel\nOpStore %out %color\n";
  CheckOrder(Placed("before", Match("{opcode: Kill}")), Module(Color(discard)), "Label Nop Kill Label", "before a discard");
  const std::string image = "%image_type = OpTypeImage %float 2D 0 0 0 2 Rgba16f\n%image_pointer = OpTypePointer UniformConstant %image_type\n%image = OpVariable %image_pointer UniformConstant\n%ivec2 = OpTypeVector %int 2\n%origin = OpConstantComposite %ivec2 %n0 %n1\n";
  const auto write = [&](spv_target_env version) {
    // From SPIR-V 1.4 on the entry point must list all global variables it uses.
    return Assemble(Added("%loaded = OpLoad %image_type %image\nOpImageWrite %loaded %origin %color\nOpStore %out %color\n", image, "OpDecorate %image DescriptorSet 2\nOpDecorate %image Binding 5\n", version == SPV_ENV_UNIVERSAL_1_6 ? " %image" : ""), version);
  };
  const std::string captures = "{opcode: ImageWrite, operands: [{resource: {set: 2, binding: 5}, capture: target}, {capture: at}, {opcode: FAdd, capture: texel}]}";
  for (const spv_target_env version : kVersions) {
    CheckOrder(Placed("after", Match(captures)), write(version), "ImageWrite Nop Store", "after a write to an image");
    CheckOrder(Placed("replace", Match(captures)), write(version), "FAdd Nop Store", "an effect for a write to an image");
  }
  const Bytes image_module = write(SPV_ENV_UNIVERSAL_1_0);
  const RecipeReport report = Apply(Placed("before", Match(captures, "[{opcode: FMul, operands: [{capture: texel}, {constant: 0.5}], replace_captured: texel}]")), image_module, "the texel of an image write");
  Check(report.resource_usage.contains("target") && report.resource_usage.at("target").register_index == 5 && report.resource_usage.at("target").space == 2, "the report should have the binding of the image");
  Check(report.immediate_values.contains("at") && report.immediate_values.at("at").raw_values == std::vector<uint64_t>{0, 1}, "the report should have the constant coordinate");
  Check(Order(report.output_bytes).contains("FMul ImageWrite"), "the image write should use the new texel");
}

// ── Blocks ──────────────────────────────────────────────────────────────────

void CheckBlocks() {
  const std::string branches = R"(%a = OpVariable %local Function
%b = OpVariable %local Function
%input = OpLoad %vec4 %in
%x = OpCompositeExtract %float %input 0
%big = OpFOrdGreaterThan %bool %x %f0
OpSelectionMerge %end None
OpBranchConditional %big %then %else
%then = OpLabel
%doubled = OpFAdd %vec4 %input %input
OpBranch %end
%else = OpLabel
OpBranch %end
%end = OpLabel
%first = OpPhi %vec4 %doubled %then %input %else
%second = OpPhi %vec4 %input %then %one4 %else
%sum = OpFAdd %vec4 %first %second
OpStore %out %sum
)";
  const std::string text = Module(branches);
  CheckOrder(Placed("before", Match("{opcode: BranchConditional}")), text, "FOrdGreaterThan Nop SelectionMerge BranchConditional", "before a branch with a merge");
  CheckOrder(Placed("before", Match("{opcode: SelectionMerge}")), text, "FOrdGreaterThan Nop SelectionMerge BranchConditional", "before a merge");
  CheckOrder(Placed("before", Match("{opcode: Branch}")), text, "FAdd Nop Branch Label Nop Branch", "before branches", 2);
  CheckOrder(Placed("after", Match("{opcode: Phi}"), "first"), text, "Phi Phi Nop FAdd", "after the phis");
  CheckOrder(Placed("after", Match("{opcode: Variable}"), "first"), text, "Variable Variable Nop Load", "after the variables");
  CheckOrder(Placed("after", Match("{opcode: Label}")), text, "Variable Variable Nop Load CompositeExtract FOrdGreaterThan SelectionMerge BranchConditional Label Nop FAdd Branch Label Nop Branch Label Phi Phi Nop FAdd", "at the beginning of blocks", 4);
  CheckOrder(Placed("before", Match("{opcode: BranchConditional, operands: [{opcode: FOrdGreaterThan, capture: big}]}", "[{opcode: LogicalNot, operands: [{capture: big}], replace_captured: big}]")), text, "FOrdGreaterThan LogicalNot SelectionMerge BranchConditional", "the condition of a branch");

  const std::string loop = R"(%i = OpVariable %local Function
%input = OpLoad %vec4 %in
OpStore %i %input
OpBranch %head
%head = OpLabel
OpLoopMerge %end %next None
OpBranch %body
%body = OpLabel
%old = OpLoad %vec4 %i
%new = OpFAdd %vec4 %old %one4
OpStore %i %new
%x = OpCompositeExtract %float %new 0
%more = OpFOrdLessThan %bool %x %f2
OpBranch %next
%next = OpLabel
OpBranchConditional %more %head %end
%end = OpLabel
OpStore %out %new
)";
  CheckOrder(Placed("before", Match("{opcode: LoopMerge}")), Module(loop), "Branch Label Nop LoopMerge Branch", "before the merge of a loop");
  CheckOrder(Placed("before", Match("{opcode: Branch}")), Module(loop), "Store Nop Branch Label Nop LoopMerge Branch", "before the branch of a loop", 3);

  const Bytes module = Assemble(text);
  for (const std::string op : {"Phi", "Variable", "Label"}) CheckError(Placed("before", Match("{opcode: " + op + "}")), module, "nothing can be inserted before '" + op + "': a block begins with its label, phis and variables");
  for (const std::string op : {"Return", "ReturnValue", "Kill", "Branch", "BranchConditional", "Switch", "Unreachable", "TerminateInvocation"}) {
    CheckError(Placed("after", Match("{opcode: " + op + "}")), module, "nothing can be inserted after '" + op + "': it ends its block");
    CheckError(Placed("replace", Match("{opcode: " + op + "}")), module, "'" + op + "' can't be replaced: a block has to keep its end");
  }
  for (const std::string op : {"SelectionMerge", "LoopMerge"}) {
    CheckError(Placed("after", Match("{opcode: " + op + "}")), module, "nothing can be inserted after '" + op + "': its branch has to follow it");
    CheckError(Placed("replace", Match("{opcode: " + op + "}")), module, "'" + op + "' can't be replaced: a block has to keep its end");
  }
}

// ── Functions ───────────────────────────────────────────────────────────────

const std::string kFunctions = R"(%write_type = OpTypeFunction %void %vec4
%curve_type = OpTypeFunction %vec4 %vec4
%write = OpFunction %void None %write_type
%write_x = OpFunctionParameter %vec4
%write_entry = OpLabel
OpStore %out %write_x
@OpReturn
OpFunctionEnd
%curve = OpFunction %vec4 None %curve_type
%curve_x = OpFunctionParameter %vec4
%curve_entry = OpLabel
%curve_result = OpExtInst %vec4 %glsl FAbs %curve_x
#OpReturnValue %curve_result
OpFunctionEnd
)";

/// @brief Builds a module with kFunctions. `write` and `curve` are inserted before the
/// return of the function with that name.
std::string Calls(const std::string& body, const std::string& write = "", const std::string& curve = "") {
  return Module(Color(body), "", "%vec4", Replaced(Replaced(kFunctions, "@", write), "#", curve));
}

void CheckFunctions() {
  const std::string body = "%done = OpFunctionCall %void %write %input\n%again = OpFunctionCall %void %write %color\n";
  CheckAccesses(Placed("before", Match("{opcode: Return, entry_point: true}")), Calls(body + "@"), "the return of the entry point");
  CheckAccesses(Placed("before", Match("{opcode: Return, entry_point: false}")), Calls(body, "@"), "the return of a function, in all of its calls");
  CheckAccesses(Placed("before", Match("{opcode: Return, entry_point: true}"), "last"), Calls(body + "@"), "the last return of the entry point");
  CheckAccesses(Placed("after", Match("{opcode: Store}")), Calls(body, "@"), "a store in a function, in all of its calls");
  const std::string ambiguous = "a matched Return is of a function that the shader calls, so it isn't the end of the shader: match needs entry_point, true for the end of the shader, false for such functions";
  CheckError(Placed("before", Match("{opcode: Return}")), Assemble(Calls(body)), ambiguous);
  Apply(Rule("      match: {opcode: Return}\n"), Assemble(Calls(body)), "a rule without an emit matches every return", 2);
  Apply(Rule("      match: {opcode: Store, entry_point: true}\n"), Assemble(Calls(body)), "another instruction in the entry point", 0);

  // An entry point with several returns.
  const std::string early = "%x = OpCompositeExtract %float %input 0\n%small = OpFOrdLessThan %bool %x %f0\nOpStore %out %input\nOpSelectionMerge %end None\nOpBranchConditional %small %leave %end\n%leave = OpLabel\nOpStore %out %one4\n@OpReturn\n%end = OpLabel\nOpStore %out %color\n@";
  CheckAccesses(Placed("before", Match("{opcode: Return, entry_point: true}")), Module(Color(early)), "every return of the entry point", 2);

  // The pattern matches through only one of two calls. The new value can be emitted
  // at that call site instead, but an effect has to stay at the matched instruction,
  // which the other call runs too.
  const std::string curves = "%a = OpFunctionCall %vec4 %curve %color\n%product = OpFMul %vec4 %input %input\n%b = OpFunctionCall %vec4 %curve %product\nOpStore %out %a\nOpStore %out1 %b\n";
  const Bytes module = Assemble(Calls(curves));
  const std::string shared = "the matched instruction is in a function with other calls, that the rule doesn't match or apply to";
  const std::string one = "{opcode: GLSL.FAbs, capture: y, operands: [{opcode: FMul, capture: x}]}";
  const std::string all = "{opcode: GLSL.FAbs, capture: y, operands: [{opcode: %, capture: x}]}";
  const std::string half = "[{opcode: FMul, operands: [{capture: y}, {constant: 0.5}], replace_captured: y}]";
  Apply(Rule(Match(one, half)), module, "a value that is replaced for one of the calls");
  for (const std::string mode : {"replace", "before", "after"}) CheckError(Placed(mode, Match(one)), module, shared);
  CheckError(Placed("after", Match(one, half)), module, shared);

  // Each call is a match of its own, but they share the matched instruction, so the
  // effect is inserted once.
  const Bytes sums = Assemble(Calls(Replaced(curves, "OpFMul", "OpFAdd")));
  const std::string sum = Replaced(all, "%", "FAdd");
  const RecipeReport once = Apply(Placed("after", Match(sum)), sums, "a match in all of the calls", 2);
  Check(CountEffects(once.output_bytes) == 1 && Order(once.output_bytes).contains("GLSL.FAbs Nop ReturnValue"), "a match in all of the calls should insert one effect");
  CheckError(Placed("after", Match(sum), "first"), sums, shared);
  CheckAccesses(Placed("after", Match(sum)), Calls("OpStore %out %color\n" + Replaced(Replaced(curves, "OpFMul", "OpFAdd"), "OpStore %out %a\nOpStore %out1 %b\n", "%c = OpFAdd %vec4 %a %b\nOpStore %out %c\n"), "", "@"), "accesses in all of the calls", 2);
  // An effect in a declared function counts as well.
  const std::string act = Placed("replace", Match(one, "[{function: act}]"));
  CheckError(act.substr(0, act.find("  - kind")) + "  - {kind: declare_function, name: act, params: [], emit: [{opcode: Nop}]}\n" + act.substr(act.find("  - kind")), module, shared);

  // A subgroup operation has to stay at the matched value too: its result depends on
  // which invocations run it together.
  const std::string group = "[{opcode: GroupNonUniformFAdd, group_operation: reduce, operands: [{capture: y}], replace_captured: y}]";
  const std::string calling = Placed("replace", Match(one, "[{function: total, operands: [{capture: y}], replace_captured: y}]"));
  const std::string total = "  - {kind: declare_function, name: total, params: [v], return: {opcode: GroupNonUniformFAdd, group_operation: reduce, operands: [{capture: v}]}}\n";
  CheckError(Placed("replace", Match(one, group)), Assemble(Calls(curves), SPV_ENV_UNIVERSAL_1_6), shared);
  CheckError(calling.substr(0, calling.find("  - kind")) + total + calling.substr(calling.find("  - kind")), Assemble(Calls(curves), SPV_ENV_UNIVERSAL_1_6), shared);
  CheckOrder(Placed("replace", Match(sum, group)), Assemble(Calls(Replaced(curves, "OpFMul", "OpFAdd")), SPV_ENV_UNIVERSAL_1_6), "GLSL.FAbs VectorShuffle GroupNonUniformFAdd ReturnValue", "a subgroup operation in all of the calls", 2);

  // Each call passes another constant, so the instruction in the callee has no single
  // value for the capture.
  const std::string scale = "%scale_type = OpTypeFunction %vec4 %vec4 %float\n%scale = OpFunction %vec4 None %scale_type\n%scale_x = OpFunctionParameter %vec4\n%scale_s = OpFunctionParameter %float\n%scale_entry = OpLabel\n%scale_y = OpVectorTimesScalar %vec4 %scale_x %scale_s\nOpReturnValue %scale_y\nOpFunctionEnd\n";
  const Bytes scales = Assemble(Module(Color("%a = OpFunctionCall %vec4 %scale %color %f2\n%b = OpFunctionCall %vec4 %scale %color %half\nOpStore %out %a\nOpStore %out1 %b\n"), "", "%vec4", scale));
  const std::string scaled = "{opcode: FMul, capture: y, operands: [{opcode: FAdd, capture: x}, {opcode: constant, capture: s}]}";
  CheckError(Placed("after", Match(scaled, "[{opcode: Nop}, {opcode: FMul, operands: [{capture: y}, {capture: s}], replace_captured: y}]")), scales, "'s' is another value in each call of the function");
  Check(CountEffects(Apply(Placed("after", Match(scaled)), scales, "an unused capture that differs between the calls", 2).output_bytes) == 1, "an unused capture that differs between the calls should not be an error");

  // The captured argument is defined in the caller. In the callee the emit uses the
  // parameter instead.
  CheckSame(Placed("after", Match(sum, "[{opcode: Nop}, {opcode: FMul, operands: [{capture: y}, {capture: x}], replace_captured: y}]")), sums,
            Assemble(Module(Color("%positive = OpExtInst %vec4 %glsl FAbs %color\n%a = OpFMul %vec4 %positive %color\nOpStore %out %a\nOpStore %out1 %a\n"))), "a captured argument in all of the calls", {}, 2);
}

// ── Outputs ─────────────────────────────────────────────────────────────────

void CheckFeeds() {
  const std::string body = "%power = OpExtInst %vec4 %glsl FAbs %color\nOpStore %out1 %power\n%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %clamped\n";
  const std::string clamp = "{opcode: saturate, capture: clamped, operands: [{capture: color}], feeds: {output: 0, components: xyz}}";
  const std::string emit = "[{opcode: Nop}, {capture: color, replace_captured: clamped}, {opcode: Nop}]";
  for (const auto& [mode, order] : {std::pair("replace", "GLSL.FClamp Nop Nop"), std::pair("after", "GLSL.FClamp Nop Nop"), std::pair("before", "Nop Nop GLSL.FClamp")}) {
    const Bytes module = Assemble(Module(Color(body)));
    const RecipeReport report = Apply(Placed(mode, Match(clamp, emit)), module, std::string("feeds with ") + mode);
    Check(Order(report.output_bytes).contains(order), std::format("feeds with {}: expected \"{}\" in \"{}\"", mode, order, Order(report.output_bytes)));
    if (!report.modified) continue;
    CheckPixels(module, report.output_bytes, std::string("feeds with ") + mode, [](std::vector<double> old, const std::vector<double>& unclamped) {
      std::copy_n(unclamped.begin(), 3, old.begin());
      return old;
    });
  }

  // In a function the effect can stay in the callee, because all of its calls feed the
  // output.
  const std::string functions = R"(%curve_type = OpTypeFunction %float %float
%curve = OpFunction %float None %curve_type
%curve_x = OpFunctionParameter %float
%curve_entry = OpLabel
%curve_y = OpFMul %float %curve_x %f2
%curve_result = OpExtInst %float %glsl FClamp %curve_y %f0 %f1
OpReturnValue %curve_result
OpFunctionEnd
)";
  const std::string calls = "%input = OpLoad %vec4 %in\n%x = OpCompositeExtract %float %input 0\n%y = OpCompositeExtract %float %input 1\n%a = OpFunctionCall %float %curve %x\n%b = OpFunctionCall %float %curve %y\n%all = OpCompositeConstruct %vec4 %a %b %a %f1\nOpStore %out %all\nOpStore %out1 %input\n";
  const std::string half = "[{opcode: Nop}, {opcode: FMul, operands: [{capture: color}, {constant: 0.5}], replace_captured: clamped}]";
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(Module(calls, "", "%vec4", functions), version);
    CheckValid(module, "calls that feed the output");
    const RecipeReport report = Apply(Placed("after", Match(clamp, half)), module, "all of the calls feed the output", 2);
    Check(CountEffects(report.output_bytes) == 1, "calls that all feed the output should get one effect");
    if (report.modified) {
      CheckPixels(module, report.output_bytes, "all of the calls feed the output", [](std::vector<double> old, const std::vector<double>& unclamped) {
        for (size_t i = 0; i < 3; ++i) old[i] = unclamped[i] * 0.5;
        return old;
      });
    }
  }
  const std::string group = "[{opcode: GroupNonUniformFAdd, group_operation: reduce, operands: [{capture: color}], replace_captured: clamped}]";
  CheckOrder(Placed("replace", Match(clamp, group)), Assemble(Module(calls, "", "%vec4", functions), SPV_ENV_UNIVERSAL_1_6), "GLSL.FClamp GroupNonUniformFAdd", "a subgroup operation that feeds the output", 2);
}

// ── Modules of compilers ────────────────────────────────────────────────────

/// @brief Whether the interpreter supports the whole module. It throws at instructions,
/// stages and buffer accesses it does not know.
bool CanDraw(const Bytes& module) {
  const auto program = ShaderProgram::FromBytes(module);
  try {
    Interpreter(*program, 3).Run();
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void CheckCompilers(const std::filesystem::path& folder) {
  size_t modules = 0;
  size_t drawn = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    if (entry.path().extension() != ".spvasm") continue;
    const std::string what = entry.path().filename().string();
    const std::string text = ReadText(entry.path());
    for (const spv_target_env version : {SPV_ENV_UNIVERSAL_1_0, SPV_ENV_UNIVERSAL_1_3, SPV_ENV_UNIVERSAL_1_6}) {
      const Bytes module = Assemble(text, version);
      if (!IsValid(module)) continue;  // Some need a newer version, or have the entry point interface of an older one.
      ++modules;
      const auto end = Run(Placed("before", Match("{opcode: Return, entry_point: true}")), module);
      Check(end && end->modified, what + ": inserting before the return of the entry point should succeed" + (end ? "" : ": " + end.error()));
      if (!end) continue;
      CheckValid(end->output_bytes, what);
      Check(Order(end->output_bytes).contains("Nop Return "), what + ": the effect should be right before the return");
      if (CanDraw(module)) {
        ++drawn;
        Check(Draw(module, 3) == Draw(end->output_bytes, 3), what + ": an effect should not change the pixels");
      }
      for (const std::string op : {"Store", "Load", "Label", "FunctionCall", "Phi"}) {
        const auto after = Run(Placed("after", Match("{opcode: " + op + "}")), module);
        Check(after.has_value(), what + " after " + op + ": " + (after ? "" : after.error()));
        if (after && after->modified) CheckValid(after->output_bytes, what + " after " + op);
      }
    }
  }
  Check(modules > 20, std::format("more than 20 compiled modules should be valid, got {}", modules));
  Check(drawn > 20, std::format("more than 20 compiled modules should be interpreted, got {}", drawn));
}

// Runs rules on corrupted modules. They may be patched or rejected, but execution must
// terminate and every error must have a message.
void CheckBroken(const std::string& text) {
  const std::vector<uint32_t> words = ToWords(Assemble(text));
  std::vector<Recipe> recipes;
  for (const std::string op : {"Label", "Phi", "Variable", "Store", "FMul"}) recipes.push_back(*Recipe::ParseFromText(Placed("after", Match("{opcode: " + op + "}"))));
  for (const std::string op : {"Return", "Branch", "BranchConditional", "SelectionMerge"}) recipes.push_back(*Recipe::ParseFromText(Placed("before", Match("{opcode: " + op + ", entry_point: true}"))));
  recipes.push_back(*Recipe::ParseFromText(Placed("replace", Match("{opcode: Store}"))));
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      for (const Recipe& recipe : recipes) {
        const auto report = recipe.Execute(ToBytes(changed));
        if (!report) Check(!report.error().empty(), "an error should have a message");
      }
    }
  }
}

// ── The editor ──────────────────────────────────────────────────────────────

void CheckRemove() {
  auto program = ShaderProgram::FromBytes(Assemble(Module(Color("%product = OpFMul %vec4 %color %color\nOpStore %out %product\nOpStore %out %color\n"))));
  const auto instructions = program->Instructions();
  const auto store = std::ranges::find(instructions, static_cast<uint32_t>(SpvOpStore), &dxp::spirv::Instruction::opcode);
  program->Remove(static_cast<uint32_t>(store - instructions.begin()));
  Check(program->Commit().has_value(), "removing a store should succeed");
  CheckValid(program->Serialize(), "a removed store");
  Check(Order(program->Serialize()) == "Label Load FAdd Store Return ", "a removed store should take the values that only it used with it, got " + Order(program->Serialize()));
  const Bytes before = program->Serialize();
  Check(program->Commit().has_value() && program->Serialize() == before, "a second commit should not remove anything");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_places_test <folder of the test modules>\n";
    return 1;
  }
  CheckModes();
  CheckValues();
  CheckTakenOut();
  CheckBlocks();
  CheckFunctions();
  CheckFeeds();
  CheckCompilers(argv[1]);
  CheckBroken(ReadText(std::filesystem::path(argv[1]) / "calls_4.spvasm"));
  CheckRemove();
  if (failures == 0) std::cout << "spirv_places_test passed\n";
  return failures == 0 ? 0 : 1;
}
