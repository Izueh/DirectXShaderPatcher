#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"

namespace dxp::spirv::step {

/// @brief Controls which match is rewritten when a rule matches more than once. Matches
/// are in module order.
enum class MatchKind : std::uint8_t {
  First,
  Last,
  MatchAll,
};

/// @brief Selects how a rewrite is applied. Mirrors sm6 except for `replace_range`: a
/// pattern matches a tree of values, not a range of instructions.
enum class RewriteKind : std::uint8_t {
  None,     ///< Only match and capture.
  Replace,  ///< Replace captured values. The emit goes where all of its captures are available. An emit that depends on its
            ///< place (e.g. a store) goes after the matched instruction, or replaces it when the instruction has no result.
  Before,   ///< Insert the emit right before the matched instruction.
  After,    ///< Insert the emit right after the matched instruction.
};

/// @brief Which active invocations of the subgroup an instruction like
/// GroupNonUniformIAdd combines. Mirrors SpvGroupOperation.
enum class GroupOperation : std::uint8_t {
  Reduce,         ///< All active invocations.
  InclusiveScan,  ///< The active invocations up to and including this one.
  ExclusiveScan,  ///< The active invocations before this one.
};

/// @brief Meaning of an optional operand of an image instruction. These follow the
/// required operands. Mirrors the bits of SpvImageOperandsMask.
enum class ImageOperand : std::uint8_t {
  Bias = 0x1,         ///< Added to the implicit level of detail.
  Lod = 0x2,          ///< Explicit level of detail.
  Grad = 0x4,         ///< Two operands: the derivatives of the coordinate in x, then in y.
  ConstOffset = 0x8,  ///< Constant offset in texels.
  Offset = 0x10,      ///< Non-constant offset in texels, for gathers only.
  Sample = 0x40,      ///< Sample index, for multisampled images.
  MinLod = 0x80,      ///< Minimum level of detail.
};

/// @brief A numeric literal or an env name.
using Number = std::variant<std::string, double>;
/// @brief Numeric literals or env names; a single one broadcasts to all components.
using Constant = std::variant<std::string, double, std::vector<Number>>;

/// @brief Matches a value read from a descriptor, or a pointer to one.
///
/// An omitted `set` or `binding` defaults to 0, unless the pattern has a class, kind,
/// element type, stride or name: then it matches any.
struct ResourcePattern {
  std::optional<uint32_t> set;
  std::optional<uint32_t> binding;
  /// @brief Byte offset of a buffer value: one for all components, or one per component.
  std::optional<Constant> offset;
  std::optional<dxp::sm6::ResourceClass> resource_class;  ///< A combined image sampler matches both SRV and Sampler.
  std::optional<dxp::sm6::ResourceKind> resource_kind;    ///< A combined image sampler matches its texture's kind and Sampler. An array of uints matches RawBuffer and StructuredBuffer.
  std::optional<dxp::ComponentType> element_type;         ///< Component type of an image.
  std::optional<uint32_t> stride;                         ///< Element size of a structured buffer in bytes.
  std::optional<std::string> resource_name;               ///< OpName of the variable, or of a buffer's structure type.
  std::optional<std::string> resource_name_like;          ///< POSIX extended regular expression, as in SM6. Matches anywhere in the name.
};

/// @brief Matches a value of a shader input or output, or a pointer to one. Without any
/// field it matches every input (or output).
struct InterfacePattern {
  std::optional<uint32_t> location;
  std::string built_in;                               ///< The SPIR-V built-in name (e.g. FragCoord), also of a member of gl_PerVertex.
  std::string components;                             ///< 1 to 4 of xyzw: one for all components, or one per component. A pointer must cover all of them.
  std::optional<dxp::InterpolationMode> interp_mode;  ///< Pixel shader inputs only.
};

/// @brief Selects one result of a two-result instruction (e.g. IAddCarry or
/// GLSL.FrexpStruct). Without it, either result matches.
struct ExtractValuePattern {
  std::vector<uint32_t> indices;  ///< [0] for the first result or [1] for the second.
};

/// @brief Matches one value. An empty pattern matches anything.
///
/// A value is traced to the instruction that calculates it: through copies, composite
/// construction and extraction, shuffles, variables and function calls. A pattern
/// therefore does not depend on the vector width or on how components are passed on.
struct OperandPattern {
  /// @brief A SPIR-V opcode without "Op" (e.g. "FMul"), a GLSL.std.450 function (e.g.
  /// "GLSL.Exp2"), "constant" for any constant, or a name for the forms that compilers
  /// use for one operation: "saturate" (value) and "mad" (a, b, c). The names "ftoi",
  /// "ftou", "udiv" and "umod" only match the plain instruction, without the guards
  /// that compilers add for D3D's rules.
  std::string opcode;
  /// @brief The opcode's group operation. Unset: any.
  std::optional<GroupOperation> group_operation;
  std::optional<ExtractValuePattern> extract;
  std::string capture;        ///< Name for the value, also visible to later steps.
  std::string match_capture;  ///< The value must be the one captured under this name.
  std::optional<Constant> constant;
  std::optional<ResourcePattern> resource;  ///< An image, a sampler, or a value of a buffer.
  std::optional<InterfacePattern> input;
  std::optional<InterfacePattern> output;  ///< Usually for the pointer operand of a Store.
  std::vector<OperandPattern> operands;    ///< The instruction's leading operands. Later ones can be omitted. Commutative operands match in either order.
};

/// @brief Restricts a match to values that reach a pixel shader output without another
/// calculation in between.
struct FeedsPattern {
  uint32_t output = 0;              ///< Location of the output.
  std::string components = "xyzw";  ///< Components of the output to consider. A rewrite only changes what these receive. Other uses keep the old value.
};

/// @brief The instruction that a rule matches.
struct InstructionPattern {
  std::string opcode;  ///< As in OperandPattern, except for "constant".
  std::optional<GroupOperation> group_operation;
  std::optional<ExtractValuePattern> extract;
  std::string capture;
  std::vector<OperandPattern> operands;
  std::optional<FeedsPattern> feeds;
  std::optional<bool> entry_point;  ///< True: only match in the entry point function. False: only in functions that it calls.
};

/// @brief Reads one field of a recipe-declared constant buffer by name.
struct EmitCBufferField {
  std::string handle;  ///< add_resource cbuffer handle.
  std::string field;   ///< Field name from the cbuffer's `fields`.
};

/// @brief Describes one emitted value. Exactly one of `opcode`, `function`, `capture`,
/// `constant`, `handle` and `cbuffer_field` must be set.
struct EmitOperand {
  std::string opcode;         ///< As in OperandPattern, limited to opcodes that calculate a value or access a resource.
  std::string function_name;  ///< `function` in YAML: a function declared by an earlier declare_function step.
  std::string capture;        ///< A captured value, the name of an earlier emit, or a parameter inside of a declare_function.
  std::optional<Constant> constant;
  /// @brief Required for opcodes that take a group operation, invalid for others.
  std::optional<GroupOperation> group_operation;
  /// @brief Only valid on an operand of an image instruction.
  std::optional<ImageOperand> image_operand;
  std::string handle;  ///< add_resource handle: an input as a value, or any resource as an operand of an instruction that accesses it.
  std::optional<EmitCBufferField> cbuffer_field;
  std::string components;                                   ///< Components to select, 1 to 4 of xyzw in any order. For a buffer they count from the offset.
  std::optional<dxp::ComponentType> result_component_type;  ///< Required for conversion opcodes, invalid for others.
  std::optional<dxp::ComponentType> component_type;         ///< Type of a constant. An operand can take it from the other operands.
  std::vector<EmitOperand> operands;                        ///< All operands of the instruction. A scalar broadcasts to the width of the vectors.
};

/// @brief One entry of `emit`: a value that can be named and can replace a captured one.
struct EmitPattern : EmitOperand {
  std::string name;              ///< Later emits of the rule refer to the value by this name.
  std::string replace_captured;  ///< Captured value whose uses are replaced with this one.
};

/// @brief Describes one SPIR-V rewrite rule. Without `emit` it only matches and captures.
struct Rule {
  std::string name;  ///< Optional. Publishes whether the rule matched to later conditions, like the step's name.
  InstructionPattern match;
  std::vector<EmitPattern> emit;
};

}  // namespace dxp::spirv::step
