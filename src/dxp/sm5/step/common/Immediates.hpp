#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <variant>

#include <dxp/ExportTypes.hpp>

#include "dxp/sm5/step/common/Rule.hpp"

namespace dxp::sm5::step::common {

/// @brief The bits of a recipe variable written into a typed immediates array entry
/// (`immediates_u32: [name]`, `immediates_f32: [name]`...). The array declares the target
/// type, and the variable's value is converted to it by value: an env `cell: 4.0` in an
/// `immediates_f32` array is the float 4.0, an env `shift: 16` in an `immediates_f32` array is
/// 16.0f, and an env `shift: 16` in an `immediates_u32` array is 16. Integer targets take
/// integers, bools and integral doubles in their range; float targets take any number.
struct ImmediateBits {
  uint32_t lo = 0;
  uint32_t hi = 0;
  bool wide = false;  ///< A 64-bit value: hi is meaningful (a 32-bit entry carries no hi, or its operand gets an extra dword)
};

/// @return false when the value can't be represented in the array's type (the caller names
/// the variable and the array in its error).
inline bool ConvertVariableImmediate(const PrimitiveValue& value, IndexImmediateType family, ImmediateBits& out) {
  // The value as a number: integers exactly (a 64-bit integer as such), doubles as they are
  bool is_integer = false;
  bool is_negative = false;
  uint64_t integer_bits = 0;
  double number = 0.0;
  std::visit(
      [&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
          is_integer = true;
          integer_bits = v ? 1U : 0U;
          number = v ? 1.0 : 0.0;
        } else if constexpr (std::is_integral_v<T>) {
          is_integer = true;
          is_negative = std::is_signed_v<T> && v < 0;
          integer_bits = static_cast<uint64_t>(static_cast<std::conditional_t<std::is_signed_v<T>, int64_t, uint64_t>>(v));
          number = static_cast<double>(v);
        } else {
          number = static_cast<double>(v);
          if (std::isfinite(number) && std::trunc(number) == number && number >= static_cast<double>(std::numeric_limits<int64_t>::min())
              && number < 18446744073709551616.0) {
            is_integer = true;
            is_negative = number < 0.0;
            integer_bits = is_negative ? static_cast<uint64_t>(static_cast<int64_t>(number)) : static_cast<uint64_t>(number);
          }
        }
      },
      value);

  switch (family) {
    case IndexImmediateType::F32:
      out.lo = std::bit_cast<uint32_t>(static_cast<float>(number));
      return true;
    case IndexImmediateType::F64: {
      const auto bits = std::bit_cast<uint64_t>(number);
      out.lo = static_cast<uint32_t>(bits);
      out.hi = static_cast<uint32_t>(bits >> 32U);
      out.wide = true;
      return true;
    }
    case IndexImmediateType::U64:
    case IndexImmediateType::I64:
      if (!is_integer || (family == IndexImmediateType::U64 && is_negative)) return false;
      out.lo = static_cast<uint32_t>(integer_bits);
      out.hi = static_cast<uint32_t>(integer_bits >> 32U);
      out.wide = true;
      return true;
    case IndexImmediateType::U32:
    case IndexImmediateType::I32:
    case IndexImmediateType::None:
    default:                       {
      if (!is_integer) return false;
      // In range of the 32-bit type, or of either 32-bit type for an untyped entry
      const auto signed_value = static_cast<int64_t>(integer_bits);
      const bool fits_unsigned = !is_negative && integer_bits <= std::numeric_limits<uint32_t>::max();
      const bool fits_signed = is_negative ? signed_value >= std::numeric_limits<int32_t>::min() : integer_bits <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
      const bool fits = family == IndexImmediateType::U32 ? fits_unsigned : (family == IndexImmediateType::I32 ? fits_signed : (fits_unsigned || fits_signed));
      if (!fits) return false;
      out.lo = static_cast<uint32_t>(integer_bits);
      return true;
    }
  }
}

}  // namespace dxp::sm5::step::common
