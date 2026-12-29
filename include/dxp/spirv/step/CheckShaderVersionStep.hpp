#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "dxp/Condition.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Checks the SPIR-V version of the module (1.0 to 1.6) and publishes results.
struct CheckShaderVersionStep {
  static constexpr std::string_view kind = "check_shader_version";
  using Results = dxp::CheckShaderVersionResults;
  std::string name;
  uint32_t major_version = 0;
  uint32_t minor_version = 0;
  bool required = true;
  std::optional<ConditionNode> condition;
};

}  // namespace dxp::spirv::step
