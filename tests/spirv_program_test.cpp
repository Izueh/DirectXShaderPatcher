// Unit test for dxp::spirv::ShaderProgram, the SPIR-V module editor.
//
// Compares the instruction table with the grammar files of SPIRV-Headers, and checks
// tracing, replacing, inserting, declarations and serialization on small modules.
// Truncated and corrupted modules must be rejected or handled without a crash.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <glaze/glaze.hpp>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvInterpreter.hpp"
#include "tests/helper/SpirvTestHelper.hpp"

// Outside of the unnamed namespace: glaze reflection needs types with external
// linkage.
struct GrammarOperand {
  std::string kind;
  std::string quantifier;
};

struct GrammarInstruction {
  std::string opname;
  std::vector<std::string> aliases;
  uint32_t opcode = 0;
  std::vector<GrammarOperand> operands;
};

struct GrammarEnumerant {
  std::string enumerant;
  std::vector<std::string> aliases;
  glz::raw_json value;  // A number, or a string for a bit mask.
  std::vector<std::string> capabilities;
};

struct GrammarKind {
  std::string kind;
  std::vector<GrammarEnumerant> enumerants;
};

struct Grammar {
  std::vector<GrammarInstruction> instructions;
  std::vector<GrammarKind> operand_kinds;
};

using namespace spirv_test;
using dxp::ComponentType;
using dxp::spirv::Component;
using dxp::spirv::InstructionInfo;
using dxp::spirv::kGlsl;
using dxp::spirv::kNone;
using dxp::spirv::ShaderProgram;

namespace {

constexpr uint32_t kFAdd = 129;
constexpr uint32_t kFMul = 133;
constexpr uint32_t kLoad = 61;
constexpr uint32_t kExp2 = kGlsl | 29;
constexpr uint32_t kStore = 62;
constexpr uint32_t kAccessChain = 65;
constexpr uint32_t kImageWrite = 99;
constexpr uint32_t kMemoryBarrier = 225;
constexpr uint32_t kKill = 252;
constexpr uint32_t kFunction = 54;

// ── The table ───────────────────────────────────────────────────────────────

// Converts the grammar's operands to the letters of InstructionInfo::operands. The
// table does not distinguish what follows an operand with parameters of its own
// (e.g. a decoration), so the rest is one list.
std::string LettersOf(const GrammarInstruction& instruction, bool glsl) {
  std::string letters = glsl ? "tr" : "";
  for (const GrammarOperand& operand : instruction.operands) {
    const std::string& kind = operand.kind;
    if (kind == "IdResultType") {
      letters += 't';
    } else if (kind == "IdResult") {
      letters += 'r';
    } else if (kind == "PairIdRefIdRef") {
      return letters + "i*";
    } else if (kind == "ImageOperands") {
      return letters + "l?i*";
    } else if ((kind == "Decoration" || kind == "ExecutionMode") && instruction.opname.ends_with("Id")) {
      return letters + "li*";
    } else if (kind == "LiteralContextDependentNumber" || kind == "LiteralSpecConstantOpInteger") {
      return letters + "l";
    } else if (kind == "LiteralString" || kind.starts_with("Pair") || kind == "MemoryAccess" || kind == "Decoration" || kind == "ExecutionMode") {
      return letters + "l*";
    } else {
      letters += (kind.starts_with("Id") ? "i" : "l") + operand.quantifier;
    }
  }
  return letters;
}

void CheckTable(const std::filesystem::path& folder) {
  const auto check = [&](const char* file, bool glsl) {
    Grammar grammar;
    std::string text;
    const auto error = glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(grammar, (folder / file).string(), text);
    Check(!error, std::string(file) + " should be readable");
    size_t checked = 0;
    for (const InstructionInfo& info : dxp::spirv::GetInstructionInfos()) {
      if ((info.opcode >= kGlsl) != glsl) continue;
      const uint32_t opcode = info.opcode & (kGlsl - 1);
      const std::string name = (glsl ? "" : "Op") + std::string(info.name.substr(glsl ? 5 : 0));
      const auto found = std::ranges::find_if(grammar.instructions, [&](const GrammarInstruction& instruction) {
        return instruction.opcode == opcode && (instruction.opname == name || std::ranges::contains(instruction.aliases, name));
      });
      Check(found != grammar.instructions.end(), std::format("{} should have opcode {} in the grammar", name, opcode));
      if (found == grammar.instructions.end()) continue;
      const std::string letters = LettersOf(*found, glsl);
      Check(letters == info.operands, std::format("{} should have the operands {}, the table has {}", name, letters, info.operands));
      ++checked;
    }
    Check(checked > (glsl ? 60 : 300), std::string(file) + " should be compared with most of the instruction table");
  };
  check("spirv.core.grammar.json", false);
  check("extinst.glsl.std.450.grammar.json", true);
}

// ── Modules ─────────────────────────────────────────────────────────────────

// Builds a pixel shader with one input and one output.
std::string Module(const std::string& names, const std::string& globals, const std::string& body, const std::string& functions = "") {
  return R"(OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out
OpExecutionMode %main OriginUpperLeft
)" + names
         +
         R"(OpDecorate %in Location 0
OpDecorate %out Location 0
%void = OpTypeVoid
%main_type = OpTypeFunction %void
%bool = OpTypeBool
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%vec2 = OpTypeVector %float 2
%vec4 = OpTypeVector %float 4
%in_pointer = OpTypePointer Input %vec4
%out_pointer = OpTypePointer Output %vec4
%local = OpTypePointer Function %vec4
%local_float = OpTypePointer Function %float
%private = OpTypePointer Private %vec4
%zero = OpConstant %int 0
%two = OpConstant %int 2
%half = OpConstant %float 0.5
%one = OpConstant %float 1
%in = OpVariable %in_pointer Input
%out = OpVariable %out_pointer Output
)" + globals
         + functions + R"(%main = OpFunction %void None %main_type
