#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/sm5/Model.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::sm5::step {

/// @brief Runtime step type for grouped resource declarations.
/// All declaration types used by this step are nested here so the step namespace
/// contains only the step structs themselves.
struct AddResourceStep {
  static constexpr std::string_view kind = "add_resource";
  using Results = dxp::AddResourceResults;
  using SamplerMode = dxp::sm5::model::SamplerMode;
  using CbufferAccessPattern = dxp::sm5::model::CbufferAccessPattern;

  /// @brief Identifies the UAV kind requested by a recipe declaration.
  enum class UavKind : std::uint8_t {
    Typed,
    Raw,
    Structured,
  };

  /// @brief Declares a texture binding to add or reference in a recipe.
  struct TextureDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    model::ResourceDimension dimension = model::ResourceDimension::Texture3D;
    std::string handle;
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  /// @brief Fixed-size temp array declaration (count-based consecutive r# run).
  struct TempArrayDecl {
    std::string name;
    uint32_t count = 1;
  };

  /// @brief Declares one or more temporary register handles consumed by add_temp steps.
  /// Plain string → single temp; TempArrayDecl → fixed-size consecutive r# run.
  using TempHandle = std::variant<std::string, TempArrayDecl>;
  struct TempDecl {
    std::vector<TempHandle> handles;
  };

  /// @brief Input signature binding declaration.
  struct InputDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    model::InterpolationMode interpolation_mode = model::InterpolationMode::Linear;
    std::string handle;
    std::string semantic_name;                       ///< Signature semantic (with `update_metadata`), e.g. TEXCOORD or SV_PrimitiveID.
    uint32_t semantic_index = 0;                     ///< Signature semantic index.
    std::optional<dxp::ComponentType> comp_type;     ///< F32, U32 or I32; system values imply theirs.
    std::optional<uint32_t> vector_size;             ///< Components 1..4; system values imply theirs.
  };

  /// @brief Output signature binding declaration.
  struct OutputDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::string handle;
    std::string semantic_name;                       ///< Signature semantic (with `update_metadata`), e.g. TEXCOORD, SV_Position or SV_Target.
    uint32_t semantic_index = 0;                     ///< Signature semantic index.
    std::optional<dxp::ComponentType> comp_type;     ///< F32, U32 or I32; system values imply theirs.
    std::optional<uint32_t> vector_size;             ///< Components 1..4; system values imply theirs.
  };

  /// @brief Constant buffer binding declaration.
  struct CBufferDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    uint32_t elements = 1;
    CbufferAccessPattern access_pattern = CbufferAccessPattern::ImmediateIndexed;
    std::string handle;
    std::optional<dxp::CBufferLayout> layout;  ///< Field layout when declared with `fields`; `elements` is derived from it.
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  /// @brief Sampler binding declaration.
  struct SamplerDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    SamplerMode mode = SamplerMode::Default;
    std::string handle;
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  /// @brief Raw resource binding declaration.
  struct RawResourceDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    std::string handle;
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  /// @brief Structured resource binding declaration.
  struct StructuredResourceDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    uint32_t structure_stride;               ///< Required: byte stride of structured buffer elements
    std::string handle;
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  /// @brief UAV binding declaration.
  struct UavDecl {
    std::optional<uint32_t> register_index;  ///< Binding register index. Empty for next available, or a number for explicit.
    std::optional<bool> reverse_bind;        ///< Auto-bind reverse order: take the HIGHEST free slot (scan down from the max) instead of the lowest.
    std::optional<uint32_t> space;  ///< Register space. Non-zero needs SM5.1 output, which the recipe upgrades to by itself (see `upgrade_to_sm51`).
    std::string space_variable;     ///< Name of an env variable holding the space, instead of `space`.
    UavKind kind = UavKind::Typed;
    model::ResourceDimension dimension = model::ResourceDimension::Texture3D;
    uint32_t structure_stride = 0;  ///< 0 = skip stride token, DXBC loader uses its default
    bool globally_coherent = false;
    bool has_order_preserving_counter = false;
    std::string handle;
    std::optional<dxp::MetaValue> meta;     ///< Opaque `meta:` subtree, reported verbatim.
  };

  std::string name;
  bool required = true;
  /// Also describe added inputs and outputs in the shader's signature chunks (ISGN/OSGN and their variants), so a
  /// pipeline links them. Each input and output then needs a `semantic_name`.
  bool update_metadata = false;
  std::optional<ConditionNode> condition;

  std::vector<TextureDecl> textures;
  std::vector<RawResourceDecl> raw_resources;
  std::vector<StructuredResourceDecl> structured_resources;
  std::vector<CBufferDecl> cbuffers;
  std::vector<SamplerDecl> samplers;
  std::vector<UavDecl> uavs;
  std::vector<InputDecl> inputs;
  std::vector<OutputDecl> outputs;
  std::vector<TempHandle> temps;
};

}  // namespace dxp::sm5::step
