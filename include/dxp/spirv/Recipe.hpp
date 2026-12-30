#pragma once

#include <atomic>
#include <concepts>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <variant>
#include <vector>

#include <expected>
#include "dxp/Condition.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/PatchOptions.hpp"
#include "dxp/RecipeReport.hpp"
#include "dxp/spirv/step/AddResourceStep.hpp"
#include "dxp/spirv/step/ApplyRuleStep.hpp"
#include "dxp/spirv/step/CheckOpcodeCountStep.hpp"
#include "dxp/spirv/step/CheckResourceCountStep.hpp"
#include "dxp/spirv/step/CheckShaderVersionStep.hpp"
#include "dxp/spirv/step/DeclareFunctionStep.hpp"

namespace dxp::spirv {

struct Recipe {
  using StepVariant = std::variant<
      step::AddResourceStep, step::ApplyRuleStep, step::CheckOpcodeCountStep, step::CheckResourceCountStep, step::CheckShaderVersionStep, step::DeclareFunctionStep>;

 public:
  Recipe() = default;

  /// @brief Create a recipe with an application-defined revision for cache invalidation.
  explicit Recipe(uint32_t version) : version_(version) {}

  /// @brief Copy constructor — copies version, steps, env and meta; the validation flag follows the source.
  Recipe(const Recipe& other)
      : version_(other.version_),
        steps_(other.steps_),
        env_(other.env_),
        meta_(other.meta_),
        validated_(other.validated_.load(std::memory_order_relaxed)) {}