%entry = OpLabel
)" + body +
         R"(OpReturn
OpFunctionEnd
)";
}

std::string Names(std::initializer_list<const char*> names) {
  std::string text;
  for (const char* name : names) text += std::format("OpName %{0} \"{0}\"\n", name);
  return text;
}

ShaderProgram Load(const std::string& text, spv_target_env version = SPV_ENV_VULKAN_1_1) {
  const std::vector<uint8_t> bytes = Assemble(text, version);
  CheckValid(bytes, "the test module");
  auto program = ShaderProgram::FromBytes(bytes);
  Check(program.has_value(), program ? "" : program.error());
  if (!program) std::exit(1);
  Check(program->Serialize() == bytes, "an unchanged module should round-trip to the same bytes");
  return std::move(*program);
}

void Finish(ShaderProgram& program, std::string_view what) {
  const auto committed = program.Commit();
  Check(committed.has_value(), std::string(what) + ": " + (committed ? "" : committed.error()));
  CheckValid(program.Serialize(), what);
}

uint32_t Count(const ShaderProgram& program, uint32_t opcode) {
  return static_cast<uint32_t>(std::ranges::count(program.Instructions(), opcode, &dxp::spirv::Instruction::opcode));
}

void CheckValues() {
  const ShaderProgram program = Load(Module(Names({"color", "sum", "swapped", "inserted", "extracted", "vector", "nothing"}),
                                            "%vector = OpConstantComposite %vec2 %half %one\n%nothing = OpConstantNull %vec2\n",
                                            R"(%color = OpLoad %vec4 %in
%sum = OpFAdd %vec4 %color %color
%swapped = OpVectorShuffle %vec4 %sum %color 5 2 1 0
%inserted = OpCompositeInsert %vec4 %half %swapped 1
%copy = OpCopyObject %vec4 %inserted
%pair = OpVectorShuffle %vec2 %copy %copy 3 1
%rebuilt = OpCompositeConstruct %vec4 %one %pair %half
%extracted = OpCompositeExtract %float %rebuilt 1
OpStore %out %rebuilt
)"));
  const uint32_t color = Named(program, "color");
  const uint32_t sum = Named(program, "sum");
  const uint32_t inserted = Named(program, "inserted");
  Check(program.Trace({inserted, {0}}) == Component{color, {1}}, "Trace should follow a shuffle to its second vector");
  Check(program.Trace({inserted, {2}}) == Component{sum, {1}}, "Trace should follow a shuffle to its first vector");
  Check(program.ConstantValue({inserted, {1}}) == 0.5, "ConstantValue should follow an insert to the inserted constant");
  Check(program.Trace({Named(program, "extracted")}) == Component{sum, {0}}, "Trace should follow a construct that takes vectors");
  Check(program.ConstantValue({Named(program, "vector"), {1}}) == 1.0, "ConstantValue should read a component of a constant vector");
  Check(program.ConstantValue({Named(program, "nothing"), {1}}) == 0.0, "ConstantValue should read a component of a null constant as 0");
  Check(!program.ConstantValue({color, {0}}), "an input should not have a constant value");
  Check(program.ComponentsOf(color).size() == 4, "ComponentsOf should return all components of a vector");
  Check(program.ScalarType(program.ShapeOf(program.TypeOf(color))->scalar) == ComponentType::F32, "the scalar type of a vec4 should be F32");
}

void CheckVariables() {
  const std::string names = Names({"color", "sum", "loaded", "part", "after_call", "kept", "twice", "maybe", "secret", "mixed"});
  const ShaderProgram program = Load(Module(names, R"(%shared = OpVariable %private Private
%own = OpVariable %private Private
%condition = OpConstantTrue %bool
)",
                                            R"(%whole = OpVariable %local Function
%some = OpVariable %local Function
%passed = OpVariable %local Function
%unset = OpVariable %local Function
%color = OpLoad %vec4 %in
%sum = OpFAdd %vec4 %color %color
OpStore %whole %sum
%element = OpAccessChain %local_float %whole %two
OpStore %element %half
%loaded = OpLoad %vec4 %whole
%z = OpAccessChain %local_float %whole %two
%part = OpLoad %float %z
OpStore %whole %color
OpStore %shared %sum
OpStore %own %sum
OpStore %passed %sum
%called = OpFunctionCall %void %callee %passed
%after_call = OpLoad %vec4 %shared
%kept = OpLoad %vec4 %own
%secret = OpLoad %vec4 %passed
OpStore %some %sum
OpSelectionMerge %merge None
OpBranchConditional %condition %then %merge
%then = OpLabel
OpStore %some %color
OpStore %unset %color
OpStore %shared %color
OpBranch %merge
%merge = OpLabel
%twice = OpLoad %vec4 %some
%maybe = OpLoad %vec4 %unset
%mixed = OpLoad %vec4 %shared
OpStore %out %twice
)",
                                            R"(%callee_type = OpTypeFunction %void %local
%callee = OpFunction %void None %callee_type
%parameter = OpFunctionParameter %local
%callee_entry = OpLabel
%argument = OpLoad %vec4 %parameter
OpStore %shared %argument
OpReturn
OpFunctionEnd
)"));
  const auto id = [&](const char* name) { return Named(program, name); };
  Check(program.Trace({id("loaded"), {1}}) == Component{id("sum"), {1}}, "a load should be traced to the stored value");
  Check(program.ConstantValue({id("loaded"), {2}}) == 0.5, "a load should be traced to a component that was stored later");
  Check(program.Trace({id("loaded")}).id == id("loaded"), "a whole load should not be traced to a store when a component was stored later");
  Check(program.ConstantValue({id("part")}) == 0.5, "a load of a component should be traced to the store of that component");
  Check(program.Trace({id("after_call"), {0}}).id == id("after_call"), "a load after a call that writes the private variable should not be traced");
  Check(program.Trace({id("kept"), {0}}) == Component{id("sum"), {0}}, "a call should not clobber a private variable that only its caller writes");
  Check(program.Trace({id("secret"), {0}}).id == id("secret"), "a load after a call that got a pointer to the variable should not be traced");
  Check(program.Trace({id("maybe"), {0}}).id == id("maybe"), "a load of a variable that is stored on only one path should not be traced");
  Check(program.Trace({id("twice"), {3}}).id == id("twice"), "a load that two stores reach should not be traced to one of them");
  const auto merge = program.FindMerge({id("twice"), {3}});
  Check(merge && merge->kind == dxp::spirv::Merge::Kind::Variable && merge->sources.size() == 2 && std::ranges::contains(merge->sources, Component{id("sum"), {3}}) && std::ranges::contains(merge->sources, Component{id("color"), {3}}),
        "FindMerge should return both stores that reach a load");
  Check(!program.FindMerge({id("after_call"), {0}}), "FindMerge should not find sources for a load after a call that writes the variable");
  Check(program.Trace({id("mixed"), {0}}).id == id("mixed") && !program.FindMerge({id("mixed"), {0}}), "FindMerge should not find sources when a call that writes the variable reaches the load on one path");
}

