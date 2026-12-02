// SM5 typed variable immediates and captured index replay.
//
// 1. A variable in a typed immediates array is converted by value to the array's type at emit:
//    an env double 4.5 in immediates_f32 is 4.5f (it was the bits of the integer 4, a denormal),
//    an env integer 16 in immediates_f32 is 16.0f, an env integer in immediates_u32 is itself.
// 2. A variable that the array's type can't represent (4.5 in immediates_u32) fails the run.
// 3. A variable in a match pattern's typed immediates array matches its value only (it was a wildcard).
// 4. A captured operand with explicit indices keeps its entry at `any: true` positions, and index
//    captures replay through both emit paths: same cbuffer register, another element.
// 5. `any: true` on an emit index without a capture is rejected.

#include <bit>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dxp/sm5/Recipe.hpp"
#include "src/dxp/sm5/ShaderProgram.hpp"
#include "tests/helper/TestHelper.hpp"

namespace {

using dxp::sm5::model::Instruction;
using dxp::sm5::model::Opcode;
using dxp::sm5::model::OperandType;

// The test shader (0x7AFF256C) has `mul r1.w, r1.w, l(255.000000)`, `mad r0.zw, r0.xxxy, cb0[66].xxxy, cb0[66].wwwz`
// and `and r2.z, r2.z, cb1[2].y`.

struct RunResult {
  bool executed = false;
  std::string error;
  std::optional<dxp::sm5::ShaderProgram> program;
};

RunResult Run(const std::filesystem::path& shader, const std::string& yaml, const std::function<void(dxp::sm5::Recipe&)>& set_env = {}) {
  RunResult result;
  auto parsed = dxp::sm5::Recipe::ParseFromText(yaml, "typed-variable-immediates-test");
  if (!parsed) {
    result.error = "parse: " + parsed.error();
    return result;
  }
  auto recipe = std::move(*parsed);
  if (set_env) set_env(recipe);
  std::vector<uint8_t> bytes;
  if (!ReadFile(shader.string(), bytes)) {
    result.error = "failed to read " + shader.string();
    return result;
  }
  auto report = recipe.Execute(bytes);
  if (!report) {
    result.error = report.error();
    return result;
  }
  result.executed = true;
  auto program = dxp::sm5::ShaderProgram::FromBytes(report->output_bytes);
  if (!program) {
    result.error = "re-parse: " + program.error();
    return result;
  }
  result.program = std::move(*program);
  return result;
}

// The first instruction with this opcode whose operand `operand` is of type `type`
const Instruction* Find(const dxp::sm5::ShaderProgram& program, Opcode opcode, size_t operand, OperandType type) {
  for (const auto& instr : program.instructions) {
    if (instr.opcode == opcode && instr.operands.size() > operand && instr.operands[operand].type == type) return &instr;
  }
  return nullptr;
}

uint32_t Lo(const Instruction& instr, size_t operand, size_t entry) {
  const auto& entries = instr.operands[operand].index_entries;
  return entries.size() > entry ? entries[entry].immediate_lo.value_or(0xFFFFFFFFU) : 0xFFFFFFFFU;
}

// Replaces the mul by 255 with a mov of one typed immediate built from `value`
std::string EmitImmediateRecipe(const std::string& array) {
  return R"YAML(version: 1
steps:
  - kind: apply_rule
    name: emit_variable
    rule:
      match:
        - opcode: mul
          operands:
            - {type: temp, capture: dst}
            - {type: temp}
            - {type: immediate32}
      emit:
        - opcode: mov
          operands:
            - {capture: dst}
            - {type: immediate32, )YAML" + array + R"YAML(: [value]}
)YAML";
}

