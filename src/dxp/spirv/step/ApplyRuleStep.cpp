#include <dxp/spirv/step/ApplyRuleStep.hpp>

#include <DirectXPackedVector.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <bit>
#include <bitset>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/ApplyRuleStep_impl.hpp"
#include "dxp/spirv/step/common/Emit.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/spirv/step/common/OutputFlow.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {
using common::CollectMatches;
using common::ComposeValue;
using common::DescribeResource;
using common::EmitContext;
using common::EmitHasEffect;
using common::EmitInstruction;
using common::EmitReadsWritable;
using common::EmittedValue;
using common::FindInterface;
using common::FindOutputFlow;
using common::MatchResult;
using common::OutputFlow;
using common::RedirectOutput;
using common::ResourceInfo;
using dxp::sm6::ResourceClass;
using dxp::sm6::ResourceKind;

namespace {

/// @brief Collects the names a value and its operands refer to.
void CollectCaptures(const EmitOperand& value, std::vector<std::string>& names) {
  if (!value.capture.empty()) names.push_back(value.capture);
  for (const EmitOperand& operand : value.operands) CollectCaptures(operand, names);
}

/// @brief Whether the result of an emit depends on its insertion point: it has an effect,
/// reads memory that the shader can write, or is a group operation, whose set of active
/// invocations differs between a branch and the code after it. Declared functions are
/// searched too.
bool DependsOnPlace(const EmitOperand& value, const MatchResult& match, const ExecutionContext& ctx) {
  const auto depends = [&](const EmitOperand& other) { return DependsOnPlace(other, match, ctx); };
  const InstructionInfo* info = FindInstructionInfo(value.opcode);
  // An empty ValidationContext knows no functions: their bodies are checked below.
  if ((info != nullptr && info->IsOfGroup()) || EmitHasEffect(value, {}) || EmitReadsWritable(value, match.captures, ctx) || std::ranges::any_of(value.operands, depends)) return true;
  const auto function = ctx.functions.find(value.function_name);
  return function != ctx.functions.end() && (depends(function->second->return_value) || std::ranges::any_of(function->second->emits, depends));
}

/// @brief Whether the instruction is in the function of an entry point. SPIR-V does not
/// allow calls to one, so its only call path is the empty one.
bool IsInEntryPoint(const ShaderProgram& program, uint32_t instruction) {
  const auto ways = program.CallsTo(instruction);
  return ways.size() == 1 && ways[0].empty();
}

/// @brief Converts a number to the bit pattern of its type, zero-extended to 64 bits.
uint64_t BitsOf(dxp::ComponentType type, double value) {
  switch (type) {
    case dxp::ComponentType::F16:
      return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(value));
    case dxp::ComponentType::F32:
      return std::bit_cast<uint32_t>(static_cast<float>(value));
    case dxp::ComponentType::F64:
      return std::bit_cast<uint64_t>(value);
    case dxp::ComponentType::I8:
      return static_cast<uint8_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I16:
      return static_cast<uint16_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I32:
      return static_cast<uint32_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I64:
      return static_cast<uint64_t>(static_cast<int64_t>(value));
    default:
      return static_cast<uint64_t>(value);
  }
}

/// @brief Applies a rule to one matched instruction.
///
/// An instruction in a called function runs in every call of it, while a match can hold
/// for one call only. So the insertion point is chosen together with a call path: inside
/// the function when that is right for all of its calls, otherwise after a call site.
class Rewrite {
 public:
  /// @param matches The matches of one instruction, one for each call path that matched.
  /// @param flow The output flow, for a rule with `feeds`.
  /// @param exact See IsExact().
  /// @param owner Marks the instructions of this rewrite, so its emits keep consuming the
  /// value they replace instead of being rewired themselves (mirrors sm6).
  Rewrite(ExecutionContext& ctx, const ApplyRuleStep& step, std::span<const MatchResult> matches, const OutputFlow& flow, bool exact, uint32_t owner)
      : ctx_(ctx), program_(ctx.program), rule_(step.rule), rewrite_mode_(step.rewrite_mode), matches_(matches), match_(matches[0]), flow_(flow), exact_(exact), owner_(owner) {}

  /// @brief Whether the emit has to be placed directly at the matched instruction. A pure
  /// replacement value can be computed wherever its captures are available, but one that
  /// depends on its place cannot. Decided per match, as captures differ: one match may
  /// capture a buffer that the shader writes, another match a buffer that it only reads.
  static bool IsExact(const ApplyRuleStep& step, const MatchResult& match, const ExecutionContext& ctx) {
    return step.rewrite_mode != RewriteKind::Replace || std::ranges::any_of(step.rule.emit, [&](const EmitPattern& pattern) { return DependsOnPlace(pattern, match, ctx); });
  }

