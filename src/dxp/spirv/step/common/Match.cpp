#include "dxp/spirv/step/common/Match.hpp"

#include <DirectXPackedVector.h>
#include <spirv/unified1/GLSL.std.450.h>
#define SPV_ENABLE_UTILITY_CODE  // SpvBuiltInToString
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <ranges>
#include <regex>
#include <utility>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"

namespace dxp::spirv::step::common {
using dxp::sm6::ResourceClass;
using dxp::sm6::ResourceKind;

namespace {

constexpr uint32_t kBuiltInsEnd = 0x2000;  // Above every SpvBuiltIn enumerant.
// Limits against hostile modules: the types visited in one input or output, and
// the goals solved for one instruction (real patterns take a few hundred).
constexpr uint32_t kMaxTypes = 1000;
constexpr uint32_t kMaxGoals = 1'000'000;

/// @brief A compiled pattern: opcode names, env variables and regular expressions
/// are resolved once, before the module is searched.
struct Node {
  std::vector<uint32_t> opcodes;  ///< The accepted opcodes, empty for any value.
  std::optional<GroupOperation> group_operation;
  std::optional<uint32_t> result;  ///< Result index of a two-result instruction (`extract`).
  bool any_constant = false;
  std::string capture;
  std::string match_capture;
  std::optional<std::vector<double>> constant;
  std::optional<ResourcePattern> resource;
  std::vector<double> offsets;          ///< Byte offsets of `resource`.
  std::optional<std::regex> name_like;  ///< Compiled `resource_name_like` of `resource`.
  std::optional<InterfacePattern> variable;
  bool output = false;  ///< Whether `variable` is an output, not an input.
  std::vector<Node> operands;
  std::vector<Node> alternatives;  ///< Expansions of a group (e.g. saturate). Any one may match.
};

Node MakeNode(std::vector<uint32_t> opcodes, std::vector<Node> operands) {
  Node node;
  node.opcodes = std::move(opcodes);
  node.operands = std::move(operands);
  return node;
}

Node MakeConstant(double value) {
  Node node;
  node.constant = {value};
  return node;
}

Node OperandOr(const std::vector<Node>& operands, size_t index) {
  return index < operands.size() ? operands[index] : Node{};
}

constexpr uint32_t kFMin = kGlsl | GLSLstd450FMin;
constexpr uint32_t kFMax = kGlsl | GLSLstd450FMax;
constexpr uint32_t kNMin = kGlsl | GLSLstd450NMin;
constexpr uint32_t kNMax = kGlsl | GLSLstd450NMax;

struct Group {
  std::string_view name;
  size_t operands = 0;
  std::vector<Node> (*make)(const std::vector<Node>& operands) = nullptr;
};

constexpr Group kGroups[] = {
    {"saturate", 1, [](const std::vector<Node>& operands) -> std::vector<Node> {
       const Node value = OperandOr(operands, 0);
       const Node zero = MakeConstant(0.0);
       const Node one = MakeConstant(1.0);
       return {MakeNode({kGlsl | GLSLstd450FClamp, kGlsl | GLSLstd450NClamp}, {value, zero, one}),
               MakeNode({kFMin, kNMin}, {MakeNode({kFMax, kNMax}, {value, zero}), one}),
               MakeNode({kFMax, kNMax}, {MakeNode({kFMin, kNMin}, {value, one}), zero})};
     }},
    // Match only the bare conversion or division. D3D also defines the results for
    // out-of-range input and division by zero, but compilers guard those cases in
    // many different ways, or not at all.
    {"ftoi", 1, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpConvertFToS}, operands)}; }},
    {"ftou", 1, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpConvertFToU}, operands)}; }},
    {"udiv", 2, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpUDiv}, operands)}; }},
    {"umod", 2, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpUMod}, operands)}; }},
    {"mad", 3, [](const std::vector<Node>& operands) -> std::vector<Node> {
       const Node a = OperandOr(operands, 0);
       const Node b = OperandOr(operands, 1);
       const Node c = OperandOr(operands, 2);
       return {MakeNode({kGlsl | GLSLstd450Fma}, {a, b, c}), MakeNode({SpvOpFAdd}, {MakeNode({SpvOpFMul, SpvOpVectorTimesScalar}, {a, b}), c})};
     }},
};

const Group* FindGroup(std::string_view name) {
  const auto* found = std::ranges::find(kGroups, name, &Group::name);
  return found != std::end(kGroups) ? found : nullptr;
}

/// @brief Whether tracing looks through the instruction. Such an instruction is never
/// the definition a traced value ends at, so a pattern for it could not match.
bool IsFollowed(uint32_t opcode) {
  switch (opcode) {
    case SpvOpCopyObject:
    case SpvOpCompositeConstruct:
    case SpvOpCompositeExtract:
    case SpvOpCompositeInsert:
    case SpvOpVectorShuffle:
      return true;
    default:
      return false;
  }
}

std::optional<std::regex> CompileRegex(const std::string& pattern) {
  try {
    return std::regex(pattern, std::regex::extended);
  } catch (const std::regex_error&) {
    return std::nullopt;
  }
}

/// @brief Whether a pattern constrains more than set, binding and offset. A set or
/// binding it leaves out then matches any, instead of defaulting to 0.
bool HasKind(const ResourcePattern& pattern) {
  return pattern.resource_class || pattern.resource_kind || pattern.element_type || pattern.stride || pattern.resource_name || pattern.resource_name_like;
}

