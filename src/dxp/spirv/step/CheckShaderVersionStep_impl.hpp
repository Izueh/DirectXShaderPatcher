#pragma once

#include <expected>
#include <string>

#include <dxp/spirv/step/CheckShaderVersionStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

/// @brief Executes the CheckShaderVersionStep against the shader program.
/// @param step The step to execute.
/// @param ctx Execution context containing the shader program.
/// @return Results with the expected version. A mismatch is not an error: it only
/// leaves the state of the step false.
std::expected<dxp::CheckShaderVersionResults, std::string> Execute(const CheckShaderVersionStep& step, ExecutionContext& ctx);

/// @brief Validates the CheckShaderVersionStep.
/// @param step The step to validate.
/// @param ctx Validation context.
/// @return void on success, error message on failure.
std::expected<void, std::string> Validate(const CheckShaderVersionStep& step, ValidationContext& ctx);
/// @brief Formats the step's result as a Trace log message.
std::string DescribeOutcome(const CheckShaderVersionStep& step, const dxp::CheckShaderVersionResults& results, const ExecutionContext& ctx);

/// @brief YAML deserialization struct for CheckShaderVersionStep.
struct CheckShaderVersionData {
  std::string name;
  int32_t major = -1;
  int32_t minor = -1;
  dxp::ConditionData condition;
  bool required = true;

  /// @brief Compiles this YAML data into a CheckShaderVersionStep.
  [[nodiscard]] auto Compile() const -> std::expected<CheckShaderVersionStep, std::string> {
    if (major < 0 || minor < 0) return std::unexpected("check_shader_version '" + name + "': major and minor are required");
    return CheckShaderVersionStep{.name = name, .major_version = static_cast<uint32_t>(major), .minor_version = static_cast<uint32_t>(minor), .required = required, .condition = condition.Compile()};
  }
};

}  // namespace dxp::spirv::step