// The store before the loop and the store of the previous iteration both reach the load
// in the loop header.
const std::string kLoop = Module(Names({"color", "top", "next", "phi", "body", "bottom", "header"}), "%condition = OpConstantTrue %bool\n",
                                 R"(%value = OpVariable %local Function
%color = OpLoad %vec4 %in
OpStore %value %color
OpBranch %header
%header = OpLabel
%phi = OpPhi %vec4 %color %entry %next %bottom
%top = OpLoad %vec4 %value
OpLoopMerge %end %bottom None
OpBranch %body
%body = OpLabel
%next = OpFAdd %vec4 %top %phi
OpStore %value %next
OpBranchConditional %condition %bottom %end
%bottom = OpLabel
OpBranch %header
%end = OpLabel
%last = OpLoad %vec4 %value
OpStore %out %last
)");

void CheckControlFlow() {
  ShaderProgram program = Load(kLoop);
  const auto id = [&](const char* name) { return Named(program, name); };
  const auto top = program.FindMerge(program.Trace({id("top"), {0}}));
  Check(top && top->sources.size() == 2 && std::ranges::contains(top->sources, Component{id("next"), {0}}), "a load in a loop header should have the store of the previous iteration as a source");
  const auto phi = program.FindMerge({id("phi"), {0}});
  Check(phi && phi->kind == dxp::spirv::Merge::Kind::Phi && phi->sources.size() == 2, "FindMerge should return both sources of a phi");
  const uint32_t next = program.FindDefinition(id("next"));
  Check(program.IsAvailable(id("color"), next), "a value should be available in a block that its definition dominates");
  Check(!program.IsAvailable(id("next"), program.FindDefinition(id("top"))), "a value of a later block should not be available");
  Check(program.Instructions()[program.BlockEnd(program.FindDefinition(id("top")))].opcode == 246, "BlockEnd should be the merge instruction of a loop header");

  // A phi uses its operand at the end of the predecessor. `next` dominates `bottom`,
  // so a value inserted after `next` can replace this use.
  const auto scalar = program.ShapeOf(program.TypeOf(id("next")))->scalar;
  const uint32_t vec4 = program.AddVectorType(scalar, 4);
  Check(vec4 == program.TypeOf(id("next")), "AddVectorType should return the module's own type");
  const uint32_t doubled = program.Insert(next + 1, kFAdd, vec4, {id("next"), id("next")}, 1);
  const auto replaced = program.Replace(id("next"), doubled, next + 1, 1);
  Check(replaced.has_value(), replaced ? "" : replaced.error());
  Finish(program, "replacing a value in a loop");

  ShaderProgram early = Load(kLoop);
  const uint32_t color = Named(early, "color");
  Check(!early.Replace(color, Named(early, "phi"), early.FindDefinition(Named(early, "next")), 1), "replacing a value should fail when the new value does not dominate a use");
}

const std::string kSimple = Module(Names({"color", "first", "second", "unused"}), "",
                                   R"(%color = OpLoad %vec4 %in
%first = OpFMul %vec4 %color %color
%second = OpFMul %vec4 %first %first
%unused = OpFMul %vec4 %color %first
OpStore %out %second
)");