  /// @brief Emits the values and replaces the captured ones.
  /// @param redirected Receives the new components for RedirectOutput, for a rule with
  /// `feeds`.
  std::expected<void, std::string> Apply(std::map<Component, Component>& redirected) {
    if (auto found = FindPlace(); !found) return found;
    const EmitContext emit{.execution = ctx_, .program = program_, .before = place_.before, .owner = owner_, .resolve = [this](const std::string& name) { return FindValue(name); }, .resolve_pointer = [this](const std::string& name) { return FindPointer(name); }};
    for (const EmitPattern& pattern : rule_.emit) {
      auto result = EmitInstruction(pattern, emit);
      if (!result) return std::unexpected(std::move(result.error()));
      if (!result->value) continue;
      if (!pattern.replace_captured.empty()) {
        if (auto replaced = Replace(pattern.replace_captured, *result->value, emit, redirected); !replaced) return replaced;
      }
      if (!pattern.name.empty()) emitted_.emplace(pattern.name, std::move(*result->value));
    }
    if (TakesPlace()) program_.Remove(match_.root);
    return ReplaceResults(emit);
  }

 private:
  /// @brief An insertion point, and the call path in which the captures are resolved there.
  struct Place {
    std::vector<uint32_t> calls;
    uint32_t before = 0;
  };

  /// @brief Whether the emit takes the place of the matched instruction. This is the case
  /// in replace mode when the instruction has no result (e.g. a Store) and no value is
  /// replaced.
  [[nodiscard]] bool TakesPlace() const {
    return rewrite_mode_ == RewriteKind::Replace && program_.Instructions()[match_.root].id == 0 && std::ranges::all_of(rule_.emit, &std::string::empty, &EmitPattern::replace_captured);
  }

  [[nodiscard]] const std::vector<Component>& Captured(const std::string& name) const { return Captured(name, match_); }
  [[nodiscard]] const std::vector<Component>& Captured(const std::string& name, const MatchResult& match) const {
    const auto local = match.captures.find(name);
    return local != match.captures.end() ? local->second : ctx_.captures.at(name).components;
  }

  /// @brief Resolves a capture to the values that are available at the insertion point.
  [[nodiscard]] std::expected<std::vector<Component>, std::string> FindCaptured(const std::string& name) const {
    if (!match_.captures.contains(name)) {
      const auto captured = ctx_.captures.find(name);
      if (captured == ctx_.captures.end()) return std::unexpected(std::format("'{}' wasn't captured, its rule didn't match", name));
      if (captured->second.ambiguous) return std::unexpected(std::format("'{}' was captured several times, by a rule that matched them all", name));
    }
    std::vector<Component> components;
    // FindPlace has checked that each component is available.
    for (const Component& component : Captured(name)) components.push_back(*FindAt(component, place_));
    return components;
  }

  [[nodiscard]] std::expected<Component, std::string> FindPointer(const std::string& name) const {
    if (emitted_.contains(name)) return std::unexpected(std::format("'{}' is a value, not an output or a resource", name));
    const auto captured = FindCaptured(name);
    if (!captured) return std::unexpected(captured.error());
    return captured->at(0);
  }

  [[nodiscard]] std::expected<EmittedValue, std::string> FindValue(const std::string& name) const {
    if (const auto emitted = emitted_.find(name); emitted != emitted_.end()) return emitted->second;
    auto captured = FindCaptured(name);
    if (!captured) return std::unexpected(std::move(captured.error()));
    EmittedValue value{.components = std::move(*captured)};
    value.scalar = ScalarOf(value.components[0]);
    if (program_.ScalarType(value.scalar) == ComponentType::Invalid) return std::unexpected(std::format("'{}' isn't a number", name));
    if (std::ranges::any_of(value.components, [&](const Component& component) { return ScalarOf(component) != value.scalar; })) {
      return std::unexpected(std::format("the components of '{}' have different types", name));
    }
    return value;
  }

  [[nodiscard]] uint32_t ScalarOf(const Component& component) const { return program_.TypeAt(program_.TypeOf(component.id), component.path); }

