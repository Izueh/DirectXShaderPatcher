#pragma once

#include <dxp/ExportTypes.hpp>
#include <glaze/glaze.hpp>

namespace glz {

template <>
struct meta<dxp::InterpolationMode> {
  using T = dxp::InterpolationMode;
  // enumerate (not keys/value arrays) so the JSON schema lists the names.
  static constexpr auto value = enumerate(
      "undefined", T::Undefined,
      "constant", T::Constant,
      "linear", T::Linear,
      "linear_centroid", T::LinearCentroid,
      "linear_noperspective", T::LinearNoperspective,
      "linear_noperspective_centroid", T::LinearNoperspectiveCentroid,
      "linear_sample", T::LinearSample,
      "linear_noperspective_sample", T::LinearNoperspectiveSample,
      "invalid", T::Invalid);
};

}  // namespace glz
