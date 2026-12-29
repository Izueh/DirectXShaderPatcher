#pragma once

#include <expected>
#include <string>
#include <vector>

#include <dxp/spirv/step/CheckOpcodeCountStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

/// @brief Executes the CheckOpcodeCountStep against the shader program.
/// @param step The step to execute.
/// @param ctx Execution context containing the shader program.
/// @return Results with opcode counts, or error message.
std::expected<dxp::CheckOpcodeCountResults, std::string> Execute(const CheckOpcodeCountStep& step, ExecutionContext& ctx);

/// @brief Validates the CheckOpcodeCountStep.
/// @param step The step to validate.
/// @param ctx Validation context.
/// @return void on success, error message on failure.
std::expected<void, std::string> Validate(const CheckOpcodeCountStep& step, ValidationContext& ctx);
/// @brief Formats the step's result as a Trace log message.
std::string DescribeOutcome(const CheckOpcodeCountStep& step, const dxp::CheckOpcodeCountResults& results, const ExecutionContext& ctx);

/// @brief YAML deserialization struct for CheckOpcodeCountStep.
struct CheckOpcodeCountData {
  std::string name;
  std::vector<std::string> opcodes;
  dxp::ConditionData condition;
  bool required = true;

  /// @brief Compiles this YAML data into a CheckOpcodeCountStep.
  [[nodiscard]] auto Compile() const -> std::expected<CheckOpcodeCountStep, std::string> {
    return CheckOpcodeCountStep{.name = name, .opcodes = opcodes, .required = required, .condition = condition.Compile()};
  }
};

}  // namespace dxp::spirv::step