  /// @brief Finds an id that holds the component and dominates the place. In another
  /// function than its own the value can still be available as a parameter (an alias found
  /// while matching) or as the result of a call.
  /// @return nullopt when the value is not available there.
  [[nodiscard]] std::optional<Component> FindAt(const Component& component, const Place& place) const {
    const auto is_known = [&](const Component& value) {
      const uint32_t definition = program_.FindDefinition(value.id);
      // Constants and global variables are available in every function.
      const bool constant = definition != kNone && definition < program_.FirstFunction();
      return constant || (value.calls == place.calls && program_.IsAvailable(value.id, place.before));
    };
    if (is_known(component)) return component;
    if (const auto aliases = ctx_.aliases.find(component); aliases != ctx_.aliases.end()) {
      const auto alias = std::ranges::find_if(aliases->second, is_known);
      if (alias != aliases->second.end()) return *alias;
    }
    if (component.calls.size() <= place.calls.size()) return std::nullopt;
    // The component is computed inside a call made from this function. Check whether the
    // call returns it.
    for (Component& returned : program_.ComponentsOf(component.calls[place.calls.size()])) {
      returned.calls = place.calls;
      if (is_known(returned) && program_.Trace(returned) == component) return returned;
    }
    return std::nullopt;
  }

  /// @brief Returns which result of a two-result instruction (e.g. UMulExtended) the
  /// components make up, or nullopt when they do not cover exactly one result.
  [[nodiscard]] std::optional<uint32_t> FindResult(const std::vector<Component>& components) const {
    const auto& [id, path, calls] = components[0];
    const uint32_t definition = program_.FindDefinition(id);
    const InstructionInfo* info = definition != kNone ? FindInstructionInfo(program_.Instructions()[definition].opcode) : nullptr;
    if (info == nullptr || !info->Is(InstructionInfo::kPair) || path.empty()) return std::nullopt;
    std::vector<Component> result = program_.ComponentsOf(id, path[0]);
    for (Component& component : result) component.calls = calls;
    return components == result ? std::optional(path[0]) : std::nullopt;
  }

  /// @brief Finds the id whose uses are rewired to replace a capture, in the function that
  /// `calls` lead to. In the capture's own function this is its definition, in a caller it
  /// is the call that returns the value. Uses are rewired per id, so the capture has to be
  /// the whole value, or one whole result of a two-result instruction.
  [[nodiscard]] std::expected<uint32_t, std::string> FindReplaced(const std::string& name, const std::vector<uint32_t>& calls) const {
    const std::vector<Component>& components = Captured(name);
    const std::vector<uint32_t>& own = components[0].calls;
    const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't replace '{}': {}", name, reason)); };
    if (own.size() < calls.size() || !std::ranges::equal(std::span(own).first(calls.size()), calls)) return fail("it is calculated in another function");
    const uint32_t id = own.size() == calls.size() ? components[0].id : own[calls.size()];
    std::vector<Component> whole = program_.ComponentsOf(id);
    for (Component& component : whole) {
      component.calls = calls;
      if (own.size() != calls.size()) component = program_.Trace(std::move(component));
    }
    if (components != whole && (own.size() != calls.size() || !FindResult(components))) return fail(own.size() == calls.size() ? "it is made of parts of other values" : "it is calculated in a function that has other calls too");
    const uint32_t definition = program_.FindDefinition(id);
    if (definition == kNone || !program_.IsReachable(definition)) return fail("it isn't calculated in the shader");
    return id;
  }

  /// @brief Finds the components through which the matched values reach the output, in the
  /// function that `calls` lead to: the values themselves, or the result of the call that
  /// returns them. Empty when the call does not forward all of them.
  [[nodiscard]] std::vector<Component> FindFeeding(const std::vector<Component>& components, const std::vector<uint32_t>& calls) const {
    if (components[0].calls == calls) return components;
    std::vector<Component> feeding;
    const uint32_t call = components[0].calls[calls.size()];
    for (const Component& component : components) {
      // Components are ordered by id first, so those of the call are adjacent.
      for (auto it = flow_.values.lower_bound({.id = call}); it != flow_.values.end() && it->first.id == call; ++it) {
        if (it->first.calls != calls || program_.Trace(it->first) != component) continue;
        feeding.push_back(it->first);
        break;
      }
    }
    return feeding.size() == components.size() ? feeding : std::vector<Component>{};
  }

  /// @brief Returns the insertion point at the matched instruction. The emit then runs in
  /// every call of the function, so the rule has to match in all of them.
  [[nodiscard]] std::expected<Place, std::string> FindExactPlace() const {
    const auto is_matched = [&](const std::vector<uint32_t>& way) {
      return std::ranges::any_of(matches_, [&](const MatchResult& match) { return std::ranges::ends_with(way, match.calls); });
    };
    const auto ways = program_.CallsTo(match_.root);
    if (!match_.calls.empty() && (ways.empty() || !std::ranges::all_of(ways, is_matched))) {
      return std::unexpected("the matched instruction is in a function with other calls, that the rule doesn't match or apply to");
    }
    const bool before = rewrite_mode_ == RewriteKind::Before || TakesPlace();
    // Before a branch means before its merge instruction: SPIR-V requires the merge to
    // directly precede the terminator.
    return Place{.calls = match_.calls, .before = before ? std::min(match_.root, program_.BlockEnd(match_.root)) : program_.PlaceAfter(match_.root)};
  }

