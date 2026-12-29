#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Counts instructions by opcode in all functions of the module.
/// Publishes State[name] = true and Results[name] with per-opcode counts, which
/// conditions read as `<step>.<opcode>` (e.g. `<step>.FMul` or `<step>.GLSL.Exp2`).
struct CheckOpcodeCountStep {
  static constexpr std::string_view kind = "check_opcode_count";
  using Results = dxp::CheckOpcodeCountResults;
  std::string name;
  std::vector<std::string> opcodes;
  bool required = true;
  std::optional<ConditionNode> condition;
};

}  // namespace dxp::spirv::step