bool WantsSampler(const ResourcePattern& pattern) {
  return pattern.resource_class == ResourceClass::Sampler || pattern.resource_kind == ResourceKind::Sampler;
}

const Instruction* FindType(const ShaderProgram& program, uint32_t type) {
  const uint32_t definition = program.FindDefinition(type);
  return definition != kNone ? &program.Instructions()[definition] : nullptr;
}

bool IsArray(const Instruction* type) { return type != nullptr && (type->opcode == SpvOpTypeArray || type->opcode == SpvOpTypeRuntimeArray); }

/// @brief Returns how many components of a location a scalar occupies: 64-bit types
/// take two.
uint32_t WidthOf(const ShaderProgram& program, uint32_t scalar) {
  const ComponentType type = program.ScalarType(scalar);
  return type == ComponentType::F64 || type == ComponentType::I64 || type == ComponentType::U64 ? 2 : 1;
}

/// @brief Counts the locations a value consumes, see "Location and Component
/// Assignment" in the Vulkan specification. `budget` bounds the visited types:
/// nested structures of a hostile module can expand exponentially.
uint32_t CountLocations(const ShaderProgram& program, uint32_t type_id, uint32_t& budget) {
  const Instruction* type = FindType(program, type_id);
  if (type == nullptr || budget == 0) return 1;
  --budget;
  switch (type->opcode) {
    case SpvOpTypeVector:
      return WidthOf(program, type->operands[0]) * type->operands[1] > 4 ? 2 : 1;
    case SpvOpTypeMatrix:
      return type->operands[1] * CountLocations(program, type->operands[0], budget);
    case SpvOpTypeArray:
      return static_cast<uint32_t>(program.ConstantValue({type->operands[1]}).value_or(1.0)) * CountLocations(program, type->operands[0], budget);
    case SpvOpTypeStruct: {
      uint32_t count = 0;
      for (const uint32_t member : type->operands) count += CountLocations(program, member, budget);
      return count;
    }
    default:
      return 1;
  }
}

/// @brief Whether the variable is arrayed per vertex (e.g. gl_in[]). Its outermost
/// index then selects a vertex and does not contribute to the location.
bool HasVertices(const ShaderProgram& program, const Instruction& variable) {
  if (program.FindDecoration(variable.id, SpvDecorationPatch)) return false;
  if (program.FindDecoration(variable.id, SpvDecorationPerVertexKHR)) return true;
  const bool output = variable.operands[0] == SpvStorageClassOutput;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == SpvOpFunction) break;
    if (instruction.opcode != SpvOpEntryPoint) continue;
    switch (instruction.operands[0]) {
      case SpvExecutionModelTessellationControl:
        return true;
      case SpvExecutionModelTessellationEvaluation:
      case SpvExecutionModelGeometry:
        return !output;
      case SpvExecutionModelMeshEXT:
        return output;
      default:
        return false;
    }
  }
  return false;
}

/// @brief Counts the leading id operands, the only ones a pattern can match.
size_t CountOperands(const InstructionInfo& info) {
  std::string_view kinds = info.operands;
  while (kinds.starts_with('t') || kinds.starts_with('r')) kinds.remove_prefix(1);
  kinds.remove_prefix(info.FirstOperand());
  return std::min(kinds.find_first_not_of('i'), kinds.size());
}

using Variables = std::unordered_map<std::string, PrimitiveValue>;

/// @brief Compiles a pattern and its operands into a Node.
template <typename Pattern>
std::expected<Node, std::string> Resolve(const Pattern& pattern, const Variables& variables) {
  Node node;
  node.capture = pattern.capture;
  if constexpr (requires { pattern.match_capture; }) {
    node.match_capture = pattern.match_capture;
    if (pattern.constant) {
      auto constant = ResolveConstantValues(*pattern.constant, variables);
      if (!constant) return std::unexpected(std::move(constant.error()));
      node.constant = std::move(*constant);
    }
    node.resource = pattern.resource;
    if (node.resource && !HasKind(*node.resource)) {
      node.resource->set = node.resource->set.value_or(0);
      node.resource->binding = node.resource->binding.value_or(0);
    }
    if (node.resource && node.resource->resource_name_like) node.name_like = CompileRegex(*node.resource->resource_name_like);
    node.variable = pattern.input ? pattern.input : pattern.output;
    node.output = pattern.output.has_value();
    if (pattern.resource && pattern.resource->offset) {
      auto offsets = ResolveConstantValues(*pattern.resource->offset, variables);
      if (!offsets) return std::unexpected(std::move(offsets.error()));
      node.offsets = std::move(*offsets);
    }
  }
  std::vector<Node> operands;
  for (const OperandPattern& operand : pattern.operands) {
    auto resolved = Resolve(operand, variables);
    if (!resolved) return resolved;
    operands.push_back(std::move(*resolved));
  }
  if (pattern.opcode.empty()) return node;
  if (pattern.opcode == "constant") {
    node.any_constant = true;
  } else if (const Group* group = FindGroup(pattern.opcode)) {
    node.alternatives = group->make(operands);
  } else {
    node.opcodes = {FindInstructionInfo(pattern.opcode)->opcode};
    if (node.opcodes[0] == SpvOpFMul) node.opcodes.push_back(SpvOpVectorTimesScalar);
    node.group_operation = pattern.group_operation;
    if (pattern.extract) node.result = pattern.extract->indices[0];
    node.operands = std::move(operands);
  }
  return node;
}

