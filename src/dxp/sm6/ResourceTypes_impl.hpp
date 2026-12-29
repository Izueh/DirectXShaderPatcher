#pragma once

#include <dxp/sm6/ResourceTypes.hpp>
#include <glaze/glaze.hpp>

namespace glz {

template <>
struct meta<dxp::sm6::ResourceClass> {
  using T = dxp::sm6::ResourceClass;
  // enumerate (not keys/value arrays) so the JSON schema lists the names.
  static constexpr auto value = enumerate(
      "SRV", T::SRV,
      "UAV", T::UAV,
      "CBuffer", T::CBuffer,
      "Sampler", T::Sampler,
      "Invalid", T::Invalid);
};

template <>
struct meta<dxp::sm6::ResourceKind> {
  using T = dxp::sm6::ResourceKind;
  // enumerate (not keys/value arrays) so the JSON schema lists the names.
  static constexpr auto value = enumerate(
      "Invalid", T::Invalid,
      "Texture1D", T::Texture1D,
      "Texture2D", T::Texture2D,
      "Texture2DMS", T::Texture2DMS,
      "Texture3D", T::Texture3D,
      "TextureCube", T::TextureCube,
      "Texture1DArray", T::Texture1DArray,
      "Texture2DArray", T::Texture2DArray,
      "Texture2DMSArray", T::Texture2DMSArray,
      "TextureCubeArray", T::TextureCubeArray,
      "TypedBuffer", T::TypedBuffer,
      "RawBuffer", T::RawBuffer,
      "StructuredBuffer", T::StructuredBuffer,
      "CBuffer", T::CBuffer,
      "Sampler", T::Sampler,
      "TBuffer", T::TBuffer,
      "RTAccelerationStructure", T::RTAccelerationStructure,
      "FeedbackTexture2D", T::FeedbackTexture2D,
      "FeedbackTexture2DArray", T::FeedbackTexture2DArray,
      "NumEntries", T::NumEntries);
};

}  // namespace glz
