#include "dxp/spirv/step/common/OutputFlow.hpp"

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace dxp::spirv::step::common {
namespace {

// Limits against hostile modules, far above what real shaders have.
constexpr size_t kMaxValues = 100'000;
constexpr uint32_t kMaxOutputs = 64;  // Elements of an output array.

/// @brief A scalar of an output variable, with its location and component.
struct Leaf {
  std::vector<uint32_t> path;  ///< Indices into the variable.
  uint32_t location = 0;
  uint32_t component = 0;
};

/// @brief Lists the scalars of an output: a scalar, a vector, or an array of them. Each
/// array element has its own location.
std::vector<Leaf> FindLeaves(const ShaderProgram& program, uint32_t type, uint32_t location, uint32_t component) {
  std::vector<Leaf> leaves;
  const auto add_vector = [&](uint32_t vector, const std::vector<uint32_t>& path, uint32_t at) {
    const auto shape = program.ShapeOf(vector);
    if (!shape) return;
    for (uint32_t i = 0; i < shape->count; ++i) {
      std::vector<uint32_t> component_path = path;
      if (shape->count > 1) component_path.push_back(i);
      leaves.push_back({std::move(component_path), at, component + i});
    }
  };
  const uint32_t definition = program.FindDefinition(type);
  if (definition != kNone && program.Instructions()[definition].opcode == SpvOpTypeArray) {
    const auto operands = program.Instructions()[definition].operands;
    const auto length = program.ConstantValue({operands[1]});
    for (uint32_t i = 0; length && i < kMaxOutputs && i < *length; ++i) add_vector(operands[0], {i}, location + i);
  } else {
    add_vector(type, {}, location);
  }
  return leaves;
}

/// @brief Rebuilds the merges (phis, variables, calls) between the replaced values and
/// the output, once each. The originals stay for their other uses.
///
/// The merges of a loop depend on each other, so this takes two passes: Find() hands out
/// the id of a new merge before its sources exist, and Finish() creates the sources.
class Redirection {
 public:
  Redirection(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced)
      : program_(program), flow_(flow), made_(replaced) {
    // Only merges that a replaced value reaches need a copy. Propagate from the
    // replaced values to their users until nothing is added.
    std::map<Component, std::vector<Component>> users;
    for (const auto& [value, merge] : flow.values) {
      if (!merge) continue;
      for (const Component& source : merge->sources) users[program.TraceInFunction(source)].push_back(value);
    }
    std::vector<Component> waiting;
    for (const auto& [value, with] : replaced) waiting.push_back(value);
    while (!waiting.empty()) {
      const Component value = std::move(waiting.back());
      waiting.pop_back();
      for (const Component& user : users[value]) {
        if (!replaced.contains(user) && affected_.insert(user).second) waiting.push_back(user);
      }
    }
  }

  /// @brief Returns the new value for a source, or nullopt when no replaced value reaches
  /// it and the old one stays valid.
  std::optional<Component> Find(const Component& source) {
    const Component value = program_.TraceInFunction(source);
    if (const auto it = made_.find(value); it != made_.end()) return it->second;
    if (!affected_.contains(value)) return std::nullopt;
    const Merge& merge = *flow_.values.at(value);
    const uint32_t definition = program_.FindDefinition(value.id);
    const uint32_t scalar = ScalarOf(value);
    const Component made{program_.NewId()};
    uint32_t variable = 0;
    if (merge.kind == Merge::Kind::Variable) {
      // A second variable, stored to at each store of the old one that reaches the
      // load. It is a single scalar, because only this component is redirected.
      const uint32_t pointer = program_.AddType(SpvOpTypePointer, {SpvStorageClassFunction, scalar});
      variable = program_.Insert(program_.VariablesBegin(definition), SpvOpVariable, pointer, {SpvStorageClassFunction});
    } else if (merge.kind != Merge::Kind::Phi) {
      // Pass the new value through a private variable, next to the call's own arguments
      // and result. The function keeps its signature, and its other callers are not
      // affected.
      variable = program_.AddPrivateVariable(scalar);
    }
    if (variable != 0) program_.InsertAs(made.id, program_.PlaceAfter(definition), SpvOpLoad, scalar, {variable});
    made_.emplace(value, made);
    waiting_.push_back({value, made.id, variable, scalar});
    return made;
  }

  /// @brief Creates the sources of all merges from Find(). A source can be another merge,
  /// so this runs until none is left.
  void Finish() {
    while (!waiting_.empty()) {
      const Waiting next = std::move(waiting_.back());
      waiting_.pop_back();
      const Merge& merge = *flow_.values.at(next.value);
      std::vector<uint32_t> phi;
      for (size_t i = 0; i < merge.sources.size(); ++i) {
        const uint32_t from = merge.instructions[i];
        const bool reachable = program_.IsReachable(from);
        const Component source = reachable ? Find(merge.sources[i]).value_or(merge.sources[i]) : merge.sources[i];
        // Store after the old store, or before the return or the call. The source of a phi
        // has to be available at the end of its predecessor block.
        const uint32_t at = merge.kind == Merge::Kind::Variable ? from + 1 : merge.kind == Merge::Kind::Phi ? program_.BlockEnd(from)
                                                                                                            : from;
        const uint32_t id = program_.Compose(at, {&source, 1}, next.scalar);
        if (next.variable != 0) {
          program_.Insert(at, SpvOpStore, 0, {next.variable, id});
        } else {
          phi.insert(phi.end(), {id, program_.Instructions()[from].id});
        }
      }
      if (next.variable == 0) {
        program_.InsertAs(next.id, program_.FindDefinition(next.value.id), SpvOpPhi, next.scalar, std::move(phi));
      }
    }
  }

 private:
  /// @brief A merge whose sources are not created yet. Without a `variable` it is a phi.
  struct Waiting {
    Component value;
    uint32_t id = 0;
    uint32_t variable = 0;
    uint32_t scalar = 0;
  };

  /// @brief Returns the scalar type id of a component.
  [[nodiscard]] uint32_t ScalarOf(const Component& component) const { return program_.TypeAt(program_.TypeOf(component.id), component.path); }

  ShaderProgram& program_;
  const OutputFlow& flow_;
  std::map<Component, Component> made_;  ///< New components by old, the replaced values included.
  std::set<Component> affected_;         ///< Merges that a replaced value reaches.
  std::vector<Waiting> waiting_;
};

}  // namespace

std::expected<OutputFlow, std::string> FindOutputFlow(const ShaderProgram& program, const FeedsPattern& pattern) {
  OutputFlow flow;
  if (!program.IsPixelShader()) return flow;

  std::vector<Component> waiting;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == SpvOpFunction) break;
    if (instruction.opcode != SpvOpVariable || instruction.operands[0] != SpvStorageClassOutput) continue;
    const auto location = program.FindDecoration(instruction.id, SpvDecorationLocation);
    // Index 1 is the second source of dual-source blending, at the same location.
    if (!location || program.FindDecoration(instruction.id, SpvDecorationIndex).value_or(0) != 0) continue;
    const uint32_t pointer = program.FindDefinition(instruction.type);
    if (pointer == kNone || program.Instructions()[pointer].opcode != SpvOpTypePointer) continue;
    const uint32_t component = program.FindDecoration(instruction.id, SpvDecorationComponent).value_or(0);
    const uint32_t output = program.Instructions()[pointer].operands[1];
    const std::vector<Leaf> leaves = FindLeaves(program, output, *location, component);
    for (const VariableStoreInfo& store : program.StoresTo(instruction.id)) {
      const uint32_t value = program.Instructions()[store.instruction].operands[1];
      // The types can differ only in an invalid module.
      if (program.TypeOf(value) != program.TypeAt(output, store.path)) continue;
      // With several call paths the source is recorded without one, so tracing stops
      // at the parameters of the store's function.
      const auto ways = program.CallsTo(store.instruction);
      for (const Leaf& leaf : leaves) {
        if (leaf.location != pattern.output || leaf.component > 3 || !pattern.components.contains("xyzw"[leaf.component])) continue;
        if (leaf.path.size() < store.path.size() || !std::ranges::equal(std::span(leaf.path).first(store.path.size()), store.path)) continue;
        Component source{value, {leaf.path.begin() + static_cast<std::ptrdiff_t>(store.path.size()), leaf.path.end()}, ways.size() == 1 ? ways[0] : std::vector<uint32_t>{}};
        waiting.push_back(source);
        flow.sinks.push_back({store.instruction, std::move(source)});
      }
    }
  }
  // Trace within a function and handle calls as merges, so the flow records each call
  // boundary. RedirectOutput needs them to pass the new value across.
  while (!waiting.empty()) {
    const Component value = program.TraceInFunction(waiting.back());
    waiting.pop_back();
    const auto [it, added] = flow.values.try_emplace(value);
    if (!added) continue;
    if (flow.values.size() > kMaxValues) return std::unexpected(std::format("too many values get into output {}", pattern.output));
    it->second = program.FindMerge(value);
    if (it->second) waiting.insert(waiting.end(), it->second->sources.begin(), it->second->sources.end());
  }
  return flow;
}

