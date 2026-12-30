#include <dxp/spirv/step/DeclareFunctionStep.hpp>

#include <cstdint>
#include <expected>
#include <format>
#include <string>

#include "dxp/spirv/step/DeclareFunctionStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

std::expected<dxp::DeclareFunctionResults, std::string> Execute(const DeclareFunctionStep& step, ExecutionContext& ctx) {
  // The recipe owns the step and outlives the execution.
  ctx.functions[step.name] = &step;
  ctx.state[step.name] = true;
  return dxp::DeclareFunctionResults{.functions_added = 1, .instruction_count = static_cast<uint32_t>(step.emits.size())};
}

std::expected<void, std::string> Validate(const DeclareFunctionStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  if (auto valid = ValidateFunction(step, ctx); !valid) return valid;
  return ValidateCondition<DeclareFunctionStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const DeclareFunctionStep& step, const dxp::DeclareFunctionResults& /*results*/, const ExecutionContext& /*ctx*/) {
  return std::format("declared a function of {} parameter{}", step.params.size(), step.params.size() == 1 ? "" : "s");
}

std::expected<void, std::string> ResolveCBufferReferences(const DeclareFunctionStep& step, const dxp::detail::CBufferLayouts& layouts) {
  for (const EmitPattern& emit : step.emits) {
    if (auto valid = ValidateFields(emit, layouts); !valid) return valid;
  }
  return ValidateFields(step.return_value, layouts);
}

static_assert(RecipeStep<DeclareFunctionStep>);
static_assert(ExecutableStep<DeclareFunctionStep, ExecutionContext>);

}  // namespace dxp::spirv::step