/// @brief Compares two constants at the precision of the module's type, so a decimal
/// literal in a recipe (e.g. 2.2) equals its F32 or F16 rounding.
bool SameConstant(ComponentType type, double value, double wanted) {
  if (type == ComponentType::F32) return static_cast<float>(value) == static_cast<float>(wanted);
  if (type == ComponentType::F16) {
    return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(value)) == DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(wanted));
  }
  return value == wanted;
}

/// @brief Matches a pattern against the instructions of a module by backtracking.
///
/// Values are matched per component. Compilers write the same HLSL as vector or as
/// scalar code and shuffle components in between, so each component is traced to its
/// own definition and the per-component captures are combined into vectors afterwards.
class Matcher {
 public:
  explicit Matcher(const MatchContext& ctx) : ctx_(ctx), pixel_shader_(ctx.program.IsPixelShader()) {}

  /// @brief Matches an instruction in one call path of its function. Each component of
  /// the result is a lane that has to match on its own. With `feeds` only the lanes that
  /// reach the output are considered.
  bool MatchRoot(const Node& root, uint32_t instruction, const std::vector<uint32_t>& calls, MatchResult& result) {
    const uint32_t id = ctx_.program.Instructions()[instruction].id;
    std::vector<Component> value(1);
    if (id != 0) value = root.result ? ctx_.program.ComponentsOf(id, *root.result) : ctx_.program.ComponentsOf(id);
    for (Component& component : value) component.calls = calls;
    result.root = instruction;
    result.calls = calls;
    result.captures.clear();
    readers_.clear();
    result.lanes.clear();
    for (uint32_t i = 0; i < value.size(); ++i) {
      if (ctx_.output == nullptr || ctx_.output->values.contains(value[i])) result.lanes.push_back(i);
    }
    std::vector<Captures> lanes;
    for (uint32_t i = 0; i < result.lanes.size(); ++i) {
      Captures captures;
      const Goal goal{.node = &root, .value = {value[result.lanes[i]]}, .lane = i, .width = static_cast<uint32_t>(result.lanes.size()), .instruction = instruction};
      if (!Solve({goal}, captures)) return false;
      lanes.push_back(std::move(captures));
    }
    if (lanes.empty() || !Combine(lanes, result.captures)) return false;
    result.readers = std::move(readers_);
    return true;
  }

  void StartBudget() { goals_ = 0; }
  [[nodiscard]] bool IsOverBudget() const { return goals_ > kMaxGoals; }

 private:
  /// @brief A value that still has to match its pattern. A single component is lane
  /// `lane` of `width`, whose siblings are matched separately. Several components are a
  /// whole vector: an operand of an instruction that is not component-wise (e.g. Dot).
  struct Goal {
    const Node* node = nullptr;
    std::vector<Component> value;
    uint32_t lane = 0;
    uint32_t width = 1;
    uint32_t instruction = kNone;  ///< Set only for the root, which is not looked up by id.
    uint32_t reader = 0;           ///< See MatchResult::readers.
  };

  /// @brief Solves all goals, the last one first, and adds their captures. After a
  /// failure `captures` may hold those of a partial match.
  bool Solve(std::vector<Goal> goals, Captures& captures) {
    while (!goals.empty()) {
      if (++goals_ > kMaxGoals) return false;
      Goal goal = std::move(goals.back());
      goals.pop_back();
      const Node& node = *goal.node;
      if (goal.value.size() > 1) {
        if (!MatchVector(goal, captures)) return false;
        continue;
      }
      if (goal.instruction == kNone) goal.value[0] = Trace(std::move(goal.value[0]));
      if (node.resource && WantsSampler(*node.resource) && !FollowSampler(goal.value[0])) return false;
      const Component& value = goal.value[0];
      if (!node.match_capture.empty() && !IsCaptured(node.match_capture, goal, captures)) return false;
      if (node.any_constant && !ctx_.program.ConstantValue(value)) return false;
      if (node.constant && !IsConstant(*node.constant, goal)) return false;
      if (node.resource && !IsResource(node, goal)) return false;
      if (node.variable && !IsInterface(node, goal)) return false;
      if (!node.capture.empty()) {
        captures[node.capture] = {value};
        readers_[node.capture] = goal.reader;
      }
      if (!node.alternatives.empty()) {
        // Solve the remaining goals together with each alternative: a later
        // match_capture may reject the captures of the first one that fits.
        return std::ranges::any_of(node.alternatives, [&](const Node& alternative) {
          Goal other = goal;
          other.node = &alternative;
          return SolveWith(goals, {std::move(other)}, captures);
        });
      }
      if (node.opcodes.empty()) continue;
      const uint32_t definition = goal.instruction != kNone ? goal.instruction : ctx_.program.FindDefinition(value.id);
      if (definition == kNone) return false;
      const Instruction& instruction = ctx_.program.Instructions()[definition];
      const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
      if (info == nullptr || !std::ranges::contains(node.opcodes, instruction.opcode)) return false;
      if (value.path.size() > (info->Is(InstructionInfo::kPair) ? 2U : 1U) || info->FirstOperand() + node.operands.size() > instruction.operands.size()) return false;
      if (node.result && (value.path.empty() || value.path[0] != *node.result)) return false;
      if (node.group_operation && instruction.operands[1] != static_cast<uint32_t>(*node.group_operation)) return false;
      std::vector<Goal> operands = MakeOperandGoals(node, goal, instruction, *info, false);
      const bool swaps = instruction.opcode == SpvOpVectorTimesScalar || info->Is(InstructionInfo::kSwaps);
      if (swaps && !node.operands.empty()) {
        return SolveWith(goals, std::move(operands), captures) || SolveWith(goals, MakeOperandGoals(node, goal, instruction, *info, true), captures);
      }
      std::ranges::move(operands, std::back_inserter(goals));
    }
    return true;
  }

