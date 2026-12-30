#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Step that declares descriptors, inputs and outputs. Later rules refer to them
/// by handle in their emits.
struct AddResourceStep {
  static constexpr std::string_view kind = "add_resource";
  using Results = dxp::AddResourceResults;

  /// @brief A descriptor set or binding: a literal, or an env name.
  using Index = std::variant<std::string, uint32_t>;

  /// @brief Handle and location of a descriptor. The handle also becomes its OpName.
  struct Descriptor {
    std::string handle;
    Index set = 0U;
    std::optional<Index> binding;        ///< Unset: the lowest free binding of the set.
    bool reverse_bind = false;           ///< Choose the highest free binding below `binding_limit` instead. Not allowed with `binding`.
    std::optional<Index> binding_limit;  ///< Exclusive, requires `reverse_bind`. Default 128, as in SM5, where t127 is the last texture register.
    std::optional<MetaValue> meta;
  };

  /// @brief A sampled image (separate from its sampler, as in HLSL) or a read-only buffer.
  struct TextureDecl : Descriptor {
    dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Texture2D;  ///< A texture or buffer kind. Cubes are not valid for a UAV.
    dxp::ComponentType element_type = dxp::ComponentType::F32;        ///< F32, U32 or I32.
    uint32_t stride = 0;                                              ///< Element size of a StructuredBuffer in bytes.
  };

  /// @brief A storage image or a writable storage buffer.
  struct UavDecl : TextureDecl {
    std::string format;  ///< Storage images only: the SPIR-V image format name (e.g. Rgba16f) or Unknown.
    bool globally_coherent = false;
  };

  using SamplerDecl = Descriptor;

  /// @brief A uniform buffer with the given field layout.
  struct CBufferDecl : Descriptor {
    dxp::CBufferLayout layout;
  };

  /// @brief One input: either a `built_in` or a `location`. If the shader already declares
  /// it, the handle refers to that declaration. A built-in has its own type, width and
  /// interpolation, which cannot be given.
  struct InputDecl {
    std::string handle;
    std::string built_in;  ///< The SPIR-V built-in name (e.g. FragCoord).
    std::optional<uint32_t> location;
    std::optional<uint32_t> component;             ///< First component within the location (default 0).
    std::optional<dxp::ComponentType> comp_type;   ///< F32, U32 or I32. Default: as the shader declares it, else F32.
    std::optional<uint32_t> vector_size;           ///< 1..4 components. Default: as the shader declares it, else the rest of the location.
    std::optional<InterpolationMode> interp_mode;  ///< Pixel shaders. Default: as the shader declares it, else linear, constant for integers.
  };

  /// @brief One output, with the same fields as InputDecl except for the interpolation.
  struct OutputDecl {
    std::string handle;
    std::string built_in;
    std::optional<uint32_t> location;
    std::optional<uint32_t> component;
    std::optional<dxp::ComponentType> comp_type;
    std::optional<uint32_t> vector_size;
  };

  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;

  std::vector<TextureDecl> textures;
  std::vector<UavDecl> uavs;
  std::vector<CBufferDecl> cbuffers;
  std::vector<SamplerDecl> samplers;
  std::vector<InputDecl> inputs;
  std::vector<OutputDecl> outputs;
};

}  // namespace dxp::spirv::step