  /// @brief Resolves a capture of one match inside the matched function, without its call
  /// path. Two matches with equal results can share one emit.
  [[nodiscard]] std::vector<Component> FindInFunction(const std::string& name, const MatchResult& match, uint32_t before) const {
    std::vector<Component> components = Captured(name, match);
    for (Component& component : components) {
      component = FindAt(component, {.calls = match.calls, .before = before}).value_or(component);
      component.calls.clear();
    }
    return components;
  }

  /// @brief Lists the candidate insertion points, in order of preference.
  std::expected<std::vector<Place>, std::string> FindPlaces() const {
    if (exact_) {
      auto place = FindExactPlace();
      if (!place) return std::unexpected(std::move(place.error()));
      return std::vector{std::move(*place)};
    }
    std::vector<Place> places;
    const auto add_calls = [&](const std::vector<uint32_t>& calls, size_t count) {
      const std::vector<uint32_t> outer(calls.begin(), calls.begin() + static_cast<std::ptrdiff_t>(count));
      places.push_back({.calls = outer, .before = program_.PlaceAfter(program_.FindDefinition(calls[count]))});
    };
    if (rule_.match.feeds) {
      // Prefer the outermost call site: the callees then stay unchanged for their
      // other callers.
      for (size_t i = 0; i < match_.calls.size(); ++i) add_calls(match_.calls, i);
      places.push_back({.calls = match_.calls, .before = program_.PlaceAfter(match_.root)});
      return places;
    }
    // A match that depends on its call path must not change a function that has other
    // calls. Such a rewrite goes after a call site instead.
    const auto is_shared = [&](const std::vector<uint32_t>& calls, uint32_t instruction) { return !calls.empty() && program_.CallsTo(instruction).size() != 1; };
    std::vector<const std::vector<uint32_t>*> ways;
    for (const EmitPattern& pattern : rule_.emit) {
      if (pattern.replace_captured.empty()) continue;
      const Component& replaced = Captured(pattern.replace_captured)[0];
      const auto id = FindReplaced(pattern.replace_captured, replaced.calls);
      if (!id && replaced.calls.empty()) return std::unexpected(id.error());
      ways.push_back(&replaced.calls);
      if (!id || is_shared(replaced.calls, program_.FindDefinition(*id))) continue;
      places.push_back({.calls = replaced.calls, .before = program_.PlaceAfter(program_.FindDefinition(*id))});
    }
    // With several replaced values the earliest place comes first: Replace fails for a
    // use that precedes the emit.
    std::ranges::sort(places, {}, &Place::before);
    if (!is_shared(match_.calls, match_.root)) places.push_back({.calls = match_.calls, .before = program_.PlaceAfter(match_.root)});
    ways.push_back(&match_.calls);
    // Then the call sites, the innermost first.
    for (const auto* calls : ways) {
      for (size_t i = calls->size(); i-- > 0;) add_calls(*calls, i);
    }
    return places;
  }

  /// @brief Selects the first candidate where every consumed capture is available and every
  /// replaced one can be replaced. When none qualifies, reports the reason of the last.
  std::expected<void, std::string> FindPlace() {
    std::vector<std::string> names;
    for (const EmitPattern& pattern : rule_.emit) CollectCaptures(pattern, names);
    std::erase_if(names, [&](const std::string& name) { return !match_.captures.contains(name) && !ctx_.captures.contains(name); });  // Names of emits, and unknown names, which FindValue reports.
    const auto places = FindPlaces();
    if (!places) return std::unexpected(places.error());
    std::string error;
    for (const Place& place : *places) {
      std::string reason;
      for (const EmitPattern& pattern : rule_.emit) {
        if (pattern.replace_captured.empty() || !reason.empty()) continue;
        if (rule_.match.feeds) {
          if (FindFeeding(Captured(pattern.replace_captured), place.calls).empty()) reason = std::format("can't replace '{}': the output only gets a part of it", pattern.replace_captured);
        } else if (const auto id = FindReplaced(pattern.replace_captured, place.calls); !id) {
          reason = id.error();
        }
      }
      for (const std::string& name : names) {
        if (!reason.empty()) break;
        if (!std::ranges::all_of(Captured(name), [&](const Component& component) { return FindAt(component, place).has_value(); })) {
          reason = exact_ ? std::format("'{}' isn't known {} the matched instruction, where the emit goes", name, place.before > match_.root ? "after" : "before")
                          : std::format("'{}' isn't calculated on every way to the matched instruction", name);
        }
      }
      // One emit serves all matched calls, so the captures have to be the same ids in
      // each of them (e.g. a parameter, not what a call passes for it).
      for (const MatchResult& other : matches_.subspan(1)) {
        const auto differs = [&](const std::string& name) { return FindInFunction(name, other, place.before) != FindInFunction(name, match_, place.before); };
        for (const EmitPattern& pattern : rule_.emit) {
          if (reason.empty() && !pattern.replace_captured.empty() && differs(pattern.replace_captured)) reason = std::format("can't replace '{}': it is another value in each call of the function", pattern.replace_captured);
        }
        const auto different = std::ranges::find_if(names, differs);
        if (reason.empty() && different != names.end()) reason = std::format("'{}' is another value in each call of the function", *different);
      }
      if (reason.empty()) {
        place_ = place;
        return {};
      }
      error = std::move(reason);
    }
    return std::unexpected(std::move(error));
  }

