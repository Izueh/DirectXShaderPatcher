#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step::common {

/// @brief A scalar or a vector as its components, which can come from different
/// instructions. An instruction without a result has none.
struct EmittedValue {
  std::vector<Component> components;
  uint32_t scalar = 0;    ///< The scalar type's id.
  bool constant = false;  ///< The components are ids of constant instructions.
};

/// @brief The outcome of one entry of `emit`. An entry with only an effect (e.g. a
/// store) has instructions but no value, which is not a failure.
struct EmitResult {
  std::optional<EmittedValue> value;
  std::vector<Instruction> instructions;  ///< Those inserted at `before`, in order. Empty when the value exists already.
};

/// @brief What emission needs. Emission only inserts instructions: `apply_rule`
/// chooses the insertion point and rewires the uses of replaced values.
struct EmitContext {
  ExecutionContext& execution;  ///< Its env, resources and functions are used.
  ShaderProgram& program;
  uint32_t before = 0;  ///< The insertion point: new instructions go before this one.
  uint32_t owner = 0;   ///< See ShaderProgram::Insert.
  /// @brief Resolves the name of a captured value or of an earlier emit.
  std::function<std::expected<EmittedValue, std::string>(const std::string& name)> resolve;
  /// @brief Resolves the name of a captured pointer, image or sampler. It also takes
  /// a captured value, for emits that need the memory it is loaded from.
  std::function<std::expected<Component, std::string>(const std::string& name)> resolve_pointer;
};

/// @brief Emits one entry of a rule's `emit`, with its operands, at `ctx.before`.
std::expected<EmitResult, std::string> EmitInstruction(const EmitPattern& pattern, const EmitContext& ctx);

/// @brief Returns the value as one id that can be used at `ctx.before`, inserting
/// what it takes to compose it. A scalar is repeated for `width` components.
uint32_t ComposeValue(const EmittedValue& value, uint32_t width, const EmitContext& ctx);

/// @brief Whether a value or one of its operands has a side effect, or must stay at
/// the matched instruction as if it had one: writes, reads of an output or a storage
/// image, barriers and kills. A rule that emits one does not have to replace
/// anything.
bool EmitHasEffect(const EmitOperand& value, const dxp::ValidationContext& context);
/// @brief Whether a value, without its operands, is loaded from memory that a shader
/// can write, so that its position among the stores matters.
/// @param captures Captures of the match. They take precedence over those of earlier
///        steps.
bool EmitReadsWritable(const EmitOperand& value, const Captures& captures, const ExecutionContext& ctx);
/// @brief Whether an instruction or a function has a result.
bool EmitHasValue(const EmitOperand& value, const dxp::ValidationContext& context);

/// @brief Validates a value with an `opcode`: that the opcode can be emitted, its
/// number of operands, and which image operands and types it is given. The operands
/// themselves are not checked.
std::expected<void, std::string> ValidateEmitOpcode(const EmitOperand& value);

}  // namespace dxp::spirv::step::common