  /// @brief Tries one choice (an alternative, an operand order) together with all
  /// remaining goals. Its captures are kept only when everything matches.
  bool SolveWith(std::vector<Goal> goals, std::vector<Goal> more, Captures& captures) {
    std::ranges::move(more, std::back_inserter(goals));
    Captures tried = captures;
    if (!Solve(std::move(goals), tried)) return false;
    captures = std::move(tried);
    return true;
  }

  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id, const std::vector<uint32_t>& calls) const {
    std::vector<Component> components = ctx_.program.ComponentsOf(id);
    for (Component& component : components) component.calls = calls;
    return components;
  }

  /// @brief Traces a component and records the values it passed at call boundaries as
  /// aliases, for emits that are placed in another function than the definition.
  Component Trace(Component component) {
    std::vector<Component> passed;
    component = ctx_.program.Trace(std::move(component), &passed);
    if (passed.empty()) return component;
    std::vector<Component>& aliases = ctx_.aliases[component];
    for (Component& alias : passed) {
      if (!std::ranges::contains(aliases, alias)) aliases.push_back(std::move(alias));
    }
    return component;
  }

  /// @brief Creates the goals for the operands of a matched instruction, in reverse
  /// order: Solve takes the last goal first, and a `match_capture` may name a capture of
  /// an earlier operand. `swapped` exchanges the first two operands.
  std::vector<Goal> MakeOperandGoals(const Node& node, const Goal& goal, const Instruction& instruction, const InstructionInfo& info, bool swapped) const {
    const std::vector<uint32_t>& path = goal.value[0].path;
    const uint32_t index = path.empty() ? 0 : path[0];
    // The reader of an image is the instruction that samples it, not the one that
    // combines it with a sampler or extracts it again.
    const bool passes_on = instruction.opcode == SpvOpSampledImage || instruction.opcode == SpvOpImage;
    std::vector<Goal> goals;
    for (size_t i = node.operands.size(); i-- > 0;) {
      const uint32_t id = instruction.operands[info.FirstOperand() + (swapped && i < 2 ? 1 - i : i)];
      Goal operand{.node = &node.operands[i], .value = {}, .lane = goal.lane, .width = goal.width, .reader = passes_on ? goal.reader : instruction.opcode};
      if (info.Is(InstructionInfo::kEach)) {
        operand.value = {ctx_.program.ComponentOf(id, index)};
        operand.value[0].calls = goal.value[0].calls;
      } else {
        operand.value = ComponentsOf(id, goal.value[0].calls);
        if (operand.value.size() > 1) operand.lane = 0;
      }
      goals.push_back(std::move(operand));
    }
    return goals;
  }

  /// @brief Matches a whole vector, one component at a time.
  bool MatchVector(const Goal& goal, Captures& captures) {
    std::vector<Captures> lanes;
    for (uint32_t i = 0; i < goal.value.size(); ++i) {
      Captures lane = captures;
      if (!Solve({{.node = goal.node, .value = {goal.value[i]}, .lane = i, .width = static_cast<uint32_t>(goal.value.size())}}, lane)) return false;
      std::erase_if(lane, [&](const auto& entry) { return captures.contains(entry.first); });
      lanes.push_back(std::move(lane));
    }
    return Combine(lanes, captures);
  }

  /// @brief Combines the captures of all lanes. Single components become a vector in
  /// lane order. A capture that is a whole vector already (below a Dot) has to be the
  /// same in every lane.
  static bool Combine(const std::vector<Captures>& lanes, Captures& captures) {
    for (const auto& [name, first] : lanes[0]) {
      std::vector<Component> value;
      for (const Captures& lane : lanes) {
        const auto found = lane.find(name);
        if (found == lane.end() || (first.size() > 1 && found->second != first)) return false;
        if (first.size() == 1) value.push_back(found->second[0]);
      }
      if (first.size() > 1) value = first;
      captures[name] = std::move(value);
    }
    return true;
  }

  /// @brief Whether the goal's value is the one captured under `name` by this match or
  /// an earlier step. Both are compared as traced values.
  bool IsCaptured(const std::string& name, const Goal& goal, const Captures& captures) const {
    const std::vector<Component>* captured = nullptr;
    if (const auto local = captures.find(name); local != captures.end()) {
      captured = &local->second;
    } else if (const auto earlier = ctx_.captures.find(name); earlier != ctx_.captures.end()) {
      captured = &earlier->second.components;
    }
    if (captured == nullptr || (captured->size() != 1 && captured->size() != goal.width)) return false;
    const Component wanted = ctx_.program.Trace((*captured)[captured->size() == 1 ? 0 : goal.lane]);
    return wanted == goal.value[0];
  }

  /// @brief Moves from an OpSampledImage to its sampler operand. Returns false for an
  /// OpImage: the image it extracts is used without a sampler.
  bool FollowSampler(Component& value) {
    const uint32_t definition = ctx_.program.FindDefinition(value.id);
    if (definition == kNone) return false;
    const Instruction& instruction = ctx_.program.Instructions()[definition];
    if (instruction.opcode == SpvOpImage) return false;
    if (instruction.opcode == SpvOpSampledImage) value = Trace({instruction.operands[1], {}, std::move(value.calls)});
    return true;
  }

  /// @brief Whether a descriptor has the class, kind, type and name a pattern requires.
  /// Cached, because the answer depends only on the variable and not on what is read.
  bool IsKind(const Node& node, uint32_t variable) {
    if (!HasKind(*node.resource)) return true;
    const auto [known, added] = kinds_.try_emplace({&node, variable}, false);
    if (added) known->second = CompareKind(node, variable);
    return known->second;
  }

  /// @brief Compares a descriptor with a pattern. A combined image sampler also matches
  /// as a Sampler, and a RawBuffer as a StructuredBuffer: SPIR-V declares
  /// ByteAddressBuffer and StructuredBuffer<uint> alike.
  [[nodiscard]] bool CompareKind(const Node& node, uint32_t variable) const {
    const ResourcePattern& pattern = *node.resource;
    const auto info = DescribeResource(ctx_.program, ctx_.program.Instructions()[ctx_.program.FindDefinition(variable)]);
    if (!info) return false;
    if (pattern.resource_class && info->resource_class != *pattern.resource_class && !(info->combined && *pattern.resource_class == ResourceClass::Sampler)) return false;
    if (pattern.resource_kind && info->kind != *pattern.resource_kind) {
      const bool sampler = info->combined && *pattern.resource_kind == ResourceKind::Sampler;
      const bool structured = info->kind == ResourceKind::RawBuffer && *pattern.resource_kind == ResourceKind::StructuredBuffer;
      if (!sampler && !structured) return false;
    }
    if (pattern.element_type && info->element_type != *pattern.element_type) return false;
    if (pattern.stride && info->stride != *pattern.stride) return false;
    std::vector<std::string> names = {ctx_.program.FindName(variable)};
    if (const Instruction* type = FindType(ctx_.program, info->type); type != nullptr && type->opcode == SpvOpTypeStruct) names.push_back(ctx_.program.FindName(type->id));
    std::erase(names, "");
    if (pattern.resource_name && !std::ranges::contains(names, *pattern.resource_name)) return false;
    return !pattern.resource_name_like || std::ranges::any_of(names, [&](const std::string& name) {
      try {
        return node.name_like && std::regex_search(name, *node.name_like);
      } catch (const std::regex_error&) {
        return false;  // The search exceeded the library's complexity limit.
      }
    });
  }

  bool IsResource(const Node& node, const Goal& goal) {
    const auto read = ctx_.program.FindResource(goal.value[0]);
    if (!read || read->set != node.resource->set.value_or(read->set) || read->binding != node.resource->binding.value_or(read->binding)) return false;
    if (!IsKind(node, read->variable)) return false;
    if (node.offsets.empty()) return true;
    if (node.offsets.size() != 1 && node.offsets.size() != goal.width) return false;
    return read->offset && *read->offset == node.offsets[node.offsets.size() == 1 ? 0 : goal.lane];
  }

  [[nodiscard]] bool IsInterface(const Node& node, const Goal& goal) const {
    const InterfacePattern& pattern = *node.variable;
    const auto part = FindInterface(ctx_.program, goal.value[0]);
    if (!part || part->output != node.output) return false;
    if (pattern.location && (!part->location || *pattern.location < *part->location || *pattern.location - *part->location >= part->locations)) return false;
    if (!pattern.built_in.empty() && part->built_in != pattern.built_in) return false;
    if (pattern.interp_mode && (!pixel_shader_ || part->interpolation != *pattern.interp_mode)) return false;
    if (pattern.components.empty()) return true;
    if (!part->component) return false;
    const auto number = [](char component) { return static_cast<uint32_t>(std::string_view("xyzw").find(component)); };
    if (!part->loaded) {
      return std::ranges::all_of(pattern.components, [&](char component) {
        return number(component) >= *part->component && number(component) - *part->component < part->components;
      });
    }
    if (pattern.components.size() != 1 && pattern.components.size() != goal.width) return false;
    return *part->component == number(pattern.components[pattern.components.size() == 1 ? 0 : goal.lane]);
  }

  bool IsConstant(const std::vector<double>& wanted, const Goal& goal) const {
    if (wanted.size() != 1 && wanted.size() != goal.width) return false;
    const Component& value = goal.value[0];
    const auto number = ctx_.program.ConstantValue(value);
    const auto shape = ctx_.program.ShapeOf(ctx_.program.TypeOf(value.id));
    return number && shape && SameConstant(ctx_.program.ScalarType(shape->scalar), *number, wanted[wanted.size() == 1 ? 0 : goal.lane]);
  }

  const MatchContext& ctx_;
  bool pixel_shader_ = false;
  uint32_t goals_ = 0;
  std::map<std::string, uint32_t> readers_;                 ///< Becomes MatchResult::readers of the current match.
  std::map<std::pair<const Node*, uint32_t>, bool> kinds_;  ///< Cache of IsKind(), by pattern and variable.
};