bool ExpectImmediate(const std::filesystem::path& shader, const std::string& array, const std::function<void(dxp::sm5::Recipe&)>& set_env, uint32_t expected, const char* label) {
  auto result = Run(shader, EmitImmediateRecipe(array), set_env);
  if (!result.program) {
    std::cerr << "  " << label << ": " << result.error << "\n";
    return false;
  }
  const Instruction* mov = Find(*result.program, Opcode::Mov, 1, OperandType::Immediate32);
  if (mov == nullptr) {
    std::cerr << "  " << label << ": emitted mov not found\n";
    return false;
  }
  const uint32_t got = Lo(*mov, 1, 0);
  if (mov->operands[1].index_entries.empty() || mov->operands[1].index_entries[0].immediate_hi.has_value()) {
    std::cerr << "  " << label << ": a 32-bit immediate must carry no hi dword (it would be encoded as an extra token)\n";
    return false;
  }
  if (got != expected) {
    std::cerr << "  " << label << ": expected 0x" << std::hex << expected << ", got 0x" << got << std::dec << "\n";
    return false;
  }
  std::cout << "  " << label << ": correct\n";
  return true;
}

bool TestEmitConversions(const std::filesystem::path& shader) {
  bool ok = true;
  ok &= ExpectImmediate(shader, "immediates_f32", [](auto& r) { r.SetEnv("value", 4.5); }, std::bit_cast<uint32_t>(4.5F), "f32 from double");
  ok &= ExpectImmediate(shader, "immediates_f32", [](auto& r) { r.SetEnv("value", static_cast<int32_t>(16)); }, std::bit_cast<uint32_t>(16.0F), "f32 from integer");
  ok &= ExpectImmediate(shader, "immediates_u32", [](auto& r) { r.SetEnv("value", static_cast<int32_t>(16)); }, 16U, "u32 from integer");
  ok &= ExpectImmediate(shader, "immediates_u32", [](auto& r) { r.SetEnv("value", 16.0); }, 16U, "u32 from integral double");
  ok &= ExpectImmediate(shader, "immediates_i32", [](auto& r) { r.SetEnv("value", static_cast<int32_t>(-3)); }, static_cast<uint32_t>(-3), "i32 from negative integer");
  return ok;
}

bool TestEmitUnrepresentable(const std::filesystem::path& shader) {
  auto result = Run(shader, EmitImmediateRecipe("immediates_u32"), [](auto& r) { r.SetEnv("value", 4.5); });
  if (result.executed) {
    std::cerr << "  u32 from 4.5: expected a failure, the run succeeded\n";
    return false;
  }
  if (result.error.find("can't be represented") == std::string::npos) {
    std::cerr << "  u32 from 4.5: unexpected error: " << result.error << "\n";
    return false;
  }
  std::cout << "  u32 from 4.5: rejected\n";
  return true;
}

bool TestMatchVariable(const std::filesystem::path& shader) {
  const std::string yaml = R"YAML(version: 1
steps:
  - kind: apply_rule
    name: match_variable
    required: false
    rule:
      match:
        - opcode: mul
          operands:
            - {type: temp, capture: dst}
            - {type: temp}
            - {type: immediate32, immediates_f32: [scale]}
      emit:
        - opcode: mov
          operands:
            - {capture: dst}
            - {type: immediate32, immediates_u32: [1234567]}
)YAML";
  bool ok = true;
  for (const auto& [scale, should_match] : {std::pair{255.0, true}, std::pair{254.0, false}}) {
    auto result = Run(shader, yaml, [scale](auto& r) { r.SetEnv("scale", scale); });
    if (!result.program) {
      std::cerr << "  match scale " << scale << ": " << result.error << "\n";
      ok = false;
      continue;
    }
    const Instruction* mov = Find(*result.program, Opcode::Mov, 1, OperandType::Immediate32);
    const bool matched = mov != nullptr && Lo(*mov, 1, 0) == 1234567U;
    if (matched != should_match) {
      std::cerr << "  match scale " << scale << ": expected " << (should_match ? "a match" : "no match") << "\n";
      ok = false;
    } else {
      std::cout << "  match scale " << scale << ": " << (matched ? "matched" : "no match") << ", correct\n";
    }
  }
  return ok;
}