void CheckChanges() {
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
    const uint32_t half = program.AddConstant(scalar, 0.5);
    Check(program.FindDefinition(half) != kNone, "AddConstant should return the module's own constant");
    const uint32_t third = program.AddConstant(scalar, 1.0 / 3.0);
    Check(third == program.AddConstant(scalar, 1.0 / 3.0), "the same new constant should be added once");
    const std::vector<Component> components = {{color, {2}}, {Named(program, "first"), {0}}, {third}};
    const uint32_t vec3 = program.AddVectorType(scalar, 3);
    const uint32_t mixed = program.Compose(second, components, scalar);
    const uint32_t power = program.Insert(second, kExp2, vec3, {mixed});
    const std::vector<Component> all = {{power, {0}}, {power, {2}}, {color, {3}}, {color, {0}}};
    const uint32_t result = program.Compose(second, all, scalar);
    Check(program.Compose(second, program.ComponentsOf(color), scalar) == color, "Compose should return a whole vector as it is");
    const std::vector<Component> reversed = {{color, {3}}, {color, {2}}, {color, {1}}, {color, {0}}};
    Check(program.Compose(second, reversed, scalar) != color, "Compose should build a new vector for a swizzle");
    Check(program.Replace(Named(program, "second"), result, second, 0).has_value(), "replacing a value should succeed");
    Finish(program, "replacing a value with new instructions");
    Check(Named(program, "second") == 0 && Count(program, kExp2) == 1, "an instruction that lost its last use should be removed with its OpName");
    Check(Named(program, "unused") != 0, "an instruction that was unused before should stay");
  }
  {
    // second -> first -> color: chained replacements resolve to the last value,
    // whatever order they are made in.
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t first = Named(program, "first");
    const uint32_t second = Named(program, "second");
    Check(program.Replace(second, first, program.FindDefinition(second), 1).has_value(), "replacing with an existing value should succeed");
    Check(program.Replace(first, color, program.FindDefinition(first), 2).has_value(), "replacing a value that replaces another one should succeed");
    Check(!program.Replace(first, second, program.FindDefinition(second), 3), "replacing a value twice should fail");
    Finish(program, "replacing a value with a replaced one");
    Check(Count(program, kFMul) == 1 && Named(program, "unused") != 0, "both replaced instructions should be removed");
  }
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t first = Named(program, "first");
    const uint32_t second = Named(program, "second");
    const uint32_t end = program.BlockEnd(program.FindDefinition(first));
    static_cast<void>(program.Replace(second, first, program.FindDefinition(second), 1));
    static_cast<void>(program.Replace(first, second, end, 2));
    Check(!program.Commit(), "values that replace each other should fail to commit");
  }
  {
    ShaderProgram program = Load(Module(Names({"color", "gone"}), "", R"(%color = OpLoad %vec4 %in
%again = OpLoad %vec4 %in
%gone = OpFMul %vec4 %again %again
OpStore %out %gone
)"));
    const uint32_t gone = Named(program, "gone");
    Check(program.Replace(gone, Named(program, "color"), program.FindDefinition(gone), 0).has_value(), "replacing with an older value should succeed");
    Finish(program, "replacing with an older value");
    Check(Count(program, kLoad) == 1, "the operands that only the removed instruction used should be removed");
  }
  {
    // The removed instruction uses the same constant as a decoration, so the constant
    // must survive.
    ShaderProgram program = Load(Module(Names({"gone", "scope"}) + "OpDecorateId %color UniformId %scope\n", "%uint = OpTypeInt 32 0\n%scope = OpConstant %uint 3\n",
                                        R"(%color = OpLoad %vec4 %in
%gone = OpIAdd %uint %scope %scope
%user = OpIAdd %uint %gone %gone
OpStore %out %color
)"),
                                 SPV_ENV_VULKAN_1_4);
    const uint32_t gone = Named(program, "gone");
    const uint32_t scope = Named(program, "scope");
    const uint32_t one = program.AddConstant(program.TypeOf(gone), 1.0);
    Check(program.Replace(gone, one, program.FindDefinition(gone), 0).has_value(), "replacing with a constant should succeed");
    Finish(program, "replacing with a constant");
    Check(program.FindDefinition(gone) == kNone && program.FindDefinition(scope) != kNone, "a constant that a decoration uses should stay");
  }
  {
    std::string text = kSimple;
    text.erase(text.find("%glsl"), text.find("OpMemoryModel") - text.find("%glsl"));
    ShaderProgram program = Load(text);
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t power = program.Insert(second, kExp2, program.TypeOf(Named(program, "color")), {Named(program, "color")});
    Check(program.Replace(Named(program, "second"), power, second, 0).has_value(), "replacing with a GLSL function should succeed");
    Finish(program, "importing GLSL.std.450");
  }
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t first = program.FindDefinition(Named(program, "first"));
    program.SetOperand(program.FindDefinition(Named(program, "second")), 0, color);
    program.SetOperand(program.FindDefinition(Named(program, "second")), 1, color);
    program.SetOperand(program.FindDefinition(Named(program, "unused")), 1, color);
    Check(program.Instructions()[first].opcode == kFMul, "instruction indices should stay the same before the commit");
    Check(program.Commit({Named(program, "first")}).has_value(), "committing with a kept value should succeed");
    Check(Named(program, "first") != 0, "a kept value should stay without uses");
    CheckValid(program.Serialize(), "a kept value");
  }
}