void CollectOpcodes(const Node& node, std::vector<uint32_t>& opcodes) {
  opcodes.insert(opcodes.end(), node.opcodes.begin(), node.opcodes.end());
  for (const Node& alternative : node.alternatives) opcodes.insert(opcodes.end(), alternative.opcodes.begin(), alternative.opcodes.end());
}

/// @brief Enumerates the call paths in which an instruction is matched. A function that
/// is called several times computes a separate value per call, and a pattern may depend
/// on what a particular call passes.
class Ways {
 public:
  explicit Ways(const MatchContext& ctx) : program_(ctx.program), output_(ctx.output) {
    if (output_ == nullptr) return;
    for (const auto& [value, merge] : output_->values) {
      auto& ways = by_value_[value.id];
      if (!std::ranges::contains(ways, value.calls)) ways.push_back(value.calls);
    }
  }

  /// @brief Calls `matches` with the call paths, until the instruction is covered. With
  /// `feeds` only the paths on which a value reaches the output are tried. Otherwise the
  /// empty path comes first: a pattern that matches without looking at the caller holds
  /// in any call and counts as one match. Only when that fails is each path tried.
  template <typename Matches>
  void ForEach(uint32_t instruction, const Matches& matches) {
    if (output_ != nullptr) {
      for (const auto& calls : by_value_[program_.Instructions()[instruction].id]) matches(calls);
      return;
    }
    while (instruction > function_end_ || instruction < function_begin_) NextFunction(instruction);
    if (ways_.size() == 1) {
      matches(ways_[0]);
    } else if (!matches({})) {
      for (const auto& calls : ways_) matches(calls);
    }
  }

