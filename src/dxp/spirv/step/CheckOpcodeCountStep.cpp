#include <dxp/spirv/step/CheckOpcodeCountStep.hpp>

#include <expected>
#include <format>
#include <string>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/CheckOpcodeCountStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckOpcodeCountResults, std::string> Execute(const CheckOpcodeCountStep& step, ExecutionContext& ctx) {
  dxp::CheckOpcodeCountResults results;
  for (const std::string& name : step.opcodes) results.opcode_counts[name] = 0;
  for (const Instruction& instruction : ctx.program.Instructions()) {
    const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
    if (info == nullptr) continue;
    if (const auto count = results.opcode_counts.find(std::string(info->name)); count != results.opcode_counts.end()) ++count->second;
  }
  ctx.state[step.name] = true;
  return results;
}

std::expected<void, std::string> Validate(const CheckOpcodeCountStep& step, ValidationContext& ctx) {
  if (step.opcodes.empty()) return std::unexpected("opcodes must not be empty");
  for (const std::string& name : step.opcodes) {
    if (FindInstructionInfo(name) == nullptr) return std::unexpected("unknown opcode '" + name + "'");
  }
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  return ValidateCondition<CheckOpcodeCountStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const CheckOpcodeCountStep& /*step*/, const dxp::CheckOpcodeCountResults& results, const ExecutionContext& /*ctx*/) {
  const size_t count = results.opcode_counts.size();
  return std::format("counted {} opcode{}", count, count == 1 ? "" : "s");
}

static_assert(RecipeStep<CheckOpcodeCountStep>);
static_assert(ExecutableStep<CheckOpcodeCountStep, ExecutionContext>);

}  // namespace dxp::spirv::step
