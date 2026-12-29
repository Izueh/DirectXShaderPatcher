#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief The values that reach a pixel shader output without another calculation in
/// between: only copies, composites, phis, variables and calls.
struct OutputFlow {
  /// @brief A component written to the output by a store.
  struct Sink {
    uint32_t store = 0;
    Component source;  ///< The component of the stored value.
  };

  std::vector<Sink> sinks;
  /// @brief The values on the way to the output, traced within their function. A value
  /// with a Merge selects or forwards other values of this map. The flow begins at the
  /// values without one.
  std::map<Component, std::optional<Merge>> values;
};

/// @brief Collects the values that reach the components of an output.
/// @return The flow, empty when the module is not a pixel shader, or an error when it has
/// too many values.
std::expected<OutputFlow, std::string> FindOutputFlow(const ShaderProgram& program, const FeedsPattern& pattern);

/// @brief Makes the output receive new values. Only the path to it is redirected: every
/// other use of the old values, other components of the output included, keeps them.
/// @param replaced The new components, by the traced component each one replaces.
void RedirectOutput(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced);

}  // namespace dxp::spirv::step::common