 private:
  /// @brief Caches the call paths of the function that contains the instruction.
  void NextFunction(uint32_t instruction) {
    const auto instructions = program_.Instructions();
    function_begin_ = function_end_ = instruction;
    while (instructions[function_end_].opcode != SpvOpFunctionEnd) ++function_end_;
    ways_ = program_.CallsTo(instruction);
  }

  const ShaderProgram& program_;
  const OutputFlow* output_;
  std::unordered_map<uint32_t, std::vector<std::vector<uint32_t>>> by_value_;
  uint32_t function_begin_ = 0;
  uint32_t function_end_ = 0;
  std::vector<std::vector<uint32_t>> ways_;
};

}  // namespace

std::expected<std::vector<MatchResult>, std::string> CollectMatches(const InstructionPattern& pattern, const MatchContext& ctx) {
  const auto root = Resolve(pattern, ctx.variables);
  if (!root) return std::unexpected(root.error());
  std::vector<uint32_t> opcodes;
  CollectOpcodes(*root, opcodes);
  std::vector<MatchResult> matches;
  Matcher matcher(ctx);
  Ways ways(ctx);
  const auto instructions = ctx.program.Instructions();
  for (uint32_t i = 0; i < instructions.size(); ++i) {
    if (!std::ranges::contains(opcodes, instructions[i].opcode) || !ctx.program.IsReachable(i)) continue;
    matcher.StartBudget();
    ways.ForEach(i, [&](const std::vector<uint32_t>& calls) {
      MatchResult match;
      if (matcher.IsOverBudget() || !matcher.MatchRoot(*root, i, calls, match)) return false;
      matches.push_back(std::move(match));
      return true;
    });
    if (matcher.IsOverBudget()) return std::unexpected("the pattern has too many ways to match this module");
  }
  return matches;
}

std::optional<ResourceInfo> DescribeResource(const ShaderProgram& program, const Instruction& variable) {
  const uint32_t storage = variable.operands[0];
  const Instruction* type = program.FindDescriptorType(variable);
  if (type == nullptr) return std::nullopt;
  ResourceInfo info{.type = type->id};
  if (storage == SpvStorageClassUniformConstant) {
    if (type->opcode == SpvOpTypeSampler) {
      info.resource_class = ResourceClass::Sampler;
      info.kind = ResourceKind::Sampler;
      return info;
    }
    if (type->opcode == SpvOpTypeSampledImage) {
      info.combined = true;
      type = FindType(program, type->operands[0]);
    }
    if (type == nullptr || type->opcode != SpvOpTypeImage) return std::nullopt;
    if (type->operands[1] == SpvDimBuffer) info.combined = false;  // GLSL's samplerBuffer is declared as a sampled image, but has no sampler.
    const bool arrayed = type->operands[3] != 0;
    const bool multisampled = type->operands[4] != 0;
    info.element_type = program.ScalarType(type->operands[0]);
    info.format = type->operands[6];
    // An input attachment also has Sampled = 2, like a storage image, but is
    // read-only.
    if (type->operands[5] == 2 && type->operands[1] != SpvDimSubpassData) info.resource_class = ResourceClass::UAV;
    switch (type->operands[1]) {
      case SpvDim1D:
        info.kind = arrayed ? ResourceKind::Texture1DArray : ResourceKind::Texture1D;
        break;
      case SpvDim2D:
        if (multisampled) {
          info.kind = arrayed ? ResourceKind::Texture2DMSArray : ResourceKind::Texture2DMS;
        } else {
          info.kind = arrayed ? ResourceKind::Texture2DArray : ResourceKind::Texture2D;
        }
        break;
      case SpvDim3D:
        info.kind = ResourceKind::Texture3D;
        break;
      case SpvDimCube:
        info.kind = arrayed ? ResourceKind::TextureCubeArray : ResourceKind::TextureCube;
        break;
      case SpvDimBuffer:
        info.kind = ResourceKind::TypedBuffer;
        break;
      default:
        break;
    }
    return info;
  }
  if ((storage != SpvStorageClassUniform && storage != SpvStorageClassStorageBuffer) || type->opcode != SpvOpTypeStruct) return std::nullopt;
  // Before SPIR-V 1.3 a storage buffer was declared in the Uniform storage class,
  // with a BufferBlock decoration on its structure.
  if (storage == SpvStorageClassUniform && !program.FindDecoration(type->id, SpvDecorationBufferBlock)) {
    info.resource_class = ResourceClass::CBuffer;
    info.kind = ResourceKind::CBuffer;
    return info;
  }
  const auto members = std::views::iota(0U, static_cast<uint32_t>(type->operands.size()));
  const bool read_only = program.FindDecoration(variable.id, SpvDecorationNonWritable) || (!members.empty() && std::ranges::all_of(members, [&](uint32_t member) { return program.FindDecoration(type->id, SpvDecorationNonWritable, member).has_value(); }));
  info.resource_class = read_only ? ResourceClass::SRV : ResourceClass::UAV;
  info.kind = ResourceKind::StructuredBuffer;
  const Instruction* array = members.size() == 1 ? FindType(program, type->operands[0]) : nullptr;
  if (!IsArray(array)) return info;
  info.stride = program.FindDecoration(array->id, SpvDecorationArrayStride);
  if (program.ScalarType(array->operands[0]) == ComponentType::U32 && info.stride == 4U) info.kind = ResourceKind::RawBuffer;
  return info;
}