  /// @brief Replaces a capture with an emitted value. With `feeds` only the path to the
  /// output is redirected, once all matches are applied. Otherwise all uses are rewired.
  std::expected<void, std::string> Replace(const std::string& name, const EmittedValue& value, const EmitContext& emit,
                                           std::map<Component, Component>& redirected) {
    const std::vector<Component>& old = Captured(name);
    if (value.components.size() != 1 && value.components.size() != old.size()) {
      return std::unexpected(std::format("can't replace '{}': it has {} components, the new value {}", name, old.size(), value.components.size()));
    }
    if (ScalarOf(old[0]) != value.scalar) return std::unexpected(std::format("can't replace '{}': the new value has another type", name));
    if (rule_.match.feeds) {
      for (const MatchResult& match : matches_) {
        const std::vector<Component> feeding = FindFeeding(Captured(name, match), exact_ ? match.calls : place_.calls);
        for (size_t i = 0; i < feeding.size(); ++i) redirected.emplace(feeding[i], value.components[value.components.size() == 1 ? 0 : i]);
      }
      return {};
    }
    const uint32_t with = ComposeValue(value, static_cast<uint32_t>(old.size()), emit);
    const uint32_t id = *FindReplaced(name, place_.calls);
    // One result of two: defer to ReplaceResults, as the rule may replace the other too.
    if (const auto result = FindResult(old); result && id == old[0].id) {
      if (!results_[id].try_emplace(*result, with).second) return std::unexpected(std::format("can't replace '{}': the same value is replaced twice", name));
      return {};
    }
    if (auto replaced = program_.Replace(id, with, emit.before, owner_); !replaced) {
      return std::unexpected(std::format("can't replace '{}': {}", name, replaced.error()));
    }
    return {};
  }

  /// @brief Replaces results of two-result instructions. Their uses extract from a
  /// structure, so this builds a new structure from the replaced results and, if only one
  /// is replaced, the other old result.
  std::expected<void, std::string> ReplaceResults(const EmitContext& emit) {
    for (const auto& [id, results] : results_) {
      const auto& [result, with] = *results.begin();
      const uint32_t type = program_.TypeOf(id);
      const uint32_t pair = results.size() == 2 ? program_.Insert(emit.before, SpvOpCompositeConstruct, type, {with, results.at(1)}, owner_)
                                                : program_.Insert(emit.before, SpvOpCompositeInsert, type, {with, id, result}, owner_);
      if (auto replaced = program_.Replace(id, pair, emit.before, owner_); !replaced) return std::unexpected("can't replace a result: " + replaced.error());
    }
    return {};
  }

  ExecutionContext& ctx_;
  ShaderProgram& program_;
  const Rule& rule_;
  RewriteKind rewrite_mode_;
  std::span<const MatchResult> matches_;
  const MatchResult& match_;  ///< The first of `matches_`.
  const OutputFlow& flow_;
  bool exact_;
  uint32_t owner_;
  Place place_;
  std::map<std::string, EmittedValue> emitted_;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> results_;  ///< New results of two-result instructions, by id and result index.
};

/// @brief Maps built-ins to the D3D system value semantics.
constexpr std::pair<std::string_view, dxp::SignatureSemantic> kSemantics[] = {
    {"Position", dxp::SignatureSemantic::Position},
    {"FragCoord", dxp::SignatureSemantic::Position},
    {"ClipDistance", dxp::SignatureSemantic::ClipDistance},
    {"CullDistance", dxp::SignatureSemantic::CullDistance},
    {"Layer", dxp::SignatureSemantic::RenderTargetArrayIndex},
    {"ViewportIndex", dxp::SignatureSemantic::ViewportArrayIndex},
    {"VertexIndex", dxp::SignatureSemantic::VertexId},
    {"PrimitiveId", dxp::SignatureSemantic::PrimitiveId},
    {"InstanceIndex", dxp::SignatureSemantic::InstanceId},
    {"FrontFacing", dxp::SignatureSemantic::IsFrontFace},
    {"SampleId", dxp::SignatureSemantic::SampleIndex},
};

