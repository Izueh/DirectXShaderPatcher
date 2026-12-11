#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/sm6/ResourceTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::sm6::step {

/// @brief Runtime step type for grouped resource declarations.
/// Signature declaration types are nested here so the step namespace contains
/// only the step structs themselves.
struct AddResourceStep {
  static constexpr std::string_view kind = "add_resource";
  using Results = dxp::AddResourceResults;

  /// @brief One input signature element. Its handle names the element ID LoadInput takes: use it in a
  /// `constant_int_values` entry. System values take their own type, width and interpolation.
  struct InputSignatureDecl {
    std::string handle;
    std::string semantic_name;                       ///< `TEXCOORD`, `SV_PrimitiveID`, ...
    std::optional<uint32_t> semantic_index;          ///< Default 0, or the number the name ends with.
    std::optional<dxp::ComponentType> comp_type;     ///< F32 (default), U32 or I32.
    std::optional<uint32_t> vector_size;             ///< 1..4 components (default 4).
    std::optional<uint32_t> register_index;          ///< Signature row (default: the first free one).
    std::optional<InterpolationMode> interp_mode;    ///< Pixel shaders; default linear, constant for integers.
  };

  /// @brief One output signature element. Its handle names the element ID StoreOutput takes.
  struct OutputSignatureDecl {
    std::string handle;
    std::string semantic_name;
    std::optional<uint32_t> semantic_index;
    std::optional<dxp::ComponentType> comp_type;
    std::optional<uint32_t> vector_size;
    std::optional<uint32_t> register_index;
  };

  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;

  std::vector<TextureResourceDesc> textures;
  std::vector<TextureResourceDesc> uavs;
  std::vector<CBufferDesc> cbuffers;
  std::vector<SamplerDesc> samplers;
  std::vector<InputSignatureDecl> inputs;
  std::vector<OutputSignatureDecl> outputs;

  AddResourceStep() = default;
};

}  // namespace dxp::sm6::step