std::optional<InterfacePart> FindInterface(const ShaderProgram& program, const Component& component) {
  const auto place = program.FindVariable(component);
  if (!place) return std::nullopt;
  const Instruction& variable = program.Instructions()[program.FindDefinition(place->variable)];
  if (variable.operands[0] != SpvStorageClassInput && variable.operands[0] != SpvStorageClassOutput) return std::nullopt;
  const Instruction* type = FindType(program, variable.type);
  if (type == nullptr || type->opcode != SpvOpTypePointer) return std::nullopt;

  uint32_t type_id = type->operands[1];
  std::vector<uint32_t> path = place->path;
  // Whether `path` leads all the way to the value. Decorations and locations past a
  // dynamic index cannot be resolved.
  bool known = place->exact;
  type = FindType(program, type_id);
  if (IsArray(type) && HasVertices(program, variable)) {
    type_id = type->operands[0];
    if (!path.empty()) {
      path.erase(path.begin());
    } else {
      known |= type_id == place->type;  // Only the vertex index is dynamic.
    }
  }
  if (known) path.insert(path.end(), place->inside.begin(), place->inside.end());

  InterfacePart part{.variable = variable.id, .output = variable.operands[0] == SpvStorageClassOutput, .loaded = place->loaded};
  auto built_in = program.FindDecoration(variable.id, SpvDecorationBuiltIn);
  auto location = program.FindDecoration(variable.id, SpvDecorationLocation);
  uint32_t number = program.FindDecoration(variable.id, SpvDecorationComponent).value_or(0);
  bool flat = false;
  bool no_perspective = false;
  bool centroid = false;
  bool sample = false;
  const auto add_interpolation = [&](uint32_t id, uint32_t member) {
    flat |= program.FindDecoration(id, SpvDecorationFlat, member).has_value();
    no_perspective |= program.FindDecoration(id, SpvDecorationNoPerspective, member).has_value();
    centroid |= program.FindDecoration(id, SpvDecorationCentroid, member).has_value();
    sample |= program.FindDecoration(id, SpvDecorationSample, member).has_value();
  };
  add_interpolation(variable.id, kNone);
  uint32_t budget = kMaxTypes;
  for (const uint32_t index : path) {
    type = FindType(program, type_id);
    if (type == nullptr) return std::nullopt;
    switch (type->opcode) {
      case SpvOpTypeStruct:
        if (index >= type->operands.size()) return std::nullopt;
        if (!built_in) built_in = program.FindDecoration(type_id, SpvDecorationBuiltIn, index);
        add_interpolation(type_id, index);
        // A block has its location on the variable or on each member. In the first
        // case the members take consecutive locations.
        if (const auto own = program.FindDecoration(type_id, SpvDecorationLocation, index)) {
          location = own;
          number = program.FindDecoration(type_id, SpvDecorationComponent, index).value_or(0);
        } else if (location) {
          for (const uint32_t member : type->operands.first(index)) *location += CountLocations(program, member, budget);
        }
        break;
      case SpvOpTypeMatrix:
      case SpvOpTypeArray:
        if (location) *location += index * CountLocations(program, type->operands[0], budget);
        if (built_in) number = index;  // E.g. an element of ClipDistance.
        break;
      case SpvOpTypeVector:
        number = (built_in ? 0 : number) + (index * WidthOf(program, type->operands[0]));
        break;
      default:
        return std::nullopt;
    }
    type_id = program.TypeAt(type_id, {&index, 1});
  }
  if (built_in) part.built_in = SpvBuiltInToString(static_cast<SpvBuiltIn>(*built_in));
  part.locations = CountLocations(program, type_id, budget);
  // The second source of dual-source blending (Index 1) shares the location of the
  // first. Behind a dynamic index the location is known only if the value fits in one.
  if (built_in || program.FindDecoration(variable.id, SpvDecorationIndex).value_or(0) != 0 || (!known && part.locations != 1)) location.reset();
  if (known) {
    if (location) *location += number / 4;  // A 64-bit vector continues in the next location.
    part.component = location ? number % 4 : number;
  }
  part.location = location;
  for (type = FindType(program, type_id); budget > 0 && type != nullptr && (IsArray(type) || type->opcode == SpvOpTypeMatrix); --budget) {
    type_id = type->operands[0];
    type = FindType(program, type_id);
  }
  const auto shape = program.ShapeOf(type_id);
  part.components = shape ? shape->count * WidthOf(program, shape->scalar) : 4;
  if (part.output || (!location && !built_in)) return part;
  if (built_in) {
    // The interpolation D3D declares for the corresponding system value, unless the
    // module decorates the built-in with another one.
    switch (*built_in) {
      case SpvBuiltInFragCoord:
        no_perspective = true;
        break;
      case SpvBuiltInPrimitiveId:
      case SpvBuiltInFrontFacing:
      case SpvBuiltInSampleId:
      case SpvBuiltInLayer:
      case SpvBuiltInViewportIndex:
        flat = true;
        break;
      case SpvBuiltInClipDistance:
      case SpvBuiltInCullDistance:
        break;
      default:
        return part;
    }
  }
  using enum dxp::InterpolationMode;
  if (flat) {
    part.interpolation = Constant;
  } else if (no_perspective) {
    part.interpolation = sample ? LinearNoperspectiveSample : centroid ? LinearNoperspectiveCentroid
                                                                       : LinearNoperspective;
  } else {
    part.interpolation = sample ? LinearSample : centroid ? LinearCentroid
                                                          : Linear;
  }
  return part;
}

