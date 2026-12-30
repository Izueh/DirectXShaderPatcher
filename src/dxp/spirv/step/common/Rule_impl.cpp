#include "dxp/spirv/step/common/Rule_impl.hpp"

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>
#include <variant>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Emit.hpp"
#include "dxp/spirv/step/common/Match.hpp"

namespace dxp::spirv::step {
namespace {

using Names = std::unordered_set<std::string>;

std::expected<double, std::string> ResolveNumber(const std::string& name, const std::unordered_map<std::string, PrimitiveValue>& variables) {
  const auto found = variables.find(name);
  if (found == variables.end()) return std::unexpected(std::format("the env variable '{}' isn't set", name));
  return std::visit([](const auto& value) { return static_cast<double>(value); }, found->second);
}

std::expected<void, std::string> ValidateConstant(const Constant& constant) {
  const auto* numbers = std::get_if<std::vector<Number>>(&constant);
  if (numbers != nullptr && (numbers->empty() || numbers->size() > 4)) return std::unexpected("a constant has 1 to 4 components");
  return {};
}

/// @brief Registers a capture name. It must be unique across the rule and earlier steps.
std::expected<void, std::string> AddCapture(const std::string& name, const ValidationContext& ctx, Names& captures) {
  if (name.empty()) return {};
  if (ctx.operand_captures.contains(name) || !captures.insert(name).second) {
    return std::unexpected(std::format("'{}' is captured twice (match_capture compares with a captured value)", name));
  }
  return {};
}

/// @brief Validates `extract`, for an InstructionPattern or an OperandPattern.
std::expected<void, std::string> ValidateExtract(const auto& pattern) {
  if (!pattern.extract) return {};
  const InstructionInfo* info = FindInstructionInfo(pattern.opcode);
  if (info == nullptr || !info->Is(InstructionInfo::kPair)) return std::unexpected("only an opcode with two results, like IAddCarry, can have an extract");
  const std::vector<uint32_t>& indices = pattern.extract->indices;
  if (indices.size() != 1 || indices[0] > 1) return std::unexpected("the indices of an extract are [0] for the first result or [1] for the second");
  return {};
}

std::expected<void, std::string> ValidatePattern(const OperandPattern& pattern, const ValidationContext& ctx, Names& captures) {
  if (auto valid = ValidateExtract(pattern); !valid) return valid;
  if (pattern.resource) {
    if (!pattern.opcode.empty() || pattern.constant || !pattern.operands.empty()) return std::unexpected("a pattern with a resource has no opcode, constant or operands");
    if (pattern.resource->offset) {
      if (auto valid = ValidateConstant(*pattern.resource->offset); !valid) return valid;
    }
    if (auto valid = common::ValidateMatchResource(*pattern.resource); !valid) return valid;
  }
  for (const auto& variable : {pattern.input, pattern.output}) {
    if (!variable) continue;
    if (!pattern.opcode.empty() || pattern.constant || pattern.resource || !pattern.operands.empty() || (pattern.input && pattern.output)) {
      return std::unexpected("a pattern with an input or an output has nothing else to match");
    }
    if (auto valid = common::ValidateMatchInterface(*variable); !valid) return valid;
  }
  if (pattern.group_operation && pattern.opcode.empty()) return std::unexpected("only an opcode can have a group_operation");
  if (!pattern.opcode.empty()) {
    if (pattern.constant) return std::unexpected(std::format("a pattern has either a constant or the opcode '{}'", pattern.opcode));
    if (auto valid = common::ValidateMatchOpcode(pattern.opcode, pattern.operands.size(), !pattern.capture.empty(), false, pattern.group_operation.has_value()); !valid) return valid;
  } else if (!pattern.operands.empty()) {
    return std::unexpected("a pattern with operands needs an opcode");
  }
  if (pattern.constant) {
    if (auto valid = ValidateConstant(*pattern.constant); !valid) return valid;
  }
  if (!pattern.match_capture.empty() && !captures.contains(pattern.match_capture) && !ctx.operand_captures.contains(pattern.match_capture)) {
    return std::unexpected(std::format("match_capture '{}' isn't captured before", pattern.match_capture));
  }
  // The matcher visits a pattern before its operands, so they can match_capture it.
  if (auto added = AddCapture(pattern.capture, ctx, captures); !added) return added;
  for (const OperandPattern& operand : pattern.operands) {
    if (auto valid = ValidatePattern(operand, ctx, captures); !valid) return valid;
  }
  return {};
}

/// @brief Counts the sources of a value (e.g. an opcode or a capture). A valid value
/// has exactly one.
int CountKinds(const EmitOperand& value) {
  return static_cast<int>(!value.opcode.empty()) + static_cast<int>(!value.function_name.empty()) + static_cast<int>(!value.capture.empty()) + static_cast<int>(value.constant.has_value()) + static_cast<int>(!value.handle.empty()) + static_cast<int>(value.cbuffer_field.has_value());
}

/// @brief Returns the opcode or the function name, for error messages.
const std::string& NameOf(const EmitOperand& value) { return value.opcode.empty() ? value.function_name : value.opcode; }

/// @brief Validates an emitted value and its operands. `captures` has the names it can
/// refer to, those of earlier emits included.
std::expected<void, std::string> ValidateEmit(const EmitOperand& value, const ValidationContext& ctx, const Names& captures) {
  if (CountKinds(value) != 1) return std::unexpected("an emitted value needs one of opcode, function, capture, constant, handle and cbuffer_field");
  if (!value.opcode.empty()) {
    if (auto valid = common::ValidateEmitOpcode(value); !valid) return valid;
  } else if (!value.function_name.empty()) {
    const auto params = ctx.template_params.find(value.function_name);
    if (params == ctx.template_params.end()) return std::unexpected(std::format("the function '{}' isn't declared before", value.function_name));
    if (params->second.size() != value.operands.size()) return std::unexpected(std::format("'{}' has {} parameters, not {}", value.function_name, params->second.size(), value.operands.size()));
  } else if (!value.operands.empty()) {
    return std::unexpected("an emitted value with operands needs an opcode or a function");
  }
  if (value.result_component_type && value.opcode.empty()) return std::unexpected("only an opcode can have a result_component_type");
  if (value.component_type && !value.constant) return std::unexpected("only a constant can have a component_type");
  if (value.group_operation && value.opcode.empty()) return std::unexpected("only an opcode can have a group_operation");
  if (value.opcode.empty() && std::ranges::any_of(value.operands, [](const EmitOperand& operand) { return operand.image_operand.has_value(); })) return std::unexpected("only an operand of an instruction for textures can have an image_operand");
  if (!value.handle.empty() && !ctx.handles.contains(value.handle)) return std::unexpected(std::format("the resource '{}' isn't added before", value.handle));
  if (value.components.size() > 4 || value.components.find_first_not_of("xyzw") != std::string::npos) return std::unexpected("components are 1 to 4 of xyzw");
  if (!value.components.empty() && value.constant) return std::unexpected("a constant has no components to pick");
  if (!value.components.empty() && !common::EmitHasValue(value, ctx)) return std::unexpected(std::format("'{}' has no result, so it has no components to pick", NameOf(value)));
  if (!value.capture.empty() && !captures.contains(value.capture)) return std::unexpected(std::format("'{}' isn't captured or emitted before", value.capture));
  if (value.constant) {
    if (auto valid = ValidateConstant(*value.constant); !valid) return valid;
  }
  for (const EmitOperand& operand : value.operands) {
    if (auto valid = ValidateEmit(operand, ctx, captures); !valid) return valid;
    if (!common::EmitHasValue(operand, ctx)) return std::unexpected(std::format("'{}' has no result, so it can't be an operand", NameOf(operand)));
  }
  return {};
}

/// @brief Validates that the emit can be placed at the matched instruction. SPIR-V fixes
/// both ends of a block: the label, phis and variables come first, and the terminator
/// comes last, directly after a merge instruction if there is one.
std::expected<void, std::string> ValidatePlace(std::string_view op, RewriteKind rewrite_mode, bool replaces, bool has_effect) {
  const InstructionInfo* info = FindInstructionInfo(op);
  if (info == nullptr) return {};  // A group (e.g. saturate) calculates a value, so any place is valid.
  const bool ends = IsTerminator(info->opcode);
  const bool merges = info->opcode == SpvOpSelectionMerge || info->opcode == SpvOpLoopMerge;
  const bool begins = info->opcode == SpvOpLabel || info->opcode == SpvOpPhi || info->opcode == SpvOpVariable;
  if (rewrite_mode == RewriteKind::Before && begins) return std::unexpected(std::format("nothing can be inserted before '{}': a block begins with its label, phis and variables", op));
  if (rewrite_mode == RewriteKind::After && ends) return std::unexpected(std::format("nothing can be inserted after '{}': it ends its block", op));
  if (rewrite_mode == RewriteKind::After && merges) return std::unexpected(std::format("nothing can be inserted after '{}': its branch has to follow it", op));
  if (rewrite_mode != RewriteKind::Replace || !has_effect || info->operands.contains('r')) return {};
  if (replaces) return std::unexpected(std::format("a rule that replaces a value leaves '{}' in the shader, so its other instructions need rewrite_mode before or after", op));
  if (ends || merges) return std::unexpected(std::format("'{}' can't be replaced: a block has to keep its end", op));
  return {};
}

}  // namespace

bool IsEmpty(const EmitOperand& value) {
  return CountKinds(value) == 0 && value.components.empty() && !value.result_component_type && !value.component_type && !value.group_operation && value.operands.empty();
}

std::expected<std::vector<double>, std::string> ResolveConstantValues(const Constant& constant, const std::unordered_map<std::string, PrimitiveValue>& variables) {
  std::vector<double> values;
  const auto add = [&](const auto& number) -> std::expected<void, std::string> {
    if constexpr (std::is_same_v<std::decay_t<decltype(number)>, std::string>) {
      const auto value = ResolveNumber(number, variables);
      if (!value) return std::unexpected(value.error());
      values.push_back(*value);
    } else {
      values.push_back(number);
    }
    return {};
  };
  if (const auto* numbers = std::get_if<std::vector<Number>>(&constant)) {
    for (const Number& number : *numbers) {
      if (auto added = std::visit(add, number); !added) return std::unexpected(added.error());
    }
    return values;
  }
  if (const auto* name = std::get_if<std::string>(&constant)) {
    if (auto added = add(*name); !added) return std::unexpected(added.error());
  } else {
    values.push_back(std::get<double>(constant));
  }
  return values;
}

std::expected<void, std::string> ValidateRule(const Rule& rule, RewriteKind rewrite_mode, ValidationContext& ctx) {
  Names captures;
  const InstructionPattern& match = rule.match;
  if (match.opcode.empty()) return std::unexpected("match needs an opcode");
  if (auto valid = common::ValidateMatchOpcode(match.opcode, match.operands.size(), !match.capture.empty(), true, match.group_operation.has_value()); !valid) return valid;
  if (auto valid = ValidateExtract(match); !valid) return valid;
  if (auto added = AddCapture(match.capture, ctx, captures); !added) return added;
  for (const OperandPattern& operand : match.operands) {
    if (auto valid = ValidatePattern(operand, ctx, captures); !valid) return valid;
  }
  if (match.feeds && (match.feeds->components.empty() || match.feeds->components.find_first_not_of("xyzw") != std::string::npos)) {
    return std::unexpected("feeds: components are some of xyzw");
  }
  if (const InstructionInfo* info = FindInstructionInfo(match.opcode); match.feeds && info != nullptr && !info->operands.contains('r')) {
    return std::unexpected(std::format("'{}' has no value that feeds an output", match.opcode));
  }

  // Everything an emit can refer to: captures of this rule and of earlier steps, and
  // the names of the emits before it.
  Names known = captures;
  known.insert(ctx.operand_captures.begin(), ctx.operand_captures.end());
  bool replaces = false;
  bool has_effect = false;
  for (const EmitPattern& emit : rule.emit) {
    if (auto valid = ValidateEmit(emit, ctx, known); !valid) return valid;
    has_effect |= common::EmitHasEffect(emit, ctx);
    if (!common::EmitHasValue(emit, ctx) && (!emit.name.empty() || !emit.replace_captured.empty())) {
      return std::unexpected(std::format("'{}' has no result, so it can't have a name or replace a value", NameOf(emit)));
    }
    if (!emit.replace_captured.empty()) {
      replaces = true;
      if (!captures.contains(emit.replace_captured)) return std::unexpected(std::format("replace_captured '{}' isn't captured by this rule", emit.replace_captured));
      if (match.feeds && emit.replace_captured != match.capture) return std::unexpected("with feeds only the capture of the matched instruction can be replaced");
    }
    if (!emit.name.empty() && !known.insert(emit.name).second) return std::unexpected(std::format("the name '{}' of an emit is taken", emit.name));
  }
  if (rewrite_mode != RewriteKind::None && !rule.emit.empty()) {
    if (!replaces && !has_effect) return std::unexpected("emit replaces nothing: one needs replace_captured");
    if (auto valid = ValidatePlace(match.opcode, rewrite_mode, replaces, has_effect); !valid) return valid;
  }
  ctx.operand_captures.insert(captures.begin(), captures.end());
  return {};
}

std::expected<void, std::string> ValidateFunction(const DeclareFunctionStep& step, ValidationContext& ctx) {
  Names known;
  for (const std::string& param : step.params) {
    if (param.empty() || !known.insert(param).second) return std::unexpected(std::format("the parameter '{}' has no name or a taken one", param));
  }
  bool has_effect = false;
  for (const EmitPattern& emit : step.emits) {
    if (auto valid = ValidateEmit(emit, ctx, known); !valid) return valid;
    if (!emit.replace_captured.empty()) return std::unexpected("a function can't replace anything");
    has_effect |= common::EmitHasEffect(emit, ctx);
    if (!common::EmitHasValue(emit, ctx)) {
      if (!emit.name.empty()) return std::unexpected(std::format("'{}' has no result, so it can't have a name or replace a value", NameOf(emit)));
      continue;
    }
    if (emit.name.empty() || !known.insert(emit.name).second) return std::unexpected(std::format("the emit '{}' has no name or a taken one", emit.name));
  }
  if (has_effect && IsEmpty(step.return_value)) {
    ctx.void_functions.insert(step.name);
  } else {
    if (auto valid = ValidateEmit(step.return_value, ctx, known); !valid) return std::unexpected("return: " + valid.error());
    if (step.return_value.image_operand) return std::unexpected("return: only an operand can have an image_operand");
    if (!common::EmitHasValue(step.return_value, ctx)) return std::unexpected(std::format("return: '{}' has no result", NameOf(step.return_value)));
    has_effect |= common::EmitHasEffect(step.return_value, ctx);
  }
  if (has_effect) ctx.output_writing_functions.insert(step.name);
  ctx.template_params[step.name] = step.params;
  return {};
}

std::expected<void, std::string> ValidateFields(const EmitOperand& value, const dxp::detail::CBufferLayouts& layouts) {
  if (value.cbuffer_field) {
    const auto& [handle, field] = *value.cbuffer_field;
    if (handle.empty() || field.empty()) return std::unexpected("cbuffer_field needs a handle and a field");
    const auto layout = layouts.find(handle);
    if (layout == layouts.end()) return std::unexpected(std::format("'{}' isn't a cbuffer that is added before", handle));
    if (layout->second.FindField(field) == nullptr) return std::unexpected(std::format("'{}' has no field '{}'", handle, field));
  }
  for (const EmitOperand& operand : value.operands) {
    if (auto valid = ValidateFields(operand, layouts); !valid) return valid;
  }
  return {};
}

}  // namespace dxp::spirv::step
