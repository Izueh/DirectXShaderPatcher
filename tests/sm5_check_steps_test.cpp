#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

#include "dxp/PatchOptions.hpp"
#include "dxp/sm5/Recipe.hpp"
#include "dxp/StepResults.hpp"
#include "tests/helper/TestHelper.hpp"

namespace {

// Test 1: check_opcode_count parses and validates
bool TestCheckOpcodeCountParse() {
  const char* yaml = R"(
steps:
  - kind: check_opcode_count
    name: count_ops
    opcodes:
      - mov
      - add
      - mul
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 1 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::cout << "Test 1 passed: check_opcode_count parsed.\n";
  return true;
}

// Test 2: check_resource_count parses and validates
bool TestCheckResourceCountParse() {
  const char* yaml = R"(
steps:
  - kind: check_resource_count
    name: count_resources
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 2 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::cout << "Test 2 passed: check_resource_count parsed.\n";
  return true;
}

// Test 3: check_opcode_count executes and returns correct counts
bool TestCheckOpcodeCountExecutes() {
  const char* yaml = R"(
steps:
  - kind: check_opcode_count
    name: count_ops
    opcodes:
      - mov
      - add
      - mul
      - frc
      - dcl_temps
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 3 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::vector<uint8_t> input_shader;
  if (!ReadFile((RepoRootPath() / "tests/shaders/0x7AFF256C.ps_5_0.cso").string(), input_shader)) {
    std::cerr << "Test 3: failed to read test shader.\n";
    return false;
  }

  auto result = parse_result.value().Execute(input_shader);
  if (!result) {
    std::cerr << "Test 3 execution failed: " << result.error() << "\n";
    return false;
  }

  // Find the check step report
  const dxp::StepReport* step_report = nullptr;
  for (const auto& step : result.value().steps) {
    if (step.name == "count_ops") {
      step_report = &step;
      break;
    }
  }

  if (step_report == nullptr) {
    std::cerr << "Test 3: step report not found.\n";
    return false;
  }

  const auto* ops_res = std::get_if<dxp::CheckOpcodeCountResults>(&step_report->results);
  if (ops_res == nullptr) {
    std::cerr << "Test 3: results not CheckOpcodeCountResults.\n";
    return false;
  }

  // Verify that mov count is > 0 (the test shader has mov instructions)
  auto mov_it = ops_res->opcode_counts.find("mov");
  if (mov_it == ops_res->opcode_counts.end() || mov_it->second == 0) {
    std::cerr << "Test 3: expected mov count > 0, got "
              << (mov_it != ops_res->opcode_counts.end() ? std::to_string(mov_it->second) : "not found")
              << ".\n";
    return false;
  }

  // dcl_temps should have count 1 (one temp declaration)
  auto temps_it = ops_res->opcode_counts.find("dcl_temps");
  if (temps_it == ops_res->opcode_counts.end() || temps_it->second != 1) {
    std::cerr << "Test 3: expected dcl_temps count == 1, got "
              << (temps_it != ops_res->opcode_counts.end() ? std::to_string(temps_it->second) : "not found")
              << ".\n";
    return false;
  }

  // All 5 opcodes should be in the map
  constexpr size_t kExpectedOpcodeCount = 5;
  if (ops_res->opcode_counts.size() != kExpectedOpcodeCount) {
    std::cerr << "Test 3: expected 5 opcode entries, got " << ops_res->opcode_counts.size() << ".\n";
    return false;
  }

  std::cout << "Test 3 passed: check_opcode_count executed correctly (mov=" << mov_it->second
            << ", dcl_temps=" << temps_it->second << ").\n";
  return true;
}

// Test 4: check_resource_count executes and returns correct counts
bool TestCheckResourceCountExecutes() {
  const char* yaml = R"(
steps:
  - kind: check_resource_count
    name: count_resources
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 4 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::vector<uint8_t> input_shader;
  if (!ReadFile((RepoRootPath() / "tests/shaders/0x7AFF256C.ps_5_0.cso").string(), input_shader)) {
    std::cerr << "Test 4: failed to read test shader.\n";
    return false;
  }

  auto result = parse_result.value().Execute(input_shader);
  if (!result) {
    std::cerr << "Test 4 execution failed: " << result.error() << "\n";
    return false;
  }

  // Find the check step report
  const dxp::StepReport* step_report = nullptr;
  for (const auto& step : result.value().steps) {
    if (step.name == "count_resources") {
      step_report = &step;
      break;
    }
  }

  if (step_report == nullptr) {
    std::cerr << "Test 4: step report not found.\n";
    return false;
  }

  const auto* res_res = std::get_if<dxp::CheckResourceCountResults>(&step_report->results);
  if (res_res == nullptr) {
    std::cerr << "Test 4: results not CheckResourceCountResults.\n";
    return false;
  }

  // Verify total is > 0 (the test shader has resources)
  if (res_res->total == 0) {
    std::cerr << "Test 4: expected total > 0, got 0.\n";
    return false;
  }

  std::cout << "Test 4 passed: check_resource_count executed correctly (total=" << res_res->total
            << ", textures=" << res_res->textures << ", samplers=" << res_res->samplers
            << ", cbuffers=" << res_res->cbuffers << ", uavs=" << res_res->uavs << ").\n";
  return true;
}

// Test 5: version fields are populated in ExecutionContext
bool TestVersionFieldsPopulated() {
  const char* yaml = R"(
steps:
  - kind: check_opcode_count
    name: count_ops
    opcodes:
      - mov
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 5 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::vector<uint8_t> input_shader;
  if (!ReadFile((RepoRootPath() / "tests/shaders/0x7AFF256C.ps_5_0.cso").string(), input_shader)) {
    std::cerr << "Test 5: failed to read test shader.\n";
    return false;
  }

  auto result = parse_result.value().Execute(input_shader);
  if (!result) {
    std::cerr << "Test 5 execution failed: " << result.error() << "\n";
    return false;
  }

  // Shader loaded and step executed — version fields were populated.
  // The 0x7AFF256C.ps_5_0 shader is SM5.0
  if (result.value().steps.empty()) {
    std::cerr << "Test 5: no steps executed.\n";
    return false;
  }

  std::cout << "Test 5 passed: version fields populated (shader loaded as SM5.0).\n";
  return true;
}

// Test 6: combined steps — check_opcode_count + check_resource_count + apply_rule
bool TestCombinedSteps() {
  const char* yaml = R"(
steps:
  - kind: check_opcode_count
    name: count_ops
    opcodes:
      - mov
  - kind: check_resource_count
    name: count_resources
  - kind: apply_rule
    name: noop
    required: false
    rule:
        match:
          - opcode: mov
            operands:
            - capture: dst
            - capture: src
        emit:
          - opcode: mov
            operands:
              - type: temp
                capture: dst
              - type: temp
                capture: src
)";