void RedirectOutput(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced) {
  Redirection redirection(program, flow, replaced);
  std::map<uint32_t, std::vector<std::pair<Component, Component>>> changes;  // Old and new sources by store.
  for (const OutputFlow::Sink& sink : flow.sinks) {
    if (auto with = redirection.Find(sink.source)) changes[sink.store].emplace_back(sink.source, std::move(*with));
  }
  redirection.Finish();
  for (const auto& [store, sources] : changes) {
    uint32_t value = program.Instructions()[store].operands[1];
    const uint32_t type = program.TypeOf(value);
    if (const auto shape = program.ShapeOf(type)) {
      std::vector<Component> components = program.ComponentsOf(value);
      for (const auto& [source, with] : sources) components[source.path.empty() ? 0 : source.path[0]] = with;
      value = program.Compose(store, components, shape->scalar);
    } else {
      for (const auto& [source, with] : sources) {
        const uint32_t scalar = program.TypeAt(type, source.path);
        std::vector<uint32_t> operands = {program.Compose(store, {&with, 1}, scalar), value};
        operands.insert(operands.end(), source.path.begin(), source.path.end());
        value = program.Insert(store, SpvOpCompositeInsert, type, std::move(operands));
      }
    }
    program.SetOperand(store, 1, value);
  }
}

}  // namespace dxp::spirv::step::common
