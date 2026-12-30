#include <dxp/spirv/step/CheckResourceCountStep.hpp>

#include <expected>
#include <format>
#include <string>

#include <spirv/unified1/spirv.h>

#include "dxp/spirv/step/CheckResourceCountStep_impl.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckResourceCountResults, std::string> Execute(const CheckResourceCountStep& step, ExecutionContext& ctx) {
  dxp::CheckResourceCountResults results;
  for (const Instruction& instruction : ctx.program.Instructions()) {
    if (instruction.opcode != SpvOpVariable) continue;
    // Skip inputs, outputs and other variables that are not descriptors.
    const auto resource = common::DescribeResource(ctx.program, instruction);
    if (!resource) continue;
    switch (resource->resource_class) {
      case dxp::sm6::ResourceClass::UAV:
        ++results.uavs;
        break;
      case dxp::sm6::ResourceClass::CBuffer:
        ++results.cbuffers;
        break;
      case dxp::sm6::ResourceClass::Sampler:
        ++results.samplers;
        break;
      default:
        ++results.textures;
        break;
    }
  }
  results.total = results.textures + results.samplers + results.cbuffers + results.uavs;
  ctx.state[step.name] = true;
  return results;
}

std::expected<void, std::string> Validate(const CheckResourceCountStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  return ValidateCondition<CheckResourceCountStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const CheckResourceCountStep& /*step*/, const dxp::CheckResourceCountResults& results, const ExecutionContext& /*ctx*/) {
  return std::format("counted {} textures, {} samplers, {} cbuffers and {} uavs", results.textures, results.samplers, results.cbuffers, results.uavs);
}

static_assert(RecipeStep<CheckResourceCountStep>);
static_assert(ExecutableStep<CheckResourceCountStep, ExecutionContext>);

}  // namespace dxp::spirv::step