// ── Capabilities and extensions ─────────────────────────────────────────────

ShaderProgram Declaring(const std::string& capability) {
  auto program = ShaderProgram::FromBytes(Assemble("OpCapability " + capability + "\nOpMemoryModel Logical GLSL450\n%void = OpTypeVoid\n%type = OpTypeFunction %void\n%main = OpFunction %void None %type\n%entry = OpLabel\nOpReturn\nOpFunctionEnd\n", SPV_ENV_UNIVERSAL_1_6));
  Check(program.has_value(), program ? "" : program.error());
  return std::move(*program);
}

// The grammar lists the capabilities that a capability implicitly declares.
// ShaderProgram may know only some of them, but must not imply any that the grammar
// does not list.
void CheckCapabilities(const std::filesystem::path& folder) {
  Grammar grammar;
  std::string text;
  static_cast<void>(glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(grammar, (folder / "spirv.core.grammar.json").string(), text));
  const auto kind = std::ranges::find(grammar.operand_kinds, "Capability", &GrammarKind::kind);
  Check(kind != grammar.operand_kinds.end(), "the grammar should have capabilities");
  if (kind == grammar.operand_kinds.end()) return;
  std::map<std::string, const GrammarEnumerant*> all;
  for (const GrammarEnumerant& it : kind->enumerants) all[it.enumerant] = &it;
  const auto number = [&](const std::string& name) { return static_cast<uint32_t>(std::stoul(all.at(name)->value.str)); };
  size_t known = 0;
  for (const auto& [name, enumerant] : all) {
    std::vector<std::string> brought = {name};
    for (size_t i = 0; i < brought.size(); ++i) {
      for (const std::string& next : all.at(brought[i])->capabilities) {
        if (!std::ranges::contains(brought, next)) brought.push_back(next);
      }
    }
    const ShaderProgram program = Declaring(name);
    for (const auto& [other, unused] : all) {
      if (!program.HasCapability(number(other))) continue;
      Check(std::ranges::contains(brought, other), std::format("{} should not imply {}", name, other));
      ++known;
    }
  }
  Check(known > all.size() + 10, "some capabilities should imply others");
  for (const auto& [name, brought] : {std::pair("Image1D", "Sampled1D"), std::pair("ImageBuffer", "SampledBuffer"), std::pair("ImageCubeArray", "SampledCubeArray"), std::pair("MultiViewport", "Geometry"), std::pair("ShaderViewportIndexLayerEXT", "Geometry")}) {
    Check(Declaring(name).HasCapability(number(brought)), std::format("{} should imply {}", name, brought));
  }
}

std::vector<uint32_t> Opcodes(const ShaderProgram& program, size_t count) {
  std::vector<uint32_t> opcodes;
  for (const auto& instruction : program.Instructions().first(count)) opcodes.push_back(instruction.opcode);
  return opcodes;
}

void CheckDeclarations() {
  constexpr uint32_t kGeometry = 2;
  constexpr uint32_t kSampledBuffer = 46;
  constexpr uint32_t kImageBuffer = 47;
  constexpr uint32_t kExtension = 10;
  constexpr uint32_t kImport = 11;
  constexpr uint32_t kMemoryModel = 14;
  constexpr uint32_t kCapability = 17;
  const std::string simple = Module(Names({"color", "second"}), "", "%color = OpLoad %vec4 %in\n%second = OpFMul %vec4 %color %color\nOpStore %out %second\n");
  std::string no_import = simple;
  no_import.erase(no_import.find("%glsl"), no_import.find("OpMemoryModel") - no_import.find("%glsl"));
  for (const spv_target_env version : kVersions) {
    // The module has no extension and no import. One commit adds both and a capability,
    // each in its section, whatever the order of the calls.
    ShaderProgram program = Load(no_import, version);
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t color = Named(program, "color");
    const uint32_t power = program.Insert(second, kExp2, program.TypeOf(color), {color});
    Check(program.Replace(Named(program, "second"), power, second, 0).has_value(), "replacing with a GLSL function should succeed");
    Check(!program.HasExtension("SPV_KHR_storage_buffer_storage_class") && program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "AddExtension should add a new extension");
    Check(program.HasExtension("SPV_KHR_storage_buffer_storage_class") && !program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "AddExtension should add an extension only once");
    Check(!program.HasCapability(kImageBuffer) && program.AddCapability(kImageBuffer), "AddCapability should add a new capability");
    Check(!program.AddCapability(kImageBuffer) && !program.AddCapability(kSampledBuffer), "AddCapability should not add a declared or an implied capability");
    Check(!program.AddCapability(1), "AddCapability should not add a capability of the module itself");
    Finish(program, "declarations in empty sections");
    Check(Opcodes(program, 5) == std::vector<uint32_t>{kCapability, kCapability, kExtension, kImport, kMemoryModel}, "each new declaration should be in its section");
    Check(!program.AddCapability(kImageBuffer) && !program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "added declarations should be known after a commit");

    // Both sections have entries, so the new extension and capability are appended.
    Check(program.AddExtension("SPV_KHR_multiview") && program.AddCapability(kGeometry), "a second extension and capability should be added");
    Finish(program, "declarations in used sections");
    Check(Opcodes(program, 7) == std::vector<uint32_t>{kCapability, kCapability, kCapability, kExtension, kExtension, kImport, kMemoryModel}, "each new declaration should be at the end of its section");
    Check(program.AddedCapabilities() == std::vector<uint32_t>{kImageBuffer, kGeometry}, "AddedCapabilities should return both capabilities");
    Check(program.AddedExtensions() == std::vector<std::string>{"SPV_KHR_storage_buffer_storage_class", "SPV_KHR_multiview"}, "AddedExtensions should return both extensions");
    const auto read = ShaderProgram::FromBytes(program.Serialize());
    Check(read && read->HasExtension("SPV_KHR_multiview") && read->HasExtension("SPV_KHR_storage_buffer_storage_class") && read->HasCapability(kSampledBuffer), "the declarations of a parsed module should be known");
    Check(read && read->AddedCapabilities().empty() && read->AddedExtensions().empty(), "a parsed module should have no added declarations");
  }
}