std::optional<dxp::ResourceDimension> DimensionOf(ResourceKind kind) {
  switch (kind) {
    case ResourceKind::Texture1D:
      return dxp::ResourceDimension::Texture1D;
    case ResourceKind::Texture2D:
      return dxp::ResourceDimension::Texture2D;
    case ResourceKind::Texture2DMS:
      return dxp::ResourceDimension::Texture2DMS;
    case ResourceKind::Texture3D:
      return dxp::ResourceDimension::Texture3D;
    case ResourceKind::TextureCube:
      return dxp::ResourceDimension::TextureCube;
    case ResourceKind::Texture1DArray:
      return dxp::ResourceDimension::Texture1DArray;
    case ResourceKind::Texture2DArray:
      return dxp::ResourceDimension::Texture2DArray;
    case ResourceKind::Texture2DMSArray:
      return dxp::ResourceDimension::Texture2DMSArray;
    case ResourceKind::TextureCubeArray:
      return dxp::ResourceDimension::TextureCubeArray;
    case ResourceKind::TypedBuffer:
      return dxp::ResourceDimension::Buffer;
    case ResourceKind::RawBuffer:
      return dxp::ResourceDimension::RawBuffer;
    case ResourceKind::StructuredBuffer:
      return dxp::ResourceDimension::StructuredBuffer;
    default:
      return std::nullopt;
  }
}

/// @brief Maps an image to the return type D3D declares. Only a storage image declares its
/// format, so a normalized format of a sampled image is reported as Float.
std::optional<dxp::ResourceReturnType> ReturnTypeOf(const ResourceInfo& info) {
  switch (info.format) {
    case SpvImageFormatRgba16:
    case SpvImageFormatRgb10A2:
    case SpvImageFormatRg16:
    case SpvImageFormatR16:
    case SpvImageFormatRgba8:
    case SpvImageFormatRg8:
    case SpvImageFormatR8:
      return dxp::ResourceReturnType::UNorm;
    case SpvImageFormatRgba16Snorm:
    case SpvImageFormatRg16Snorm:
    case SpvImageFormatR16Snorm:
    case SpvImageFormatRgba8Snorm:
    case SpvImageFormatRg8Snorm:
    case SpvImageFormatR8Snorm:
      return dxp::ResourceReturnType::SNorm;
    default:
      break;
  }
  switch (info.element_type) {
    case dxp::ComponentType::F32:
      return dxp::ResourceReturnType::Float;
    case dxp::ComponentType::I32:
    case dxp::ComponentType::I64:
      return dxp::ResourceReturnType::SInt;
    case dxp::ComponentType::U32:
    case dxp::ComponentType::U64:
      return dxp::ResourceReturnType::UInt;
    default:
      return std::nullopt;
  }
}

/// @brief Exports a captured input or output. Other values are ignored.
void ExportInterface(const std::string& name, const std::vector<Component>& components, ExecutionContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const auto first = FindInterface(program, program.Trace(components[0]));
  if (!first) return;
  dxp::ResourceUsage usage{.handle = name, .binding_class = first->output ? BindingClass::Output : BindingClass::Input, .register_index = first->location.value_or(0)};
  if (!first->built_in.empty()) usage.built_in = first->built_in;
  const auto* semantic = std::ranges::find(kSemantics, first->built_in, [](const auto& entry) { return entry.first; });
  if (semantic != std::end(kSemantics)) usage.semantic = semantic->second;
  if (program.IsPixelShader()) usage.interpolation = first->interpolation;
  for (const Component& component : components) {
    const auto part = FindInterface(program, program.Trace(component));
    if (!part || part->variable != first->variable || part->built_in != first->built_in || part->location != first->location || !part->component) continue;
    for (uint32_t i = *part->component; i < 4 && i - *part->component < part->components; ++i) usage.accessed_components.set(i);
  }
  ctx.resource_exports[name] = std::move(usage);
}

/// @brief Returns the components that D3D's counterpart of an image instruction selects in
/// the swizzle or mask of its resource operand.
std::bitset<4> ImageComponents(uint32_t reader) {
  const InstructionInfo* info = FindInstructionInfo(reader);
  // The operand of an atomic has no component selection.
  if (info == nullptr || !info->name.starts_with("Image") || info->opcode == SpvOpImageTexelPointer) return {};
  if (info->opcode == SpvOpImageQueryLod) return 0b0011;
  if (info->opcode == SpvOpImageQuerySamples || (info->name.contains("Dref") && !info->name.contains("Gather"))) return 0b0001;
  return 0b1111;
}