std::expected<void, std::string> ValidateMatchResource(const ResourcePattern& pattern) {
  if (pattern.resource_class == ResourceClass::Invalid) return std::unexpected("resource_class is SRV, UAV, CBuffer or Sampler");
  const ResourceKind kind = pattern.resource_kind.value_or(ResourceKind::Texture2D);
  const bool image = kind >= ResourceKind::Texture1D && kind <= ResourceKind::TypedBuffer;
  if (!image && kind != ResourceKind::RawBuffer && kind != ResourceKind::StructuredBuffer && kind != ResourceKind::CBuffer && kind != ResourceKind::Sampler) {
    return std::unexpected("resource_kind is one that SPIR-V recipes don't know");
  }
  if (pattern.element_type) {
    using enum dxp::ComponentType;
    if (!std::ranges::contains(std::initializer_list<dxp::ComponentType>{F32, U32, I32, U64, I64}, *pattern.element_type)) return std::unexpected("element_type must be F32, U32, I32, U64 or I64");
    if (!image) return std::unexpected("only a texture or a TypedBuffer has an element_type");
  }
  if (pattern.stride && pattern.resource_kind && kind != ResourceKind::StructuredBuffer) return std::unexpected("only a StructuredBuffer has a stride");
  if (pattern.resource_name && pattern.resource_name->empty()) return std::unexpected("resource_name is empty");
  if (pattern.resource_name_like && (pattern.resource_name_like->empty() || !CompileRegex(*pattern.resource_name_like))) {
    return std::unexpected(std::format("resource_name_like '{}' isn't a regular expression", *pattern.resource_name_like));
  }
  return {};
}

std::expected<void, std::string> ValidateMatchInterface(const InterfacePattern& pattern) {
  if (pattern.location && !pattern.built_in.empty()) return std::unexpected("an input or output has either a location or a built_in");
  if (!pattern.built_in.empty()) {
    const bool known = pattern.built_in != "Unknown" && std::ranges::any_of(std::views::iota(0U, kBuiltInsEnd), [&](uint32_t number) { return pattern.built_in == SpvBuiltInToString(static_cast<SpvBuiltIn>(number)); });
    if (!known) return std::unexpected(std::format("unknown built_in '{}' (names are the specification's, like FragCoord)", pattern.built_in));
  }
  if (pattern.interp_mode == dxp::InterpolationMode::Undefined || pattern.interp_mode == dxp::InterpolationMode::Invalid) return std::unexpected("interp_mode is constant or one of the linear ones");
  if (pattern.components.size() > 4 || pattern.components.find_first_not_of("xyzw") != std::string::npos) return std::unexpected("components are 1 to 4 of xyzw");
  return {};
}

std::expected<void, std::string> ValidateMatchOpcode(std::string_view op, size_t operands, bool captured, bool root, bool grouped) {
  size_t most = 0;
  const InstructionInfo* info = FindInstructionInfo(op);
  if (grouped && (info == nullptr || !info->HasGroupOperation())) return std::unexpected(std::format("'{}' has no group_operation", op));
  if (op == "constant") {
    if (root) return std::unexpected("a rule can't match just a constant");
  } else if (const Group* group = FindGroup(op)) {
    most = group->operands;
  } else {
    if (info == nullptr) return std::unexpected(std::format("unknown opcode '{}' (names are SPIR-V's without \"Op\", functions are \"GLSL.<Name>\")", op));
    if (IsFollowed(info->opcode)) {
      return std::unexpected(std::format("'{}' can't be matched: values are followed through it, so match what is behind it", op));
    }
    if ((!root || captured) && !info->operands.contains('r')) return std::unexpected(std::format("'{}' has no value to match or capture", op));
    most = CountOperands(*info);
  }
  if (operands > most) return std::unexpected(std::format("'{}' has {} operands that can be matched, not {}", op, most, operands));
  return {};
}

}  // namespace dxp::spirv::step::common