// ── Instructions without a result ───────────────────────────────────────────

const std::string kEffects = Module(Names({"color", "first", "second", "last", "own", "shared", "out"}), "%shared = OpVariable %private Private\n",
                                    R"(%own = OpVariable %local Function
%color = OpLoad %vec4 %in
OpStore %own %color
OpStore %shared %color
%first = OpLoad %vec4 %own
%second = OpLoad %vec4 %shared
%last = OpFAdd %vec4 %first %second
OpStore %out %last
)");

void CheckStores() {
  for (const spv_target_env version : kVersions) {
    // From SPIR-V 1.4 on the entry point must list the private variable too.
    const std::string text = version == SPV_ENV_UNIVERSAL_1_0 ? kEffects : std::string(kEffects).replace(kEffects.find("%in %out\n"), 9, "%in %out %shared\n");
    ShaderProgram program = Load(text, version);
    const auto id = [&](const char* name) { return Named(program, name); };
    const uint32_t color = id("color");
    const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
    Check(program.Trace({id("first"), {1}}) == Component{color, {1}} && program.Trace({id("second"), {1}}) == Component{color, {1}}, "loads should be traced to the module's own stores");

    // Store to a whole variable and to one component of the other. The stores are the
    // only uses of the inserted values.
    const uint32_t first = program.FindDefinition(id("first"));
    const uint32_t doubled = program.Insert(first, kFAdd, program.TypeOf(color), {color, color});
    Check(program.Insert(first, kStore, 0, {id("own"), doubled}) == 0, "an inserted store should not have a result id");
    const uint32_t pointer = program.AddType(32, {6, scalar});
    const uint32_t index = program.AddConstant(program.AddType(21, {32, 1}), 1.0);
    const uint32_t part = program.Insert(first, kAccessChain, pointer, {id("shared"), index});
    program.Insert(first, kStore, 0, {part, program.AddConstant(scalar, 0.25)});
    Finish(program, "inserted stores");
    Check(Count(program, kStore) == 5 && program.FindDefinition(doubled) != kNone && program.FindDefinition(part) != kNone, "inserted stores should stay with the values that only they use");
    Check(program.Trace({id("first"), {1}}) == Component{doubled, {1}}, "a load should be traced to an inserted store after the commit");
    Check(program.ConstantValue({id("second"), {1}}) == 0.25, "a load should be traced to an inserted store of a component");
    Check(program.Trace({id("second"), {0}}) == Component{color, {0}}, "a store of one component should not affect the others");
    Check(program.StoresTo(id("own")).size() == 2 && program.StoresTo(id("shared")).size() == 2, "StoresTo should return all stores to a variable");

    // Store to an output in another commit.
    program.Insert(program.BlockEnd(program.FindDefinition(id("last"))), kStore, 0, {id("out"), doubled});
    Finish(program, "a store in another commit");
    Check(Count(program, kStore) == 6, "a store in another commit should be in the module");
  }

  // A rewrite can store the value it replaces. The store is then its only use.
  ShaderProgram stored = Load(Module(Names({"color", "old", "own"}), "", "%own = OpVariable %local Function\n%color = OpLoad %vec4 %in\n%old = OpFMul %vec4 %color %color\nOpStore %out %old\n"));
  const uint32_t old = Named(stored, "old");
  const uint32_t after_old = stored.FindDefinition(old) + 1;
  stored.Insert(after_old, kStore, 0, {Named(stored, "own"), old}, 1);
  Check(stored.Replace(old, Named(stored, "color"), after_old, 1).has_value(), "replacing a stored value should succeed");
  Finish(stored, "storing a replaced value");
  Check(stored.FindDefinition(old) != kNone && stored.StoresTo(Named(stored, "own")).size() == 1, "a store of the replaced value should keep that value");

  // The inserted store reaches the load in the loop header only through the back edge,
  // so the load keeps two sources.
  ShaderProgram loop = Load(kLoop);
  const uint32_t next = loop.FindDefinition(Named(loop, "next"));
  const uint32_t top = Named(loop, "top");
  const auto before = loop.FindMerge(loop.Trace({top, {0}}));
  const uint32_t color = Named(loop, "color");
  const uint32_t value = loop.Instructions()[loop.FindDefinition(top)].operands[0];
  const uint32_t half = loop.Insert(loop.BlockEnd(next), kFMul, loop.TypeOf(color), {color, color});
  loop.Insert(loop.BlockEnd(next), kStore, 0, {value, half});
  Finish(loop, "a store in a loop");
  const auto after = loop.FindMerge(loop.Trace({Named(loop, "top"), {0}}));
  Check(before && after && after->sources.size() == 2 && std::ranges::contains(after->sources, Component{half, {0}}), "a load in a loop header should have the inserted store of the loop body as a source");
}

