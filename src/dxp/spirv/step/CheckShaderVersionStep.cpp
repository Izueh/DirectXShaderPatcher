#include <dxp/spirv/step/CheckShaderVersionStep.hpp>

#include <expected>
#include <format>
#include <string>

#include "dxp/spirv/step/CheckShaderVersionStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckShaderVersionResults, std::string> Execute(const CheckShaderVersionStep& step, ExecutionContext& ctx) {
  ctx.state[step.name] = ctx.major_version == step.major_version && ctx.minor_version == step.minor_version;
  return dxp::CheckShaderVersionResults{.major_version = step.major_version, .minor_version = step.minor_version};
}

std::expected<void, std::string> Validate(const CheckShaderVersionStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  return ValidateCondition<CheckShaderVersionStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const CheckShaderVersionStep& /*step*/, const dxp::CheckShaderVersionResults& results, const ExecutionContext& ctx) {
  if (ctx.major_version == results.major_version && ctx.minor_version == results.minor_version) {
    return std::format("verified SPIR-V {}.{}", results.major_version, results.minor_version);
  }
  return std::format("expected SPIR-V {}.{}, got {}.{}: no match", results.major_version, results.minor_version, ctx.major_version, ctx.minor_version);
}

static_assert(RecipeStep<CheckShaderVersionStep>);
static_assert(ExecutableStep<CheckShaderVersionStep, ExecutionContext>);

}  // namespace dxp::spirv::step