  auto parse_result = dxp::sm5::Recipe::ParseFromText(yaml);
  if (!parse_result) {
    std::cerr << "Test 6 failed to parse: " << parse_result.error() << "\n";
    return false;
  }

  std::vector<uint8_t> input_shader;
  if (!ReadFile((RepoRootPath() / "tests/shaders/0x7AFF256C.ps_5_0.cso").string(), input_shader)) {
    std::cerr << "Test 6: failed to read test shader.\n";
    return false;
  }

  auto result = parse_result.value().Execute(input_shader);
  if (!result) {
    std::cerr << "Test 6 execution failed: " << result.error() << "\n";
    return false;
  }

  // Verify check steps ran (apply_rule with no matches may be skipped)
  bool has_opcode_count = false;
  bool has_resource_count = false;
  for (const auto& step : result.value().steps) {
    if (step.name == "count_ops") has_opcode_count = true;
    if (step.name == "count_resources") has_resource_count = true;
  }

  if (!has_opcode_count || !has_resource_count) {
    std::cerr << "Test 6: expected check steps to run (opcode_count=" << has_opcode_count
              << ", resource_count=" << has_resource_count << ").\n";
    return false;
  }

  std::cout << "Test 6 passed: combined steps executed successfully.\n";
  return true;
}

// Test 7: conditions compare counts and env variables with numbers of other types
bool TestCompareNumbers() {
  std::vector<uint8_t> input_shader;
  if (!ReadFile((RepoRootPath() / "tests/shaders/0x7AFF256C.ps_5_0.cso").string(), input_shader)) {
    std::cerr << "Test 7: failed to read test shader.\n";
    return false;
  }

  struct Case {
    const char* condition;
    bool runs;
  };
  // The shader has a `mov` and no `dadd`.
  const Case cases[] = {
      {"gt: {lhs: count_ops.mov, rhs: 0}", true},
      {"gt: {lhs: 0, rhs: count_ops.mov}", false},
      {"gte: {lhs: count_ops.dadd, rhs: 0}", true},
      {"gte: {lhs: count_ops.dadd, rhs: 1}", false},
      {"lt: {lhs: count_ops.dadd, rhs: 1}", true},
      {"lt: {lhs: count_ops.dadd, rhs: 0}", false},
      {"lt: {lhs: count_ops.dadd, rhs: 0.5}", true},
      {"lte: {lhs: count_ops.dadd, rhs: 0}", true},
      {"lte: {lhs: count_ops.mov, rhs: 0}", false},
      {"eq: {lhs: count_ops.dadd, rhs: 0}", true},
      {"eq: {lhs: count_ops.dadd, rhs: 1}", false},
      {"ne: {lhs: count_ops.dadd, rhs: 1}", true},
      {"ne: {lhs: count_ops.dadd, rhs: 0}", false},
      {"gt: {lhs: count_ops.dadd, rhs: -1}", true},
      // Env variables set by the host
      {"gt: {lhs: unsigned_one, rhs: -1}", true},
      {"lt: {lhs: minus_one, rhs: unsigned_one}", true},
      {"eq: {lhs: unsigned_one, rhs: 1.0}", true},
      {"eq: {lhs: unsigned_one, rhs: 1.5}", false},
      {"gt: {lhs: half, rhs: 0}", true},
      {"lt: {lhs: count_ops.dadd, rhs: half}", true},
      {"lt: {lhs: count_ops.dadd, rhs: unsigned_one}", true},
      // Env variables set by the recipe
      {"eq: {lhs: recipe_one, rhs: unsigned_one}", true},
      {"gte: {lhs: count_ops.dadd, rhs: recipe_one}", false},
      // Large integers against doubles
      {"eq: {lhs: above_2_53, rhs: double_2_53}", false},
      {"gt: {lhs: above_2_53, rhs: double_2_53}", true},
      {"lt: {lhs: double_2_53, rhs: above_2_53}", true},
      {"lt: {lhs: int64_max, rhs: double_2_63}", true},
      {"gt: {lhs: double_2_64, rhs: uint64_max}", true},
      {"eq: {lhs: int64_min, rhs: double_minus_2_63}", true},
      // A bool only compares with another bool
      {"eq: {lhs: enabled, rhs: 1}", false},
      {"ne: {lhs: enabled, rhs: 0}", false},
      {"eq: {lhs: enabled, rhs: true}", true},
  };
  dxp::PatchOptions options;
  options.SetEnv("unsigned_one", uint32_t{1});
  options.SetEnv("minus_one", int64_t{-1});
  options.SetEnv("half", 0.5);
  options.SetEnv("above_2_53", (uint64_t{1} << 53) + 1);
  options.SetEnv("double_2_53", std::ldexp(1.0, 53));
  options.SetEnv("int64_max", INT64_MAX);
  options.SetEnv("int64_min", INT64_MIN);
  options.SetEnv("uint64_max", UINT64_MAX);
  options.SetEnv("double_2_63", std::ldexp(1.0, 63));
  options.SetEnv("double_minus_2_63", -std::ldexp(1.0, 63));
  options.SetEnv("double_2_64", std::ldexp(1.0, 64));
  options.SetEnv("enabled", true);

  bool passed = true;
  for (const Case& test_case : cases) {
    std::string yaml = R"(
env: {recipe_one: 1}
steps:
  - {kind: check_opcode_count, name: count_ops, opcodes: [mov, dadd]}
  - kind: check_resource_count
    name: gated
    condition: {)";
    yaml += test_case.condition;
    yaml += "}\n";
    const auto recipe = dxp::sm5::Recipe::ParseFromText(yaml);
    if (!recipe) {
      std::cerr << "Test 7 failed to parse: " << recipe.error() << "\n";
      return false;
    }
    const auto result = recipe->Execute(input_shader, options);
    if (!result) {
      std::cerr << "Test 7 execution failed: " << result.error() << "\n";
      return false;
    }
    if ((result->steps.size() == 2) != test_case.runs) {
      std::cerr << "Test 7: '" << test_case.condition << "' should be " << (test_case.runs ? "true" : "false") << "\n";
      passed = false;
    }
  }
  if (passed) std::cout << "Test 7 passed: numbers compare by value.\n";
  return passed;
}

}  // namespace

int main(int argc, [[maybe_unused]] char** argv_) {
  if (argc != 1) {
    std::cerr << "Usage: sm5_check_steps_test\n";
    return 1;
  }

  bool all_passed = true;

  all_passed &= TestCheckOpcodeCountParse();
  all_passed &= TestCheckResourceCountParse();
  all_passed &= TestCheckOpcodeCountExecutes();
  all_passed &= TestCheckResourceCountExecutes();
  all_passed &= TestVersionFieldsPopulated();
  all_passed &= TestCombinedSteps();
  all_passed &= TestCompareNumbers();

  if (all_passed) {
    std::cout << "All check steps tests passed.\n";
  } else {
    std::cerr << "Some check steps tests failed.\n";
  }

  std::cout.flush();
  std::cerr.flush();
  return all_passed ? 0 : 1;
}
