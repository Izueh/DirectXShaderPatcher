#include <dxp/spirv/Recipe.hpp>

#define SPV_ENABLE_UTILITY_CODE  // SpvCapabilityToString
#include <spirv/unified1/spirv.h>

#include "dxp/RecipeEngine.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/Recipe_impl.hpp"
#include "dxp/spirv/ShaderProgram.hpp"

#include <expected>
#include <format>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace dxp::spirv {
namespace {

/// @brief Checks that every added output is written on all paths to the end of the
/// shader, and every output that a rule reads on all paths to that read. Several
/// rules can write one output together, so this needs the finished module.
std::expected<void, std::string> CheckOutputs(const ExecutionContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const auto list = [](const std::string& components) { return components.empty() ? "" : std::format(" (component{} {})", components.size() == 1 ? "" : "s", components); };
  // Sorted, so that the same recipe always reports the same error.
  const std::map<std::string, AddedResource> resources(ctx.resources.begin(), ctx.resources.end());
  for (const auto& [handle, resource] : resources) {
    // The shader itself is responsible for writing the outputs it had before.
    if (resource.binding_class != BindingClass::Output || resource.own) continue;
    const uint32_t count = program.ShapeOf(resource.type)->count;
    std::string missing;
    bool written = true;
    for (uint32_t i = 0; i < count; ++i) {
      VariablePart number{.variable = resource.variable, .path = resource.path};
      if (count > 1) number.path.push_back(i);
      if (program.IsWrittenAtEnd(number)) continue;
      written = false;
      if (count > 1) missing += "xyzw"[i];
    }
    if (!written) return std::unexpected(std::format("the added output '{}' isn't written on every way through the shader{}", handle, list(missing)));
  }
  for (const OutputRead& read : ctx.output_reads) {
    std::string missing;
    bool written = true;
    for (const Component& component : read.components) {
      const uint32_t load = program.FindDefinition(component.id);
      if (load == kNone) continue;  // Removed, because nothing used it.
      auto number = program.FindVariable(component);
      if (!number) continue;
      number->path.insert(number->path.end(), number->inside.begin(), number->inside.end());
      if (program.IsWritten(*number, load)) continue;
      written = false;
      if (!component.path.empty()) missing += "xyzw"[component.path[0]];
    }
    if (!written) return std::unexpected(std::format("the output '{}' is read where it isn't written on every way{}", read.name, list(missing)));
  }
  return {};
}

}  // namespace

std::expected<void, std::string> ValidateRecipe(const Recipe& recipe) {
  if (recipe.validated_.load(std::memory_order_acquire)) return {};
  if (auto result = dxp::detail::ValidateStepList(recipe.steps_); !result) return result;
  recipe.validated_.store(true, std::memory_order_release);
  return {};
}

uint32_t Recipe::GetVersion() const noexcept {
  return version_;
}

size_t Recipe::GetStepCount() const {
  return steps_.size();
}

std::vector<ResourceDeclaration> Recipe::GetDeclaredResources() const {
  std::vector<ResourceDeclaration> declarations;
  for (const auto& entry : steps_) {
    if (const auto* add = std::get_if<step::AddResourceStep>(&entry)) declarations.append_range(step::Declarations(*add));
  }
  return declarations;
}

std::expected<Recipe, std::string> Recipe::ParseFromFile(const std::string& path) {
  return dxp::detail::ParseRecipeFromFile<Recipe, RecipeData>(path);
}

std::expected<Recipe, std::string> Recipe::ParseFromText(const std::string& text, const std::string& source_name) {
  return dxp::detail::ParseRecipeFromText<Recipe, RecipeData>(text, source_name);
}

auto Recipe::Execute(std::span<const uint8_t> input,
                     const PatchOptions& options) const -> std::expected<RecipeReport, std::string> {
  if (auto valid = ValidateRecipe(*this); !valid) return std::unexpected(std::move(valid.error()));

  return dxp::detail::ExecuteSteps<ExecutionContext>(
      steps_, env_, input, options,
      [](std::span<const uint8_t> bytes, const PatchOptions&) -> std::expected<ExecutionContext, std::string> {
        auto program = ShaderProgram::FromBytes(bytes);
        if (!program) return std::unexpected(std::move(program.error()));
        ExecutionContext ctx;
        ctx.program = std::move(*program);
        ctx.major_version = ctx.program.MajorVersion();
        ctx.minor_version = ctx.program.MinorVersion();
        return ctx;
      },
      [](ExecutionContext& ctx, std::span<const uint8_t> input_bytes)
          -> std::expected<dxp::detail::ExecutionOutput, std::string> {
        dxp::detail::ExecutionOutput output;
        if (ctx.program_modified) {
          // Between steps Commit() keeps the captured values for later ones. After the
          // last step the unused ones can go.
          if (auto committed = ctx.program.Commit(); !committed) return std::unexpected(std::move(committed.error()));
          if (auto checked = CheckOutputs(ctx); !checked) return std::unexpected(std::move(checked.error()));
          output.output_bytes = ctx.program.Serialize();
          for (const uint32_t capability : ctx.program.AddedCapabilities()) output.added_capabilities.emplace_back(SpvCapabilityToString(static_cast<SpvCapability>(capability)));
          output.added_extensions = ctx.program.AddedExtensions();
        } else {
          output.output_bytes.assign(input_bytes.begin(), input_bytes.end());
        }
        output.container_report.format = "SPIR-V";
        output.container_report.total_size_in_bytes = static_cast<uint32_t>(output.output_bytes.size());
        return output;
      });
}

}  // namespace dxp::spirv