/// @brief Returns the accessed components of a storage buffer, relative to the lowest
/// offset: D3D's raw and structured accesses take that offset and select up to four
/// consecutive 32-bit components from there.
std::bitset<4> BufferComponents(const ShaderProgram& program, const std::vector<Component>& components, uint32_t reader) {
  if (reader == SpvOpArrayLength) return 0b1111;
  const auto place = program.FindVariable(program.Trace(components[0]));
  if (!place->loaded && reader != SpvOpLoad && reader != SpvOpStore) return {};  // Atomics have no component selection.
  const auto shape = program.ShapeOf(place->loaded ? program.TypeAt(program.TypeOf(components[0].id), components[0].path) : place->type);
  if (!shape) return {};
  const uint32_t width = program.Instructions()[program.FindDefinition(shape->scalar)].operands[0] / 8;

  // Behind a dynamic index the offsets are unknown. Fall back to the component index in
  // the loaded vector, or for separately loaded scalars to their order in the capture.
  const auto offset_of = [&](const Component& component) {
    const auto read = program.FindResource(program.Trace(component));
    return read && read->variable == place->variable ? read->offset : std::nullopt;
  };
  const auto place_of = [&](const Component& component) { return component.path.empty() ? static_cast<uint32_t>(std::ranges::find(components, component) - components.begin()) : component.path.back(); };
  const bool known = std::ranges::all_of(components, [&](const Component& component) { return offset_of(component).has_value(); });
  std::vector<uint32_t> offsets;
  if (place->loaded) {
    for (const Component& component : components) offsets.push_back(known ? *offset_of(component) : place_of(component) * width);
  } else {
    for (uint32_t i = 0; i < shape->count; ++i) offsets.push_back(i * width);
  }
  std::bitset<4> accessed;
  const uint32_t lowest = std::ranges::min(offsets);
  for (const uint32_t offset : offsets) {
    for (uint32_t i = (offset - lowest) / 4; i < 4 && i * 4 < offset - lowest + width; ++i) accessed.set(i);
  }
  return accessed;
}

/// @brief Exports a captured constant, descriptor, input or output to the report. Other
/// values are ignored.
/// @param reader See MatchResult::readers.
void Export(const std::string& name, const std::vector<Component>& components, uint32_t reader, ExecutionContext& ctx) {
  const ShaderProgram& program = ctx.program;
  dxp::ImmediateValue immediate{.name = name, .type = program.ScalarType(program.TypeAt(program.TypeOf(components[0].id), components[0].path))};
  for (const Component& component : components) {
    if (const auto number = program.ConstantValue(component)) immediate.raw_values.push_back(BitsOf(immediate.type, *number));
  }
  if (immediate.raw_values.size() == components.size()) {
    ctx.immediate_exports[name] = std::move(immediate);
    return;
  }
  const auto resource = program.FindResource(program.Trace(components[0]));
  if (!resource) return ExportInterface(name, components, ctx);
  dxp::ResourceUsage usage{.handle = name, .binding_class = BindingClass::Texture, .register_index = resource->binding, .space = resource->set};
  if (const auto info = DescribeResource(program, program.Instructions()[program.FindDefinition(resource->variable)])) {
    if (info->resource_class == ResourceClass::UAV) usage.binding_class = BindingClass::Uav;
    if (info->resource_class == ResourceClass::CBuffer) usage.binding_class = BindingClass::CBuffer;
    if (info->resource_class == ResourceClass::Sampler) usage.binding_class = BindingClass::Sampler;
    usage.dimension = DimensionOf(info->kind);
    usage.return_type = ReturnTypeOf(*info);
    if (info->kind == ResourceKind::StructuredBuffer) usage.structure_stride = info->stride;
    if (info->element_type != dxp::ComponentType::Invalid) {
      usage.accessed_components = ImageComponents(reader);
    } else if (info->resource_class != ResourceClass::Sampler && info->resource_class != ResourceClass::CBuffer) {
      usage.accessed_components = BufferComponents(program, components, reader);
    }
  }
  if (usage.binding_class == BindingClass::CBuffer) {
    // Components within the 16-byte register, as in the swizzle of a D3D cbuffer operand.
    for (const Component& component : components) {
      const auto read = program.FindResource(program.Trace(component));
      if (read && read->variable == resource->variable && read->offset) usage.accessed_components.set(*read->offset % 16 / 4);
    }
  }
  ctx.resource_exports[name] = std::move(usage);
}

/// @brief Exports the captures of all matches and stores them for later steps. A name with
/// different values is ambiguous, and an emit of a later rule cannot consume it.
void PublishCaptures(const std::vector<MatchResult>& matches, ExecutionContext& ctx) {
  for (const MatchResult& match : matches) {
    for (const auto& [name, components] : match.captures) {
      Export(name, components, match.readers.at(name), ctx);
      const auto [it, added] = ctx.captures.try_emplace(name, CapturedValue{.components = components});
      if (!added && it->second.components != components) it->second.ambiguous = true;
    }
  }
}

}  // namespace

