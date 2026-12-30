#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "dxp/Condition.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Step that applies a single SPIR-V rewrite rule.
struct ApplyRuleStep {
  static constexpr std::string_view kind = "apply_rule";
  using Results = dxp::ApplyRuleResults;
  std::string name;
  bool required = true;
  RewriteKind rewrite_mode = RewriteKind::Replace;
  std::optional<ConditionNode> condition;
  MatchKind match_mode = MatchKind::First;
  Rule rule;
};

}  // namespace dxp::spirv::step