bool TestCapturedIndexReplay(const std::filesystem::path& shader) {
  // cb1[2].y: keep the captured register with `any`, and replay the index capture, both through a
  // captured operand and through a plain cbuffer operand
  const std::string yaml = R"YAML(version: 1
steps:
  - kind: add_resource
    name: temps
    temps: [a, b, c]
  - kind: apply_rule
    name: replay
    rewrite_mode: replace
    rule:
      match:
        - opcode: and
          operands:
            - {type: temp, capture: and_dst}
            - {type: temp, capture: and_src}
            - type: constant_buffer
              capture: flags_cb
              indices: [{capture: flags_reg}, {immediate_lo: 2}]
      emit:
        - opcode: mov
          operands:
            - {type: temp, handle: {name: a}, components: {selection_mode: mask, value: x}}
            - capture: flags_cb
              indices: [{any: true}, {immediate_lo: 5}]
        - opcode: mov
          operands:
            - {type: temp, handle: {name: b}, components: {selection_mode: mask, value: x}}
            - capture: flags_cb
              indices: [{capture: flags_reg}, {immediate_lo: 6}]
        - opcode: mov
          operands:
            - {type: temp, handle: {name: c}, components: {selection_mode: mask, value: x}}
            - type: constant_buffer
              indices: [{capture: flags_reg}, {immediate_lo: 7}]
              components: {selection_mode: select, value: x}
        - opcode: and
          operands:
            - {capture: and_dst}
            - {capture: and_src}
            - {capture: flags_cb}
)YAML";
  auto result = Run(shader, yaml);
  if (!result.program) {
    std::cerr << "  captured index replay: " << result.error << "\n";
    return false;
  }
  std::vector<std::pair<uint32_t, uint32_t>> found;
  for (const auto& instr : result.program->instructions) {
    if (instr.opcode == Opcode::Mov && instr.operands.size() == 2 && instr.operands[1].type == OperandType::CBuffer) {
      found.emplace_back(Lo(instr, 1, 0), Lo(instr, 1, 1));
    }
  }
  const std::vector<std::pair<uint32_t, uint32_t>> expected = {{1, 5}, {1, 6}, {1, 7}};
  if (found != expected) {
    std::cerr << "  captured index replay: expected cb1[5], cb1[6], cb1[7], got";
    for (const auto& [reg, element] : found) std::cerr << " cb" << reg << "[" << element << "]";
    std::cerr << "\n";
    return false;
  }
  std::cout << "  captured index replay: cb1[5], cb1[6], cb1[7], correct\n";
  return true;
}

bool TestAnyWithoutCaptureRejected(const std::filesystem::path& shader) {
  const std::string yaml = R"YAML(version: 1
steps:
  - kind: add_resource
    name: temps
    temps: [a]
  - kind: apply_rule
    name: bad_any
    rule:
      match:
        - opcode: and
      emit:
        - opcode: mov
          operands:
            - {type: temp, handle: {name: a}, components: {selection_mode: mask, value: x}}
            - type: constant_buffer
              indices: [{any: true}, {immediate_lo: 7}]
              components: {selection_mode: select, value: x}
)YAML";
  auto result = Run(shader, yaml);
  if (result.executed || result.error.find("needs the operand's capture") == std::string::npos) {
    std::cerr << "  any without capture: expected a validation error, got: " << (result.executed ? "success" : result.error) << "\n";
    return false;
  }
  std::cout << "  any without capture: rejected\n";
  return true;
}

}  // namespace

int main(int argc, char** argv_) {
  const std::span<char*> args(argv_, static_cast<size_t>(argc));
  if (argc != 2) {
    std::cerr << "Usage: sm5_recipe_typed_variable_immediates_test <input.ps_5_0.cso>\n";
    return 1;
  }
  bool ok = true;
  ok &= TestEmitConversions(args[1]);
  ok &= TestEmitUnrepresentable(args[1]);
  ok &= TestMatchVariable(args[1]);
  ok &= TestCapturedIndexReplay(args[1]);
  ok &= TestAnyWithoutCaptureRejected(args[1]);
  if (ok) {
    std::cout << "SM5 typed variable immediates tests passed.\n";
  } else {
    std::cerr << "SM5 typed variable immediates tests FAILED.\n";
  }
  std::cout.flush();
  return ok ? 0 : 1;
}
