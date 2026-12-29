#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Defines a callable helper using the shared emit instruction language.
/// Every call is inlined at the emit that makes it, so the parameters are untyped:
/// they take the type and width of the arguments.
struct DeclareFunctionStep {
  static constexpr std::string_view kind = "declare_function";
  using Results = dxp::DeclareFunctionResults;
  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;
  std::vector<std::string> params;
  std::vector<EmitPattern> emits;  ///< Must not use `replace_captured`.
  EmitOperand return_value;        ///< `return` in YAML. Can only be omitted when an emit has an effect (e.g. a store).
};

}  // namespace dxp::spirv::step