  /// @brief Copy assignment — see copy constructor.
  Recipe& operator=(const Recipe& other) {
    if (this != &other) {
      version_ = other.version_;
      steps_ = other.steps_;
      env_ = other.env_;
      meta_ = other.meta_;
      validated_.store(other.validated_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    return *this;
  }

  /// @brief Move constructor — preserves version, moves steps, env and meta; the validation flag follows the source.
  Recipe(Recipe&& other) noexcept
      : version_(other.version_),
        steps_(std::move(other.steps_)),
        env_(std::move(other.env_)),
        meta_(std::move(other.meta_)),
        validated_(other.validated_.load(std::memory_order_relaxed)) {}

  /// @brief Move assignment — see move constructor.
  Recipe& operator=(Recipe&& other) noexcept {
    if (this != &other) {
      version_ = other.version_;
      steps_ = std::move(other.steps_);
      env_ = std::move(other.env_);
      meta_ = std::move(other.meta_);
      validated_.store(other.validated_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    return *this;
  }

  /**
   * @brief Add a step to the recipe (invalidates validation cache).
   * @param step The step to add.
   * @return *this for chaining.
   *
   * Setup-only API: must not race with Execute() or other AddStep/SetEnv calls
   * (see the thread-safety contract: recipes are immutable once shared).
   */
  template <typename T>
  Recipe& AddStep(T step) {
    steps_.push_back(StepVariant{std::move(step)});
    validated_.store(false, std::memory_order_relaxed);
    return *this;
  }

  /**
   * @brief Seed environment variables from PatchOptions into the recipe.
   * @param options The options to copy env vars from.
   * @return *this for chaining.
   *
   * Note: this pre-seeds the recipe's env. Options passed to Execute() are merged
   * again at execute time (later values win, idempotent) — SetEnv(PatchOptions)
   * is only needed when reusing one recipe across multiple Execute calls with
   * different shaders.
   */
  Recipe& SetEnv(const PatchOptions& options) {
    // Env vars do not affect structural validation (ValidateRecipe checks names,
    // captures, and references only), so the validated_ cache is NOT invalidated.
    // Revisit if validation ever reads env values.
    options.MergeEnvInto(this->env_);
    return *this;
  }

  /**
   * @brief Set a single environment variable.
   * @param key Variable name.
   * @param value Variable value.
   * @return *this for chaining.
   */
  Recipe& SetEnv(std::string key, PrimitiveValue value) {
    this->env_[std::move(key)] = value;
    return *this;
  }

  /// @brief Get the recipe's environment variables: the YAML `env` defaults plus
  /// any values seeded via SetEnv. PatchOptions passed to Execute() override these.
  [[nodiscard]] const std::unordered_map<std::string, PrimitiveValue>& GetEnv() const noexcept {
    return env_;
  }

  /**
   * @brief Descriptors declared by the recipe's add_resource steps, in step order.
   *
   * Available right after parsing, without running on a module: handle, class, the
   * shader-facing type, explicit set/binding, cbuffer layouts and `meta:`. Inputs and
   * outputs are not included. A declaration from a step with a condition or
   * `required: false` is marked conditional; RecipeReport::new_bindings reports what a
   * run actually added.
   */
  [[nodiscard]] std::vector<ResourceDeclaration> GetDeclaredResources() const;

  /// @brief Get the recipe's top-level `meta:` subtree, verbatim, or nullopt when the
  /// recipe has none. DXP never interprets it: hosts use it to present the recipe.
  [[nodiscard]] const std::optional<MetaValue>& GetMeta() const noexcept { return meta_; }

  /// @brief Set the recipe's top-level `meta` (setup-only; parsing fills it from YAML).
  Recipe& SetMeta(std::optional<MetaValue> meta) {
    meta_ = std::move(meta);
    return *this;
  }

  /**
   * @brief Parse a recipe from a YAML file.
   * @param path Path to the YAML file.
   * @return Parsed recipe or error message.
   */
  static std::expected<Recipe, std::string> ParseFromFile(const std::string& path);

  /**
   * @brief Parse a recipe from a YAML string.
   * @param text YAML string content.
   * @param source_name Optional name of the source, used in YAML error messages.
   * @return Parsed recipe or error message.
   */
  static std::expected<Recipe, std::string> ParseFromText(const std::string& text, const std::string& source_name = {});

  /// @brief Get the application-defined YAML recipe version (defaults to 1).
  /// Include this revision in shader cache keys and bump it when the recipe changes.
  [[nodiscard]] uint32_t GetVersion() const noexcept;

  /**
   * @brief Get the number of steps in the recipe.
   * @return Number of steps.
   */
  size_t GetStepCount() const;

  /**
   * @brief Execute the recipe on the given SPIR-V module bytes.
   * @param input SPIR-V module bytes to patch (borrowed view; the caller must
   *        keep the buffer alive for the duration of the call).
   * @param options Optional patch options.
   * @return std::expected<RecipeReport, string> with results and serialized output.
   */
  std::expected<RecipeReport, std::string> Execute(std::span<const uint8_t> input,
                                                   const PatchOptions& options = {}) const;

 private:
  uint32_t version_ = 1;
  std::vector<StepVariant> steps_;
  std::unordered_map<std::string, PrimitiveValue> env_;
  std::optional<MetaValue> meta_;

  /// @brief Lazy validation cache. Written by ValidateRecipe (via the first
  /// Execute or an explicit validate) and reset by AddStep. Logically const —
  /// recipes are reused and treated as const once validated.
  ///
  /// Atomic so concurrent Execute() calls on the same shared recipe are race-
  /// free: validation itself is pure (reads only steps_, uses a local
  /// ValidationContext), so concurrent re-validation is idempotent and the flag
  /// is just a cache. Acquire/release pairs the store in ValidateRecipe with the
  /// load in Execute.
  mutable std::atomic<bool> validated_{false};

  friend std::expected<void, std::string> ValidateRecipe(const Recipe& recipe);
};

/// @brief Validates the recipe's structure (step names, captures, references) and
/// caches the result so subsequent Execute calls on the const recipe skip re-validation.
/// Thread-safe: safe to call concurrently on a shared const recipe.
std::expected<void, std::string> ValidateRecipe(const Recipe& recipe);

/// @brief Result of parsing a recipe from YAML.
using RecipeParseResult = std::expected<Recipe, std::string>;

}  // namespace dxp::spirv