std::expected<dxp::ApplyRuleResults, std::string> Execute(const ApplyRuleStep& step, ExecutionContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("apply_rule '{}': {}", step.name, reason)); };
  OutputFlow flow;
  if (step.rule.match.feeds) {
    auto found = FindOutputFlow(ctx.program, *step.rule.match.feeds);
    if (!found) return fail(found.error());
    flow = std::move(*found);
  }
  auto matches = CollectMatches(step.rule.match, {.program = ctx.program, .variables = ctx.variables, .captures = ctx.captures, .aliases = ctx.aliases, .output = step.rule.match.feeds ? &flow : nullptr});
  if (!matches) return fail(matches.error());
  if (step.rule.match.entry_point) std::erase_if(*matches, [&](const MatchResult& match) { return IsInEntryPoint(ctx.program, match.root) != *step.rule.match.entry_point; });
  if (!matches->empty() && step.match_mode == MatchKind::First) matches->resize(1);
  if (!matches->empty() && step.match_mode == MatchKind::Last) matches->erase(matches->begin(), matches->end() - 1);

  dxp::ApplyRuleResults results{.match_count = static_cast<uint32_t>(matches->size())};
  ctx.state[step.name] = !matches->empty();
  if (!step.rule.name.empty()) ctx.state[step.rule.name] = !matches->empty();
  PublishCaptures(*matches, ctx);
  if (matches->empty() || step.rule.emit.empty() || step.rewrite_mode == RewriteKind::None) return results;
  if (step.rule.match.opcode == "Return" && !step.rule.match.entry_point && !std::ranges::all_of(*matches, [&](const MatchResult& match) { return IsInEntryPoint(ctx.program, match.root); })) {
    return fail("a matched Return is of a function that the shader calls, so it isn't the end of the shader: match needs entry_point, true for the end of the shader, false for such functions");
  }

  // Rewrites only queue their changes until Commit, so the instruction indices of the
  // remaining matches stay valid.
  std::map<Component, Component> redirected;
  uint32_t owner = 0;
  for (std::span<const MatchResult> rest = *matches; !rest.empty();) {
    // Matches of one instruction in several calls are adjacent. An exact emit is placed at
    // the instruction once, for all of them. Others are placed per match.
    const auto next = std::ranges::find_if(rest, [&](const MatchResult& match) { return match.root != rest[0].root; });
    size_t count = next - rest.begin();
    const bool exact = std::ranges::any_of(rest.first(count), [&](const MatchResult& match) { return Rewrite::IsExact(step, match, ctx); });
    if (!exact) count = 1;
    if (auto applied = Rewrite(ctx, step, rest.first(count), flow, exact, ++owner).Apply(redirected); !applied) return fail(applied.error());
    rest = rest.subspan(count);
  }
  if (step.rule.match.feeds) RedirectOutput(ctx.program, flow, redirected);

  // Later steps may consume a capture that nothing in the module uses, so keep them all
  // from being removed as dead code.
  std::unordered_set<uint32_t> captured;
  for (const auto& [name, value] : ctx.captures) {
    for (const Component& component : value.components) captured.insert(component.id);
  }
  if (auto committed = ctx.program.Commit(captured); !committed) return fail(committed.error());
  ctx.aliases.clear();
  ctx.program_modified = true;
  results.applied_count = results.match_count;
  return results;
}

std::expected<void, std::string> Validate(const ApplyRuleStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  if (auto valid = ValidateCondition<ApplyRuleStep::Results>(step.condition, ctx); !valid) return valid;
  return ValidateRule(step.rule, step.rewrite_mode, ctx);
}

std::expected<void, std::string> ResolveCBufferReferences(const ApplyRuleStep& step, const dxp::detail::CBufferLayouts& layouts) {
  for (const EmitPattern& emit : step.rule.emit) {
    if (auto valid = ValidateFields(emit, layouts); !valid) return valid;
  }
  return {};
}

std::string DescribeOutcome(const ApplyRuleStep& step, const dxp::ApplyRuleResults& results, const ExecutionContext& /*ctx*/) {
  if (results.match_count == 0) return "no match";
  return std::format("matched {} time{}, {}", results.match_count, results.match_count == 1 ? "" : "s", results.applied_count == 0 ? "nothing to emit" : "applied");
}

static_assert(RecipeStep<ApplyRuleStep>);
static_assert(ExecutableStep<ApplyRuleStep, ExecutionContext>);

}  // namespace dxp::spirv::step
