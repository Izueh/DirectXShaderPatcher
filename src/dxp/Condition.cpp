#include <dxp/Condition.hpp>
#include "dxp/Condition_impl.hpp"

#include <cmath>
#include <compare>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace dxp {

namespace {

/// @brief A ConditionValue is "absent" only when it holds an empty string.
bool IsEmptyConditionValue(const ConditionValue& value) {
  if (const auto* str = std::get_if<std::string>(&value)) {
    return str->empty();
  }
  return false;
}

/// @brief Checks whether a ConditionValue alternative is a number (bool is not).
template <typename T>
constexpr bool kIsNumber = std::is_arithmetic_v<T> && !std::is_same_v<T, bool>;

/// @brief Compares an integer with a double exactly (a plain cast rounds integers above 2^53).
template <typename Integer>
std::partial_ordering CompareToDouble(Integer integer, double number) {
  const std::partial_ordering order = static_cast<double>(integer) <=> number;
  if (order != 0) return order;
  // The cast rounded the integer up to a power of two that doesn't fit its type
  if (number >= std::ldexp(1.0, std::numeric_limits<Integer>::digits)) return std::partial_ordering::less;
  return integer <=> static_cast<Integer>(number);
}

/// @brief Compares values of the same type, or numbers of mixed types by value
/// (step counts are int64_t, YAML literals take the first type that fits).
template <typename L, typename R>
std::partial_ordering CompareValues(const L& left, const R& right) {
  if constexpr (std::is_same_v<L, R>) {
    return left <=> right;
  } else if constexpr (std::is_floating_point_v<R>) {
    return CompareToDouble(left, right);
  } else if constexpr (std::is_floating_point_v<L>) {
    return 0 <=> CompareToDouble(right, left);
  } else {
    if (std::cmp_less(left, right)) return std::partial_ordering::less;
    return std::cmp_equal(left, right) ? std::partial_ordering::equivalent : std::partial_ordering::greater;
  }
}

}  // namespace

std::optional<ConditionNode> ConditionData::Compile() const {
  std::optional<ConditionNode> node;

  if (!this->is.empty()) {
    node = ConditionNode{TruthyOp{.var_name = this->is}};
  } else if (!IsEmptyConditionValue(this->eq.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->eq.lhs, .operation = Operation::Eq, .rhs = this->eq.rhs}};
  } else if (!IsEmptyConditionValue(this->ne.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->ne.lhs, .operation = Operation::Ne, .rhs = this->ne.rhs}};
  } else if (!IsEmptyConditionValue(this->gt.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->gt.lhs, .operation = Operation::Gt, .rhs = this->gt.rhs}};
  } else if (!IsEmptyConditionValue(this->gte.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->gte.lhs, .operation = Operation::Gte, .rhs = this->gte.rhs}};
  } else if (!IsEmptyConditionValue(this->lt.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->lt.lhs, .operation = Operation::Lt, .rhs = this->lt.rhs}};
  } else if (!IsEmptyConditionValue(this->lte.lhs)) {
    node = ConditionNode{CompareOp{.lhs = this->lte.lhs, .operation = Operation::Lte, .rhs = this->lte.rhs}};
  } else if (!this->and_conditions.empty()) {
    std::vector<ConditionNode> children;
    for (const auto& child : this->and_conditions) {
      auto compiled = child.Compile();
      if (!compiled) return std::nullopt;
      children.push_back(std::move(*compiled));
    }
    node = ConditionNode{AndOp{.conditions = std::move(children)}};
  } else if (!this->or_conditions.empty()) {
    std::vector<ConditionNode> children;
    for (const auto& child : this->or_conditions) {
      auto compiled = child.Compile();
      if (!compiled) return std::nullopt;
      children.push_back(std::move(*compiled));
    }
    node = ConditionNode{OrOp{.conditions = std::move(children)}};
  }

  if (!node) return std::nullopt;
  if (this->not_condition) {
    // `not` is a modifier on the active condition form (schema default: false).
    return ConditionNode{NegateOp{.condition = std::vector<ConditionNode>{std::move(*node)}}};
  }
  return node;
}

bool EvaluateComparison(Operation operation, const ConditionValue& lhs, const ConditionValue& rhs) {
  return std::visit([operation, &rhs](const auto& left_val) -> bool {
    return std::visit([operation, &left_val](const auto& right_val) -> bool {
      using L = std::decay_t<decltype(left_val)>;
      using R = std::decay_t<decltype(right_val)>;

      if constexpr (std::is_same_v<L, R> || (kIsNumber<L> && kIsNumber<R>)) {
        const std::partial_ordering order = CompareValues(left_val, right_val);
        switch (operation) {
          case Operation::Eq:  return order == 0;
          case Operation::Ne:  return order != 0;
          case Operation::Gt:  return order > 0;
          case Operation::Gte: return order >= 0;
          case Operation::Lt:  return order < 0;
          case Operation::Lte: return order <= 0;
        }
      }
      return false;
    },
                      rhs);
  },
                    lhs);
}

}  // namespace dxp