void CheckOtherEffects() {
  for (const spv_target_env version : kVersions) {
    std::string text = Module(Names({"color", "image", "at"}) + "OpDecorate %image DescriptorSet 0\nOpDecorate %image Binding 1\n",
                              "%ivec2 = OpTypeVector %int 2\n%at = OpConstantComposite %ivec2 %zero %two\n%image_type = OpTypeImage %float 2D 0 0 0 2 Rgba16f\n"
                              "%image_pointer = OpTypePointer UniformConstant %image_type\n%image = OpVariable %image_pointer UniformConstant\n",
                              "%color = OpLoad %vec4 %in\nOpStore %out %color\n");
    if (version != SPV_ENV_UNIVERSAL_1_0) text.replace(text.find("%in %out\n"), 9, "%in %out %image\n");
    ShaderProgram program = Load(text, version);
    const uint32_t color = Named(program, "color");
    const uint32_t end = program.BlockEnd(program.FindDefinition(color));
    const uint32_t doubled = program.Insert(end, kFAdd, program.TypeOf(color), {color, color});
    const uint32_t image = program.Insert(end, kLoad, program.Instructions()[program.FindDefinition(program.TypeOf(Named(program, "image")))].operands[1], {Named(program, "image")});
    program.Insert(end, kImageWrite, 0, {image, Named(program, "at"), doubled});
    const uint32_t integer = program.AddType(21, {32, 1});
    program.Insert(end, kMemoryBarrier, 0, {program.AddConstant(integer, 1.0), program.AddConstant(integer, 2048.0 + 8.0)});
    Finish(program, "writing an image");
    Check(Count(program, kImageWrite) == 1 && Count(program, kMemoryBarrier) == 1 && program.FindDefinition(doubled) != kNone, "an image write and a barrier should stay with their operands");
  }
}

// Returns the components of all outputs. Empty for a discarded pixel.
std::vector<double> Draw(const ShaderProgram& program, uint32_t seed) {
  std::vector<double> numbers;
  for (const auto& [id, value] : Interpreter(program, seed).Run()) {
    for (const Value& part : value.parts) numbers.push_back(part.number);
  }
  return numbers;
}

void CheckKill() {
  constexpr uint32_t kLessThan = 184;
  for (const spv_target_env version : kVersions) {
    for (const std::string* text : {&kSimple, &kLoop}) {
      const ShaderProgram old = Load(*text, version);
      ShaderProgram program = Load(*text, version);
      const uint32_t color = Named(program, "color");
      const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
      const uint32_t half = program.AddConstant(scalar, 0.5);
      // In kLoop the second discard is in the loop body.
      const uint32_t first = program.FindDefinition(color) + 1;
      const uint32_t second = program.FindDefinition(Named(program, text == &kSimple ? "second" : "next"));
      for (const auto& [before, component] : {std::pair(first, 0U), std::pair(second, 1U)}) {
        const uint32_t number = program.Compose(before, std::vector<Component>{{color, {component}}}, scalar);
        program.InsertKill(before, program.Insert(before, kLessThan, program.AddType(20, {}), {number, half}));
      }
      Finish(program, "discarding pixels");
      Check(Count(program, kKill) == 1 && Count(program, kFunction) == Count(old, kFunction) + 1, "all discards should share one helper function");
      if (text == &kLoop) continue;  // The loop's condition is constant, so it never ends.
      uint32_t killed = 0;
      for (uint32_t seed = 1; seed <= 24; ++seed) {
        const std::map<uint32_t, Value> outputs = Interpreter(old, seed).Run();
        const std::vector<double> drawn = Draw(program, seed);
        killed += static_cast<uint32_t>(drawn.empty());
        Check(drawn.empty() || drawn == Draw(old, seed), "a pixel that is not discarded should not change");
        // The output is the input to the power of 4.
        const auto root = [&](size_t i) { return std::sqrt(std::sqrt(outputs.begin()->second.parts.at(i).number)); };
        if (!drawn.empty()) Check(root(0) > 0.499 && root(1) > 0.499, "a pixel below the threshold should be discarded");
      }
      Check(killed > 0 && killed < 24, "some but not all pixels should be discarded");

      // A discard in another commit reuses the helper function.
      program.InsertKill(program.FindDefinition(Named(program, "second")), program.AddConstant(program.AddType(20, {}), 0.0));
      Finish(program, "a discard in another commit");
      Check(Count(program, kKill) == 1, "a later commit should reuse the helper function");
    }
  }
}

void CheckMisplaced() {
  const auto fails = [](const std::string& text, const auto& change, std::string_view message) {
    ShaderProgram program = Load(text);
    change(program);
    const auto committed = program.Commit();
    Check(!committed && committed.error() == message, std::format("expected the error \"{}\", got \"{}\"", message, committed ? "none" : committed.error()));
  };
  constexpr std::string_view kOutside = "an instruction is inserted outside of a block";
  constexpr std::string_view kEnds = "an instruction that ends a block is inserted into one";
  fails(kSimple, [](ShaderProgram& program) { program.Insert(program.FindDefinition(Named(program, "second")), kKill, 0, {}); }, kEnds);
  fails(kSimple, [](ShaderProgram& program) { program.Insert(program.FirstFunction() + 1, 0, 0, {}); }, kOutside);
  fails(kLoop, [](ShaderProgram& program) { program.Insert(program.FindDefinition(Named(program, "body")), 0, 0, {}); }, kOutside);
  fails(kSimple, [](ShaderProgram& program) { program.Insert(static_cast<uint32_t>(program.Instructions().size()), 0, 0, {}); }, kOutside);
}

