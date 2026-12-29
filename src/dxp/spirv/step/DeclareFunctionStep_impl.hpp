#pragma once

#include <expected>
#include <string>
#include <vector>

#include <dxp/spirv/step/DeclareFunctionStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

/// @brief Registers the function for the emits of later rules. The module does not
/// change: a call is expanded where it is emitted.
std::expected<dxp::DeclareFunctionResults, std::string> Execute(const DeclareFunctionStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const DeclareFunctionStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const DeclareFunctionStep& step, const dxp::DeclareFunctionResults& results, const ExecutionContext& ctx);
/// @brief Checks the cbuffer fields that the function reads against the layouts of
/// earlier steps.
std::expected<void, std::string> ResolveCBufferReferences(const DeclareFunctionStep& step, const dxp::detail::CBufferLayouts& layouts);

/// @brief YAML deserialization struct for DeclareFunctionStep.
struct DeclareFunctionData {
  std::string name;
  dxp::ConditionData condition;
  bool required = true;
  std::vector<std::string> params;
  std::vector<EmitPattern> emit;
  EmitOperand return_value;

  /// @brief Compiles this YAML data into a DeclareFunctionStep.
  [[nodiscard]] auto Compile() const -> std::expected<DeclareFunctionStep, std::string> {
    return DeclareFunctionStep{.name = name, .required = required, .condition = condition.Compile(), .params = params, .emits = emit, .return_value = return_value};
  }
};

}  // namespace dxp::spirv::step

namespace glz {

template <>
struct meta<dxp::spirv::step::DeclareFunctionData> {
  using T = dxp::spirv::step::DeclareFunctionData;
  static constexpr auto value = object("name", &T::name, "condition", &T::condition, "required", &T::required,
                                       "params", &T::params, "emit", &T::emit, "return", &T::return_value);
};

}  // namespace glz
