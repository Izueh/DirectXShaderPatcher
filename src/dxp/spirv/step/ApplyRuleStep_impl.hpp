#pragma once

#include <expected>
#include <string>

#include <dxp/spirv/step/ApplyRuleStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

std::expected<dxp::ApplyRuleResults, std::string> Execute(const ApplyRuleStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const ApplyRuleStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const ApplyRuleStep& step, const dxp::ApplyRuleResults& results, const ExecutionContext& ctx);
std::expected<void, std::string> ResolveCBufferReferences(const ApplyRuleStep& step, const dxp::detail::CBufferLayouts& layouts);

/// @brief YAML deserialization struct for ApplyRuleStep.
struct ApplyRuleData {
  std::string name;
  RewriteKind rewrite_mode = RewriteKind::Replace;
  MatchKind match_mode = MatchKind::First;
  bool required = true;
  dxp::ConditionData condition;
  Rule rule;

  [[nodiscard]] auto Compile() const -> std::expected<ApplyRuleStep, std::string> {
    return ApplyRuleStep{.name = name, .required = required, .rewrite_mode = rewrite_mode, .condition = condition.Compile(), .match_mode = match_mode, .rule = rule};
  }
};

}  // namespace dxp::spirv::step