// ── Broken modules ──────────────────────────────────────────────────────────

// Runs every query that a recipe can run. They only have to terminate and to stay
// inside of the module.
void Visit(const ShaderProgram& program) {
  const uint32_t count = static_cast<uint32_t>(program.Instructions().size());
  for (uint32_t i = 0; i < count; ++i) {
    const dxp::spirv::Instruction& instruction = program.Instructions()[i];
    if (instruction.id == 0) continue;
    for (const Component& component : program.ComponentsOf(instruction.id)) {
      const Component traced = program.Trace(component);
      static_cast<void>(program.ConstantValue(traced));
      static_cast<void>(program.FindMerge(traced));
    }
    static_cast<void>(program.StoresTo(instruction.id));
    static_cast<void>(program.IsAvailable(instruction.id, count - 1));
    if (program.IsReachable(i)) {
      static_cast<void>(program.IsAvailable(instruction.id, program.BlockEnd(i)));
      static_cast<void>(program.VariablesBegin(i));
    }
  }
}

void CheckBroken(const std::string& text) {
  const std::vector<uint8_t> bytes = Assemble(text);
  const std::vector<uint32_t> words = ToWords(bytes);
  std::vector<bool> ends(words.size() + 1);  // Whether an instruction ends at this word.
  for (size_t at = 5; at <= words.size(); at += at < words.size() ? words[at] >> 16 : 1) ends[at] = true;
  for (size_t size = 0; size < bytes.size(); ++size) {
    const auto program = ShaderProgram::FromBytes(std::span(bytes).first(size));
    const bool inside = size > 20 && !(size % 4 == 0 && ends[size / 4]);
    Check(!program && (!inside || program.error().contains("cut short")), std::format("a module that is cut at byte {} should be rejected", size));
  }
  size_t rejected = 0;
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 1U, 0xFFFFFFFFU, 0x7FFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      auto program = ShaderProgram::FromBytes(ToBytes(changed));
      if (!program) {
        ++rejected;
        Check(!program.error().empty(), "a rejected module should have an error message");
        continue;
      }
      Visit(*program);
      const auto& instructions = program->Instructions();
      for (uint32_t at = 0; at < instructions.size(); ++at) {
        if (instructions[at].opcode != kFMul && instructions[at].opcode != kFAdd && instructions[at].opcode != kLoad) continue;
        static_cast<void>(program->Replace(instructions[at].id, instructions[at].operands[0], at, 0));
      }
      static_cast<void>(program->Commit());
    }
  }
  Check(rejected > words.size(), "many corrupted modules should be rejected");
}

void CheckRejected(const std::string& text, const std::string& from, const std::string& to, std::string_view message) {
  std::string changed = text;
  changed.replace(changed.find(from), from.size(), to);
  const auto program = ShaderProgram::FromBytes(Assemble(changed));
  Check(!program && program.error().contains(message), std::format("\"{}\" instead of \"{}\" should be rejected", to, from));
}

void CheckMessages() {
  for (const auto& [decoration, name] : {std::pair(std::vector<uint32_t>{2U << 16 | 71U, 1}, "OpDecorate"), std::pair(std::vector<uint32_t>{3U << 16 | 72U, 1, 0}, "OpMemberDecorate")}) {
    std::vector<uint32_t> words = ToWords(Assemble(kSimple));
    words.insert(words.begin() + 5, decoration.begin(), decoration.end());
    const auto program = ShaderProgram::FromBytes(ToBytes(words));
    Check(!program && program.error() == std::format("an {} is too short", name), std::format("an {} without its decoration should be rejected", name));
  }
  CheckRejected(kLoop, "OpBranch %body", "OpBranch %next", "a branch goes to");
  CheckRejected(kLoop, "OpBranch %body\n", "", "a block has no end");
  CheckRejected(kLoop, "OpFunctionEnd\n", "", "its last function has no end");
  CheckRejected(kLoop, "OpMemoryModel Logical GLSL450\n", "", "no memory model");

  std::vector<uint32_t> words = ToWords(Assemble(kSimple));
  const auto multiply = std::ranges::find(words, (5U << 16) | kFMul);
  multiply[7] = multiply[2];
  const auto twice = ShaderProgram::FromBytes(ToBytes(words));
  Check(!twice && twice.error().contains("defined twice"), "an id with two definitions should be rejected");
  words[3] = 0xFFFFFFFF;
  const auto large = ShaderProgram::FromBytes(ToBytes(words));
  Check(!large && large.error().contains("bound"), "a module with an id bound that is too large should be rejected");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_program_test <folder of the grammar files>\n";
    return 1;
  }
  CheckTable(argv[1]);
  CheckValues();
  CheckVariables();
  CheckControlFlow();
  CheckChanges();
  CheckCapabilities(argv[1]);
  CheckDeclarations();
  CheckStores();
  CheckOtherEffects();
  CheckKill();
  CheckMisplaced();
  CheckMessages();
  CheckBroken(kLoop);
  CheckBroken(kSimple);
  if (failures == 0) std::cout << "spirv_program_test passed\n";
  return failures == 0 ? 0 : 1;
}
