#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/step/common/OutputFlow.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief Captured values by name, one Component per scalar or vector component.
using Captures = std::map<std::string, std::vector<Component>>;

/// @brief One match of a rule's instruction.
struct MatchResult {
  uint32_t root = 0;  ///< Index of the matched instruction.
  /// @brief Call path, see Component::calls. Empty in an entry point, and when the match
  /// holds in any call.
  std::vector<uint32_t> calls;
  std::vector<uint32_t> lanes;  ///< Matched components of the result. With `feeds` only those that reach the output.
  Captures captures;
  /// @brief By capture name, the opcode of the instruction that consumes the value. For
  /// an image that is combined with a sampler (OpSampledImage) this is the instruction
  /// that samples it. 0 for the result of the matched instruction, and for a vector
  /// operand that is matched as a whole.
  std::map<std::string, uint32_t> readers;
};

/// @brief Inputs of matching. Only `aliases` is written: matching does not change the
/// module, and publishing the captures is up to the caller.
struct MatchContext {
  const ShaderProgram& program;
  const std::unordered_map<std::string, PrimitiveValue>& variables;
  const CaptureStore& captures;        ///< Captures of earlier steps, for `match_capture`.
  Aliases& aliases;                    ///< Receives the aliases found while tracing.
  const OutputFlow* output = nullptr;  ///< Set for a pattern with `feeds`.
};

/// @brief Collects all matches in module order. Matches of one instruction in several
/// calls are adjacent.
/// @return The matches, or an error for an unresolved env variable or a pattern that
/// exceeds the search limit.
std::expected<std::vector<MatchResult>, std::string> CollectMatches(const InstructionPattern& pattern, const MatchContext& ctx);

/// @brief A descriptor in terms of D3D's resource model.
struct ResourceInfo {
  dxp::sm6::ResourceClass resource_class = dxp::sm6::ResourceClass::SRV;
  /// @brief A buffer declared as an array of uint is reported as a RawBuffer. It may have
  /// been a StructuredBuffer<uint> in HLSL, or any structured buffer with DXVK 2, which
  /// declares them all this way. Invalid for an input attachment, which D3D does not have.
  dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Invalid;
  bool combined = false;                                          ///< A combined image sampler.
  dxp::ComponentType element_type = dxp::ComponentType::Invalid;  ///< Sampled type of an image.
  uint32_t format = 0;                                            ///< SpvImageFormat of an image, 0 (Unknown) when it is not declared.
  std::optional<uint32_t> stride;                                 ///< Array stride of a buffer that consists of a single array.
  uint32_t type = 0;                                              ///< Type id behind the variable's pointer and descriptor arrays.
};

/// @brief Classifies a descriptor variable by its declaration.
/// @return nullopt when the variable is not a descriptor of a known type.
std::optional<ResourceInfo> DescribeResource(const ShaderProgram& program, const Instruction& variable);

/// @brief The part of an input or output variable that a value is loaded from or a
/// pointer points to.
struct InterfacePart {
  uint32_t variable = 0;
  bool output = false;
  bool loaded = false;        ///< False when the component is a pointer.
  std::string_view built_in;  ///< Name as in the SPIR-V specification, empty when not a built-in.
  /// @brief First location. Unset for a built-in, for a second blend source, and when it
  /// depends on a dynamic index.
  std::optional<uint32_t> location;
  uint32_t locations = 1;
  std::optional<uint32_t> component;  ///< First component within the location, unset behind a dynamic index.
  uint32_t components = 1;
  /// @brief Interpolation mode as D3D declares it. Unset for outputs and for built-ins
  /// without one, meaningful only in a pixel shader.
  std::optional<dxp::InterpolationMode> interpolation;
};

/// @brief Resolves a traced component to the input or output it belongs to.
/// @return nullopt when it is neither.
std::optional<InterfacePart> FindInterface(const ShaderProgram& program, const Component& component);

/// @brief Validates the fields of a `resource` pattern.
std::expected<void, std::string> ValidateMatchResource(const ResourcePattern& pattern);

/// @brief Validates the fields of an `input` or `output` pattern.
std::expected<void, std::string> ValidateMatchInterface(const InterfacePattern& pattern);

/// @brief Validates the `opcode` of a pattern and its operand count.
/// @param captured Whether the pattern has a `capture`, which needs a result.
/// @param root Whether this is the instruction of the rule, not an operand of it.
/// @param grouped Whether the pattern has a `group_operation`.
std::expected<void, std::string> ValidateMatchOpcode(std::string_view op, size_t operands, bool captured, bool root, bool grouped);

}  // namespace dxp::spirv::step::common
