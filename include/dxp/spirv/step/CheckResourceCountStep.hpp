#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "dxp/Condition.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Counts the descriptors that the module declares, by resource class. A
/// descriptor array counts once and a combined image sampler counts as a texture.
/// Read-only buffers also count as textures, as SRVs do in D3D.
struct CheckResourceCountStep {
  static constexpr std::string_view kind = "check_resource_count";
  using Results = dxp::CheckResourceCountResults;
  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;
};

}  // namespace dxp::spirv::step
