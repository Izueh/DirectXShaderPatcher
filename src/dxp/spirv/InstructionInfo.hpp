#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace dxp::spirv {

/// @brief Offset that turns the number of a GLSL.std.450 function into an opcode, so
/// that OpExtInst calls are named and matched like core instructions.
inline constexpr uint32_t kGlsl = 0x10000;

/// @brief Operand layout and properties of one instruction, for ShaderProgram and for
/// matching and emitting.
struct InstructionInfo {
  enum Traits : std::uint8_t {
    kPure = 1,          ///< No effect besides its result, so it can be removed when that is unused.
    kEach = 2 | kPure,  ///< Component-wise: result component i depends on component i of the operands, or on scalar operands.
    kSwaps = 4,         ///< Commutative in the first two operands.
    kPair = 8 | kPure,  ///< The result is a structure of two results, each as wide as the operands (e.g. OpIAddCarry).
  };

  uint32_t opcode = 0;
  std::string_view name;  ///< The specification's name without "Op", or "GLSL.<Function>".
  /// @brief One letter per operand word: `t` result type, `r` result id, `i` id, `l`
  /// literal. A following `?` marks it as optional, `*` as repeated any number of
  /// times. A list that mixes literals and ids (e.g. of OpSwitch) is all `l`.
  std::string_view operands;
  std::uint8_t traits = 0;

  [[nodiscard]] bool Is(Traits wanted) const { return (traits & wanted) == wanted; }

  /// @brief Whether this is a group operation (OpGroupNonUniform*). Its result depends on
  /// which invocations are active, so it cannot be moved to another block. Its first
  /// operand is the scope.
  [[nodiscard]] bool IsOfGroup() const { return name.starts_with("GroupNonUniform"); }
  /// @brief Whether a GroupOperation literal (e.g. Reduce) follows the scope.
  [[nodiscard]] bool HasGroupOperation() const { return IsOfGroup() && operands.starts_with("tril"); }
  /// @brief Index of the first operand that a recipe can name. The scope is skipped because
  /// Vulkan only allows Subgroup, and the GroupOperation has a recipe field of its own.
  [[nodiscard]] uint32_t FirstOperand() const { return uint32_t{IsOfGroup()} + uint32_t{HasGroupOperation()}; }
};

/// @brief All known instructions, sorted by opcode: those of Vulkan 1.4 graphics and
/// compute shaders, without vendor extensions. Unknown instructions in a module are
/// passed through unchanged.
std::span<const InstructionInfo> GetInstructionInfos();
/// @brief Looks up an instruction by opcode or name. Returns nullptr when it is unknown.
const InstructionInfo* FindInstructionInfo(uint32_t opcode);
const InstructionInfo* FindInstructionInfo(std::string_view name);

}  // namespace dxp::spirv
