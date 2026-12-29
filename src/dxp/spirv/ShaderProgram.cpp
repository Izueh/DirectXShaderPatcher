#include "dxp/spirv/ShaderProgram.hpp"

#include <DirectXPackedVector.h>
#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <utility>

#include "dxp/spirv/InstructionInfo.hpp"

namespace dxp::spirv {
namespace {

constexpr size_t kHeaderWords = 5;
constexpr size_t kBoundWord = 3;
// The specification's minimum limit for the id bound ("Universal Limits"). This
// limit and the ones below keep a malformed module from exhausting memory or
// time. Real shaders stay far below them.
constexpr uint32_t kMaxBound = 0x3FFFFF;
constexpr uint32_t kMaxBlocks = 0xFFFF;  // Per function.
constexpr uint64_t kMaxBlocksVisited = 50'000'000;
constexpr uint32_t kMaxHops = 4096;
constexpr size_t kMaxDepth = 255;  // Structure nesting depth, from the same table.
constexpr size_t kMaxCalls = 32;   // Call depth. Shaders cannot recurse, but a malformed module can.
constexpr size_t kMaxWays = 256;   // Call paths from the entry points to one function.

constexpr std::array<uint32_t, 4> kGlslName = {0x4C534C47, 0x6474732E, 0x3035342E, 0};  // "GLSL.std.450"

/// @brief Whether the instruction only names or decorates other ids. Such a
/// reference is not a use: it does not keep an otherwise unused value alive.
bool IsAnnotation(uint32_t opcode) {
  switch (opcode) {
    case SpvOpName:
    case SpvOpMemberName:
    case SpvOpDecorate:
    case SpvOpMemberDecorate:
    case SpvOpGroupDecorate:
    case SpvOpGroupMemberDecorate:
    case SpvOpDecorateId:
    case SpvOpDecorateString:
    case SpvOpMemberDecorateString:
      return true;
    default:
      return false;
  }
}

/// @brief Whether the instruction belongs between OpMemoryModel and the
/// annotations in the module layout. OpName and OpMemberName are left out.
bool IsPreamble(uint32_t opcode) {
  switch (opcode) {
    case SpvOpEntryPoint:
    case SpvOpExecutionMode:
    case SpvOpExecutionModeId:
    case SpvOpString:
    case SpvOpSourceExtension:
    case SpvOpSource:
    case SpvOpSourceContinued:
      return true;
    default:
      return false;
  }
}

/// @brief Calls `use` with the index of each operand that is an id. Returns
/// false for an instruction that is not in the table.
template <typename Use>
bool ForEachId(const Instruction& instruction, const Use& use) {
  const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
  if (info == nullptr) return false;
  std::string_view kinds = info->operands;
  while (kinds.starts_with('t') || kinds.starts_with('r')) kinds.remove_prefix(1);
  for (uint32_t i = 0; i < instruction.operands.size() && !kinds.empty(); ++i) {
    if (kinds[0] == 'i') use(i);
    if (kinds.size() > 1 && kinds[1] == '*') continue;
    kinds.remove_prefix(kinds.size() > 1 && kinds[1] == '?' ? 2 : 1);
  }
  return true;
}

/// @brief Counts the mandatory words of an InstructionInfo::operands string.
size_t MinimumWords(std::string_view kinds) {
  size_t count = 0;
  for (size_t i = 0; i < kinds.size(); ++i) {
    const bool optional = i + 1 < kinds.size() && (kinds[i + 1] == '?' || kinds[i + 1] == '*');
    if (kinds[i] != '?' && kinds[i] != '*' && !optional) ++count;
  }
  return count;
}

/// @brief Capabilities of graphics and compute shaders that implicitly declare
/// another one, as {declared, implied}. The table need not be complete: without
/// an entry the implied capability is declared explicitly, which is also valid.
constexpr std::pair<uint32_t, uint32_t> kBroughtAlong[] = {
    {SpvCapabilityShader, SpvCapabilityMatrix},
    {SpvCapabilityInt64Atomics, SpvCapabilityInt64},
    {SpvCapabilityTessellationPointSize, SpvCapabilityTessellation},
    {SpvCapabilityGeometryPointSize, SpvCapabilityGeometry},
    {SpvCapabilityImageCubeArray, SpvCapabilitySampledCubeArray},
    {SpvCapabilityImage1D, SpvCapabilitySampled1D},
    {SpvCapabilityImageBuffer, SpvCapabilitySampledBuffer},
    {SpvCapabilityGeometryStreams, SpvCapabilityGeometry},
    {SpvCapabilityMultiViewport, SpvCapabilityGeometry},
    {SpvCapabilityUniformAndStorageBuffer16BitAccess, SpvCapabilityStorageBuffer16BitAccess},
    {SpvCapabilityVariablePointers, SpvCapabilityVariablePointersStorageBuffer},
    {SpvCapabilityUniformAndStorageBuffer8BitAccess, SpvCapabilityStorageBuffer8BitAccess},
    {SpvCapabilityShaderViewportIndexLayerEXT, SpvCapabilityMultiViewport},
    {SpvCapabilityInputAttachmentArrayDynamicIndexing, SpvCapabilityInputAttachment},
    {SpvCapabilityUniformTexelBufferArrayDynamicIndexing, SpvCapabilitySampledBuffer},
    {SpvCapabilityStorageTexelBufferArrayDynamicIndexing, SpvCapabilityImageBuffer},
    {SpvCapabilityUniformTexelBufferArrayNonUniformIndexing, SpvCapabilitySampledBuffer},
    {SpvCapabilityStorageTexelBufferArrayNonUniformIndexing, SpvCapabilityImageBuffer},
};

void AddWithBroughtAlong(uint32_t capability, std::unordered_set<uint32_t>& capabilities) {
  if (!capabilities.insert(capability).second) return;
  for (const auto& [declared, brought] : kBroughtAlong) {
    if (declared == capability) AddWithBroughtAlong(brought, capabilities);
  }
}

/// @brief Appends a literal string: null-terminated and zero-padded to a full word.
void AppendText(std::vector<uint32_t>& operands, std::string_view text) {
  const size_t begin = operands.size();
  operands.resize(begin + (text.size() / sizeof(uint32_t)) + 1);
  std::memcpy(&operands[begin], text.data(), text.size());
}

std::string ReadText(std::span<const uint32_t> operands) {
  const std::string text(reinterpret_cast<const char*>(operands.data()), operands.size_bytes());
  return text.substr(0, text.find('\0'));
}

bool StartsWith(std::span<const uint32_t> path, std::span<const uint32_t> start) {
  return path.size() >= start.size() && std::ranges::equal(path.first(start.size()), start);
}

std::vector<uint32_t> Join(std::span<const uint32_t> first, std::span<const uint32_t> second) {
  std::vector<uint32_t> joined(first.begin(), first.end());
  joined.insert(joined.end(), second.begin(), second.end());
  return joined;
}

std::vector<uint32_t> RestOf(std::span<const uint32_t> path, size_t from) {
  const auto rest = path.subspan(from);
  return {rest.begin(), rest.end()};
}

}  // namespace

bool IsTerminator(uint32_t opcode) {
  return (opcode >= SpvOpBranch && opcode <= SpvOpUnreachable) || opcode == SpvOpTerminateInvocation || opcode == SpvOpIgnoreIntersectionKHR || opcode == SpvOpTerminateRayKHR || opcode == SpvOpEmitMeshTasksEXT;
}

std::expected<ShaderProgram, std::string> ShaderProgram::FromBytes(std::span<const uint8_t> bytes) {
  std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
  if (!words.empty()) std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));
  if (words.size() < kHeaderWords || words[0] != SpvMagicNumber) return std::unexpected("not a SPIR-V module");
  if (bytes.size() % sizeof(uint32_t) != 0) return std::unexpected("the SPIR-V module is cut short: its size isn't a multiple of 4");

  ShaderProgram program;
  program.bound_ = words[kBoundWord];
  if (program.bound_ > kMaxBound) {
    return std::unexpected(std::format("the module's id bound ({}) is over the limit of {}", program.bound_, kMaxBound));
  }
  program.header_.assign(words.begin(), words.begin() + kHeaderWords);
  const std::span<const uint32_t> code = program.Keep(std::move(words));
  std::unordered_set<uint32_t> libraries;
  for (size_t at = kHeaderWords; at < code.size();) {
    const size_t word_count = code[at] >> SpvWordCountShift;
    if (word_count == 0 || word_count > code.size() - at) {
      return std::unexpected(std::format("the module is cut short in the instruction at word {}", at));
    }
    Instruction instruction = {.opcode = code[at] & SpvOpCodeMask, .operands = code.subspan(at + 1, word_count - 1)};
    const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
    if (info != nullptr) {
      if (instruction.operands.size() < MinimumWords(info->operands)) {
        return std::unexpected(std::format("the Op{} at word {} is too short", info->name, at));
      }
      const bool typed = info->operands.starts_with('t');
      const bool has_result = info->operands.substr(typed ? 1 : 0).starts_with('r');
      if (typed) instruction.type = instruction.operands[0];
      if (has_result) instruction.id = instruction.operands[typed ? 1 : 0];
      if ((typed && instruction.type == 0) || (has_result && instruction.id == 0)) {
        return std::unexpected(std::format("the Op{} at word {} has the id 0", info->name, at));
      }
      instruction.operands = instruction.operands.subspan((typed ? 1 : 0) + (has_result ? 1 : 0));
    }
    if (instruction.opcode == SpvOpExtInst && libraries.contains(instruction.operands[0])) {
      const uint32_t function = instruction.operands[1];
      if (const InstructionInfo* glsl = function < kGlsl ? FindInstructionInfo(kGlsl | function) : nullptr) {
        if (instruction.operands.size() < MinimumWords(glsl->operands)) {
          return std::unexpected(std::format("the {} at word {} is too short", glsl->name, at));
        }
        instruction.opcode = glsl->opcode;
        instruction.operands = instruction.operands.subspan(2);
      }
    }
    if (instruction.opcode == SpvOpExtInstImport && std::ranges::equal(instruction.operands, kGlslName)) {
      libraries.insert(instruction.id);
      if (program.library_ == 0) program.library_ = instruction.id;
    }
    program.instructions_.push_back(instruction);
    at += word_count;
  }
  if (auto indexed = program.Index(); !indexed) return std::unexpected(std::move(indexed.error()));
  return program;
}

std::expected<void, std::string> ShaderProgram::Index() {
  definitions_.assign(bound_, kNone);
  declared_.clear();
  names_.clear();
  decorations_.clear();
  capabilities_.clear();
  extensions_.clear();
  capabilities_end_ = extensions_end_ = kNone;
  memory_model_ = first_function_ = names_end_ = decorations_end_ = kNone;
  for (uint32_t i = 0; i < instructions_.size(); ++i) {
    const Instruction& instruction = instructions_[i];
    if (capabilities_end_ == kNone && instruction.opcode != SpvOpCapability) capabilities_end_ = i;
    if (extensions_end_ == kNone && instruction.opcode != SpvOpCapability && instruction.opcode != SpvOpExtension) extensions_end_ = i;
    const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
    if (!info) continue;
    if (instruction.opcode == SpvOpCapability) AddWithBroughtAlong(instruction.operands[0], capabilities_);
    if (instruction.opcode == SpvOpExtension) extensions_.insert(ReadText(instruction.operands));
    bool in_bounds = instruction.type < bound_ && instruction.id < bound_;
    if (info->operands.starts_with('t') || info->operands.starts_with('r')) in_bounds &= instruction.id != 0;
    ForEachId(instruction, [&](uint32_t operand) { in_bounds &= instruction.operands[operand] != 0 && instruction.operands[operand] < bound_; });
    if (!in_bounds)
      return std::unexpected(std::format("an Op{} has an id outside the module's bound", info->name));
    if (instruction.opcode == SpvOpName) names_.try_emplace(instruction.operands[0], i);
    if (instruction.opcode == SpvOpMemoryModel) memory_model_ = i;
    if (instruction.opcode == SpvOpFunction && first_function_ == kNone) first_function_ = i;
    if (memory_model_ != kNone && i > memory_model_) {
      const bool name = instruction.opcode == SpvOpName || instruction.opcode == SpvOpMemberName;
      if (names_end_ == kNone && !name && !IsPreamble(instruction.opcode)) names_end_ = i;
      const bool decoration = instruction.opcode == SpvOpModuleProcessed || instruction.opcode == SpvOpDecorationGroup || IsAnnotation(instruction.opcode);
      if (names_end_ != kNone && decorations_end_ == kNone && !decoration) decorations_end_ = i;
    }
    // The table has the decoration and its optional parameters as one `l*`, so
    // MinimumWords does not cover the decoration itself.
    if ((instruction.opcode == SpvOpDecorate && instruction.operands.size() < 2) || (instruction.opcode == SpvOpMemberDecorate && instruction.operands.size() < 3)) {
      return std::unexpected(std::format("an Op{} is too short", info->name));
    }
    if (instruction.opcode == SpvOpDecorate) {
      decorations_[{instruction.operands[0], kNone, instruction.operands[1]}] = instruction.operands.size() > 2 ? instruction.operands[2] : 0;
    } else if (instruction.opcode == SpvOpMemberDecorate) {
      decorations_[{instruction.operands[0], instruction.operands[1], instruction.operands[2]}] = instruction.operands.size() > 3 ? instruction.operands[3] : 0;
    }
    if (instruction.id == 0) continue;
    if (definitions_[instruction.id] != kNone)
      return std::unexpected(std::format("the id {} is defined twice", instruction.id));
    definitions_[instruction.id] = i;
    // Aggregate types can be declared several times with the same operands but
    // different decorations, so they are never reused. Other types and constants are.
    if (first_function_ == kNone && instruction.opcode >= SpvOpTypeVoid && instruction.opcode <= SpvOpConstantComposite && instruction.opcode != SpvOpTypeStruct && instruction.opcode != SpvOpTypeArray && instruction.opcode != SpvOpTypeRuntimeArray) {
      const std::array<uint32_t, 2> key = {instruction.opcode, instruction.type};
      declared_.try_emplace(Join(key, instruction.operands), instruction.id);
    }
  }
  if (memory_model_ == kNone || first_function_ == kNone || first_function_ < memory_model_)
    return std::unexpected("the module has no memory model or no function");
  if (std::expected<void, std::string> indexed = IndexBlocks(); !indexed) return indexed;
  for (const Function& function : functions_) IndexDominators(function);
  for (const Block& block : blocks_) {
    if (block.order == kNone) continue;
    if (instructions_[block.end].opcode == SpvOpReturnValue) functions_[block.function].returns.push_back(block.end);
    for (const uint32_t call : block.calls) {
      const auto called = function_of_.find(instructions_[call].operands[0]);
      if (called == function_of_.end()) return std::unexpected("a call names something that isn't a function");
      functions_[called->second].callers.push_back(call);
    }
  }
  IndexVariables();
  return {};
}

std::expected<void, std::string> ShaderProgram::IndexBlocks() {
  blocks_.clear();
  functions_.clear();
  function_of_.clear();
  block_of_.assign(instructions_.size(), kNone);
  std::unordered_set<uint32_t> entry_points;
  bool in_function = false, in_block = false;
  for (uint32_t i = 0; i < instructions_.size(); ++i) {
    const Instruction& instruction = instructions_[i];
    if (instruction.opcode == SpvOpEntryPoint) entry_points.insert(instruction.operands[1]);
    if (i < first_function_) continue;
    if (instruction.opcode == SpvOpFunction) {
      if (in_function) return std::unexpected("a function has no end");
      in_function = true;
      functions_.push_back({.first_block = static_cast<uint32_t>(blocks_.size()), .end_block = static_cast<uint32_t>(blocks_.size()), .entry_point = entry_points.contains(instruction.id)});
      function_of_[instruction.id] = static_cast<uint32_t>(functions_.size() - 1);
      continue;
    }
    if (instruction.opcode == SpvOpFunctionParameter) {
      if (!in_function || in_block) return std::unexpected("a parameter has no function");
      functions_.back().parameters.push_back(instruction.id);
      function_of_[instruction.id] = static_cast<uint32_t>(functions_.size() - 1);
    }
    if (instruction.opcode == SpvOpLabel) {
      if (!in_function || in_block) return std::unexpected("a block has no end or no function");
      if (blocks_.size() - functions_.back().first_block >= kMaxBlocks)
        return std::unexpected(std::format("a function has more than {} blocks", kMaxBlocks));
      in_block = true;
      blocks_.push_back({.function = static_cast<uint32_t>(functions_.size() - 1), .begin = i});
      functions_.back().end_block = static_cast<uint32_t>(blocks_.size());
    }
    if (instruction.opcode == SpvOpFunctionEnd) {
      if (!in_function || in_block) return std::unexpected("a block has no end or no function");
      in_function = false;
      continue;
    }
    if (!in_block) continue;
    block_of_[i] = static_cast<uint32_t>(blocks_.size() - 1);
    if (instruction.opcode == SpvOpFunctionCall) blocks_.back().calls.push_back(i);
    if (instruction.opcode == SpvOpDemoteToHelperInvocation && blocks_.back().demote == kNone) blocks_.back().demote = i;
    if (IsTerminator(instruction.opcode)) {
      blocks_.back().end = i;
      in_block = false;
    }
  }
  if (in_function) return std::unexpected("the module is cut short: its last function has no end");

  for (uint32_t i = 0; i < blocks_.size(); ++i) {
    const Instruction& last = instructions_[blocks_[i].end];
    std::vector<uint32_t> targets;
    if (last.opcode == SpvOpBranch)
      targets = {last.operands[0]};
    else if (last.opcode == SpvOpBranchConditional)
      targets = {last.operands[1], last.operands[2]};
    else if (last.opcode == SpvOpSwitch) {
      targets = {last.operands[1]};
      const ComponentType selector = ScalarType(TypeOf(last.operands[0]));
      const size_t literal = selector == ComponentType::I64 || selector == ComponentType::U64 ? 2 : 1;
      for (size_t at = 2 + literal; at < last.operands.size(); at += literal + 1) targets.push_back(last.operands[at]);
    }
    std::ranges::sort(targets);
    targets.erase(std::ranges::unique(targets).begin(), targets.end());
    for (const uint32_t target : targets) {
      const uint32_t label = FindDefinition(target);
      const uint32_t block = label != kNone && instructions_[label].opcode == SpvOpLabel ? block_of_[label] : kNone;
      if (block == kNone || blocks_[block].function != blocks_[i].function)
        return std::unexpected("a branch goes to something that isn't a block of its function");
      blocks_[i].successors.push_back(block);
      blocks_[block].predecessors.push_back(i);
    }
  }
  return {};
}

// Implements Cooper, Harvey and Kennedy's "A Simple, Fast Dominance Algorithm".
void ShaderProgram::IndexDominators(const Function& function) {
  if (function.first_block == function.end_block) return;
  std::vector<uint32_t> postorder;
  std::vector<bool> seen(function.end_block - function.first_block);
  std::vector<std::pair<uint32_t, size_t>> stack = {{function.first_block, 0}};
  seen[0] = true;
  while (!stack.empty()) {
    auto& [block, next] = stack.back();
    if (next == blocks_[block].successors.size()) {
      postorder.push_back(block);
      stack.pop_back();
      continue;
    }
    const uint32_t successor = blocks_[block].successors[next++];
    if (seen[successor - function.first_block]) continue;
    seen[successor - function.first_block] = true;
    stack.push_back({successor, 0});
  }
  std::ranges::reverse(postorder);
  for (uint32_t i = 0; i < postorder.size(); ++i) blocks_[postorder[i]].order = i;
  blocks_[function.first_block].dominator = function.first_block;
  for (bool changed = true; changed;) {
    changed = false;
    for (const uint32_t block : std::span(postorder).subspan(1)) {
      uint32_t dominator = kNone;
      for (uint32_t other : blocks_[block].predecessors) {
        if (blocks_[other].dominator == kNone) continue;
        if (dominator == kNone) {
          dominator = other;
          continue;
        }
        while (other != dominator) {
          uint32_t& later = blocks_[other].order > blocks_[dominator].order ? other : dominator;
          later = blocks_[later].dominator;
        }
      }
      changed |= std::exchange(blocks_[block].dominator, dominator) != dominator;
    }
  }
}

void ShaderProgram::IndexVariables() {
  variables_.clear();
  pointers_.clear();
  bool shared_outputs = false;  // Other invocations can write the outputs at any time.
  for (uint32_t i = 0; i < instructions_.size(); ++i) {
    const Instruction& instruction = instructions_[i];
    const uint32_t block = block_of_[i];
    if (instruction.opcode == SpvOpEntryPoint) {
      const uint32_t model = instruction.operands[0];
      shared_outputs |= model == SpvExecutionModelTessellationControl || model == SpvExecutionModelMeshEXT || model == SpvExecutionModelMeshNV;
    }
    if (instruction.opcode == SpvOpVariable) {
      variables_[instruction.id] = {.storage = instruction.operands[0], .initialized = instruction.operands.size() > 1};
      pointers_[instruction.id] = {.variable = instruction.id};
      continue;
    }
    if (instruction.opcode == SpvOpFunctionParameter) {
      const Instruction* type = FindType(instruction.type);
      if (type == nullptr || type->opcode != SpvOpTypePointer) continue;
      // Outside of the Function storage class the pointee can also be written
      // directly by any function, not only through this parameter.
      const uint32_t storage = type->operands[0];
      variables_[instruction.id] = {.storage = storage, .parameter = true, .escaped = storage != SpvStorageClassFunction};
      pointers_[instruction.id] = {.variable = instruction.id};
      continue;
    }
    if (block == kNone) continue;
    const auto find = [&](size_t operand) -> const Place* {
      const auto it = operand < instruction.operands.size() ? pointers_.find(instruction.operands[operand]) : pointers_.end();
      return it != pointers_.end() ? &it->second : nullptr;
    };
    const auto add_write = [&](const Place& place, bool store) {
      Variable& variable = variables_[place.variable];
      const uint32_t function = blocks_[block].function;
      variable.writer = variable.writer == kNone || variable.writer == function ? function : kMany;
      variable.writes[block].push_back({i, store, place});
    };
    const auto escape = [&](size_t operand) {
      if (const Place* place = find(operand)) variables_[place->variable].escaped = true;
    };
    switch (instruction.opcode) {
      case SpvOpLoad:
        if (instruction.operands.size() > 1 && instruction.operands[1] & SpvMemoryAccessVolatileMask) escape(0);
        break;
      case SpvOpStore:
        if (instruction.operands.size() > 2 && instruction.operands[2] & SpvMemoryAccessVolatileMask) escape(0);
        escape(1);
        if (const Place* place = find(0)) add_write(*place, true);
        break;
      case SpvOpAccessChain:
      case SpvOpInBoundsAccessChain:
      case SpvOpCopyObject:
        if (const Place* base = find(0)) {
          Place place = *base;
          for (const uint32_t index : instruction.operands.subspan(1)) {
            // Only accept constants declared in the module: tracing a value defined
            // in a function can go through a load, and variables_ is still incomplete.
            const uint32_t definition = FindDefinition(index);
            const bool constant_index = definition != kNone && definition < first_function_;
            const std::optional<double> constant = constant_index ? ConstantValue({index}) : std::nullopt;
            place.exact = constant && *constant >= 0.0 && *constant < static_cast<double>(kNone);
            if (!place.exact) break;
            place.path.push_back(static_cast<uint32_t>(*constant));
          }
          pointers_[instruction.id] = std::move(place);
        }
        break;
      case SpvOpCopyMemory:
      case SpvOpFunctionCall:
      case kGlsl + GLSLstd450Modf:  // Modf and Frexp write their second operand.
      case kGlsl + GLSLstd450Frexp:
        for (size_t operand = 0; operand < (instruction.opcode == SpvOpCopyMemory ? 1 : instruction.operands.size()); ++operand) {
          if (const Place* place = find(operand)) add_write(*place, false);
        }
        break;
      default:
        // Literals that happen to equal an id are included. A false use is safe:
        // it only stops the variable from being tracked.
        for (size_t operand = 0; operand < instruction.operands.size(); ++operand) escape(operand);
        break;
    }
  }
  if (!shared_outputs) return;
  for (auto& [id, variable] : variables_) variable.escaped |= variable.storage == SpvStorageClassOutput;
}

uint32_t ShaderProgram::TypeOf(uint32_t id) const {
  if (const auto it = inserted_types_.find(id); it != inserted_types_.end()) return it->second;
  const uint32_t definition = FindDefinition(id);
  return definition != kNone ? instructions_[definition].type : 0;
}

const Instruction* ShaderProgram::FindType(uint32_t type) const {
  if (const auto added = inserted_declarations_.find(type); added != inserted_declarations_.end()) return &added->second;
  const uint32_t definition = FindDefinition(type);
  return definition != kNone ? &instructions_[definition] : nullptr;
}

std::optional<Shape> ShaderProgram::ShapeOf(uint32_t type) const {
  const Instruction* declaration = FindType(type);
  if (declaration == nullptr) return std::nullopt;
  switch (declaration->opcode) {
    case SpvOpTypeVector:
      if (declaration->operands[1] < 2 || declaration->operands[1] > 4) return std::nullopt;
      return Shape{.scalar = declaration->operands[0], .count = declaration->operands[1]};
    case SpvOpTypeBool:
    case SpvOpTypeInt:
    case SpvOpTypeFloat:
      return Shape{.scalar = type, .count = 1};
    default:
      return std::nullopt;
  }
}

ComponentType ShaderProgram::ScalarType(uint32_t type) const {
  const Instruction* declaration = FindType(type);
  if (declaration == nullptr) return ComponentType::Invalid;
  if (declaration->opcode == SpvOpTypeBool) return ComponentType::I1;
  if (declaration->opcode == SpvOpTypeInt) {
    const bool is_signed = declaration->operands[1] != 0;
    switch (declaration->operands[0]) {
      case 8:
        return is_signed ? ComponentType::I8 : ComponentType::U8;
      case 16:
        return is_signed ? ComponentType::I16 : ComponentType::U16;
      case 32:
        return is_signed ? ComponentType::I32 : ComponentType::U32;
      case 64:
        return is_signed ? ComponentType::I64 : ComponentType::U64;
      default:
        return ComponentType::Invalid;
    }
  }
  // A second operand selects another floating-point encoding (e.g. bfloat16).
  if (declaration->opcode == SpvOpTypeFloat && declaration->operands.size() == 1) {
    switch (declaration->operands[0]) {
      case 16:
        return ComponentType::F16;
      case 32:
        return ComponentType::F32;
      case 64:
        return ComponentType::F64;
      default:
        return ComponentType::Invalid;
    }
  }
  return ComponentType::Invalid;
}

uint32_t ShaderProgram::TypeAt(uint32_t type, std::span<const uint32_t> path) const {
  for (const uint32_t index : path) {
    const Instruction* declaration = FindType(type);
    if (declaration == nullptr) return 0;
    switch (declaration->opcode) {
      case SpvOpTypeVector:
      case SpvOpTypeMatrix:
      case SpvOpTypeArray:
        type = declaration->operands[0];
        break;
      case SpvOpTypeStruct:
        if (index >= declaration->operands.size()) return 0;
        type = declaration->operands[index];
        break;
      default:
        return 0;
    }
  }
  return type;
}

Component ShaderProgram::ComponentOf(uint32_t id, uint32_t index) const {
  const std::optional<Shape> shape = ShapeOf(TypeOf(id));
  return shape && shape->count > 1 ? Component{id, {index}} : Component{id};
}

std::vector<Component> ShaderProgram::ComponentsOf(uint32_t id) const {
  std::vector<Component> components;
  const std::optional<Shape> shape = ShapeOf(TypeOf(id));
  for (uint32_t i = 0; i < (shape ? shape->count : 1); ++i) components.push_back(ComponentOf(id, i));
  return components;
}

std::vector<Component> ShaderProgram::ComponentsOf(uint32_t id, uint32_t member) const {
  std::vector<Component> components;
  const std::optional<Shape> shape = ShapeOf(TypeAt(TypeOf(id), std::array{member}));
  for (uint32_t i = 0; shape && i < shape->count; ++i) components.push_back({id, shape->count > 1 ? std::vector{member, i} : std::vector{member}});
  return components;
}

std::optional<double> ShaderProgram::ConstantValue(const Component& component) const {
  const Component traced = Trace(component);
  const uint32_t definition = FindDefinition(traced.id);
  if (definition == kNone) return std::nullopt;
  const Instruction& instruction = instructions_[definition];
  if (instruction.opcode == SpvOpConstantNull) {
    const auto shape = ShapeOf(instruction.type);
    return shape && traced.path.empty() == (shape->count == 1) ? std::optional(0.0) : std::nullopt;
  }
  if (!traced.path.empty()) return std::nullopt;
  if (instruction.opcode == SpvOpConstantTrue) return 1.0;
  if (instruction.opcode == SpvOpConstantFalse) return 0.0;
  if (instruction.opcode != SpvOpConstant) return std::nullopt;
  const uint32_t low = instruction.operands[0];
  const ComponentType type = ScalarType(instruction.type);
  uint64_t wide = low;
  if (type == ComponentType::I64 || type == ComponentType::U64 || type == ComponentType::F64) {
    if (instruction.operands.size() < 2) return std::nullopt;
    wide |= static_cast<uint64_t>(instruction.operands[1]) << 32;
  }
  switch (type) {
    case ComponentType::U8:
    case ComponentType::U16:
    case ComponentType::U32:
      return static_cast<double>(low);
    case ComponentType::I8:
    case ComponentType::I16:
    case ComponentType::I32:
      return static_cast<double>(static_cast<int32_t>(low));  // Narrower literals are stored sign-extended.
    case ComponentType::U64:
      return static_cast<double>(wide);
    case ComponentType::I64:
      return static_cast<double>(static_cast<int64_t>(wide));
    case ComponentType::F16:
      return DirectX::PackedVector::XMConvertHalfToFloat(static_cast<uint16_t>(low));
    case ComponentType::F32:
      return std::bit_cast<float>(low);
    case ComponentType::F64:
      return std::bit_cast<double>(wide);
    default:
      return std::nullopt;
  }
}

Component ShaderProgram::Trace(Component component, std::vector<Component>* passed) const {
  component = TraceInFunction(std::move(component));
  for (size_t step = 0; step < kMaxWays; ++step) {
    Component next = component;
    if (!FollowCall(next)) break;
    if (passed != nullptr) passed->push_back(std::move(component));
    component = TraceInFunction(std::move(next));
  }
  const uint32_t definition = FindDefinition(component.id);
  if (definition < first_function_) component.calls.clear();  // A constant is the same in every call.
  return component;
}

const ShaderProgram::Function* ShaderProgram::FindFunction(uint32_t id) const {
  const auto it = function_of_.find(id);
  return it != function_of_.end() ? &functions_[it->second] : nullptr;
}

uint32_t ShaderProgram::TakeArgument(uint32_t parameter, std::vector<uint32_t>& calls) const {
  const uint32_t call = calls.empty() ? kNone : FindDefinition(calls.back());
  if (call == kNone || instructions_[call].opcode != SpvOpFunctionCall) return 0;
  const auto operands = instructions_[call].operands;
  const Function* function = FindFunction(parameter);
  if (function == nullptr || function != FindFunction(operands[0])) return 0;
  const size_t index = std::ranges::find(function->parameters, parameter) - function->parameters.begin();
  if (index + 1 >= operands.size()) return 0;
  calls.pop_back();
  return operands[index + 1];
}

bool ShaderProgram::FollowCall(Component& component) const {
  const uint32_t definition = FindDefinition(component.id);
  if (definition == kNone) return false;
  const Instruction& instruction = instructions_[definition];
  if (instruction.opcode == SpvOpFunctionCall) {
    const Function* function = FindFunction(instruction.operands[0]);
    if (function == nullptr || function->returns.size() != 1 || component.calls.size() >= kMaxCalls) return false;
    component.calls.push_back(component.id);
    component.id = instructions_[function->returns[0]].operands[0];
    return true;
  }
  if (instruction.opcode == SpvOpFunctionParameter) {
    const uint32_t argument = TakeArgument(component.id, component.calls);
    if (argument != 0) component.id = argument;
    return argument != 0;
  }
  if (instruction.opcode != SpvOpLoad) return false;
  // A load through a pointer parameter: search the caller for the reaching store.
  // The argument can itself be a parameter of the caller, hence the loop.
  Reaching reaching = FindReachingStores(definition, component.path);
  const auto pointer = pointers_.find(instruction.operands[0]);
  if (pointer == pointers_.end()) return false;
  Place place = pointer->second;
  std::vector<uint32_t> wanted = Join(place.path, component.path);
  std::vector<uint32_t> calls = component.calls;
  while (reaching.from_caller && !reaching.unknown && reaching.values.empty()) {
    const uint32_t call = calls.empty() ? kNone : FindDefinition(calls.back());
    const auto argument = pointers_.find(TakeArgument(place.variable, calls));
    if (argument == pointers_.end() || !argument->second.exact) return false;
    place = argument->second;
    wanted = Join(place.path, wanted);
    reaching = FindReachingStores(call, place.variable, wanted);
  }
  if (reaching.unknown || reaching.undefined || reaching.from_caller || reaching.values.size() != 1) return false;
  component = std::move(reaching.values[0]);
  component.calls = std::move(calls);
  return true;
}

Component ShaderProgram::TraceInFunction(Component component) const {
  // In a valid module only a phi can close a cycle of definitions. The hop limit
  // ends the walk in a malformed one.
  for (uint32_t hop = 0; hop < kMaxHops && component.path.size() <= kMaxDepth; ++hop) {
    const uint32_t definition = FindDefinition(component.id);
    if (definition == kNone) return component;
    const Instruction& instruction = instructions_[definition];
    const std::vector<uint32_t>& path = component.path;
    switch (instruction.opcode) {
      case SpvOpCopyObject:         component.id = instruction.operands[0]; continue;
      case SpvOpCompositeConstruct:
      case SpvOpConstantComposite:  {
        if (path.empty()) return component;
        uint32_t index = path[0], operand = 0;
        // The constituents of a vector can be vectors themselves.
        const bool vector = ShapeOf(instruction.type).has_value();
        uint32_t count = 1;
        for (; operand < instruction.operands.size(); ++operand) {
          const std::optional<Shape> shape = vector ? ShapeOf(TypeOf(instruction.operands[operand])) : std::nullopt;
          count = shape ? shape->count : 1;
          if (index < count) break;
          index -= count;
        }
        if (operand == instruction.operands.size()) return component;
        component.id = instruction.operands[operand];
        component.path = count > 1 ? std::vector{index} : RestOf(path, 1);
        continue;
      }
      case SpvOpCompositeExtract:
        component.path = Join(instruction.operands.subspan(1), path);
        component.id = instruction.operands[0];
        continue;
      case SpvOpCompositeInsert: {
        const std::span<const uint32_t> place = instruction.operands.subspan(2);
        if (StartsWith(path, place)) {
          component.path = RestOf(path, place.size());
          component.id = instruction.operands[0];
        } else if (StartsWith(place, path)) {
          return component;
        } else {
          component.id = instruction.operands[1];
        }
        continue;
      }
      case SpvOpVectorShuffle: {
        if (path.size() != 1 || path[0] + 2 >= instruction.operands.size()) return component;
        const std::optional<Shape> first = ShapeOf(TypeOf(instruction.operands[0]));
        const uint32_t picked = instruction.operands[2 + path[0]];
        if (!first || picked == kNone) return component;
        const bool in_first = picked < first->count;
        component.id = instruction.operands[in_first ? 0 : 1];
        component.path = {in_first ? picked : picked - first->count};
        continue;
      }
      case SpvOpLoad: {
        Reaching reaching = FindReachingStores(definition, path);
        if (reaching.unknown || reaching.undefined || reaching.from_caller || reaching.values.size() != 1) return component;
        component.id = reaching.values[0].id;
        component.path = std::move(reaching.values[0].path);
        continue;
      }
      default: return component;
    }
  }
  return component;
}

ShaderProgram::Reaching ShaderProgram::FindReachingStores(uint32_t load, std::span<const uint32_t> path) const {
  const auto pointer = pointers_.find(instructions_[load].operands[0]);
  if (pointer == pointers_.end() || !pointer->second.exact) return {.unknown = true};
  return FindReachingStores(load, pointer->second.variable, Join(pointer->second.path, path));
}

// Walks the predecessors backwards from the load. Each path ends at the last store
// to the wanted part.
ShaderProgram::Reaching ShaderProgram::FindReachingStores(uint32_t load, uint32_t variable_id, std::span<const uint32_t> wanted) const {
  Reaching reaching;
  if (!IsReachable(load)) return {.unknown = true};
  const Variable& variable = variables_.at(variable_id);
  if (variable.escaped || (variable.storage != SpvStorageClassFunction && variable.storage != SpvStorageClassPrivate && variable.storage != SpvStorageClassOutput))
    return {.unknown = true};
  const uint32_t function = blocks_[block_of_[load]].function;
  // A callee cannot write a Function variable that was not passed to it, nor does it
  // write a variable that is only written in this function.
  const bool in_calls = variable.storage != SpvStorageClassFunction && variable.writer != function && variable.writer != kNone;
  // Collects the last write in the block before the instruction. Returns false when
  // the block does not write the wanted part, so the search has to continue.
  const auto scan = [&](uint32_t block, uint32_t before) {
    uint32_t call = kNone;
    if (in_calls) {
      const auto after = std::ranges::lower_bound(blocks_[block].calls, before);
      call = after != blocks_[block].calls.begin() ? *(after - 1) : kNone;
    }
    const auto writes = variable.writes.find(block);
    const std::span<const Write> written = writes != variable.writes.end() ? std::span<const Write>(writes->second) : std::span<const Write>();
    for (size_t i = written.size(); i-- > 0;) {
      const Write& write = written[i];
      if (write.instruction >= before) continue;
      if (call != kNone && call > write.instruction) break;
      if (!StartsWith(wanted, write.place.path)) {
        // A write to a disjoint part is skipped. One that covers only some of the
        // wanted part has no single source value.
        if (!StartsWith(write.place.path, wanted)) continue;
        reaching.unknown = true;
        return true;
      }
      if (!write.store || !write.place.exact) {
        reaching.unknown = true;
        return true;
      }
      if (!std::ranges::contains(reaching.stores, write.instruction)) {
        reaching.stores.push_back(write.instruction);
        reaching.values.push_back({instructions_[write.instruction].operands[1], RestOf(wanted, write.place.path.size())});
      }
      return true;
    }
    reaching.unknown |= call != kNone;
    return call != kNone;
  };
  std::vector<uint32_t> waiting;
  std::unordered_set<uint32_t> seen;
  const auto go_back = [&](uint32_t block) {
    if (block == functions_[function].first_block) {
      // No store on this path. The variable is undefined here only if no other
      // function ran before: it is local, or this is the entry point.
      const bool first = variable.storage == SpvStorageClassFunction || functions_[function].entry_point;
      reaching.from_caller |= variable.parameter;
      reaching.undefined |= first && !variable.initialized && !variable.parameter;
      reaching.unknown |= !first || variable.initialized;
    }
    for (const uint32_t predecessor : blocks_[block].predecessors) {
      if (blocks_[predecessor].order != kNone && seen.insert(predecessor).second) waiting.push_back(predecessor);
    }
  };
  if (!scan(block_of_[load], load)) go_back(block_of_[load]);
  while (!waiting.empty() && !reaching.unknown) {
    if (++blocks_visited_ > kMaxBlocksVisited)
      return {.unknown = true};
    const uint32_t block = waiting.back();
    waiting.pop_back();
    if (!scan(block, kNone)) go_back(block);
  }
  return reaching;
}

bool ShaderProgram::IsWrittenBefore(std::span<const uint32_t> instructions, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const {
  const std::map<uint32_t, std::vector<Write>>& writes = variables_.at(number.variable).writes;
  const auto writes_in = [&](uint32_t block, uint32_t before) {
    if (blocks_[block].demote < before) return true;
    const auto found = writes.find(block);
    if (found != writes.end() && std::ranges::any_of(found->second, [&](const Write& write) { return write.instruction < before && StartsWith(number.path, write.place.path); })) return true;
    return std::ranges::any_of(blocks_[block].calls, [&](uint32_t call) {
      const auto function = call < before ? function_of_.find(instructions_[call].operands[0]) : function_of_.end();
      return function != function_of_.end() && IsWrittenBy(function->second, number, written, depth + 1);
    });
  };
  std::vector<std::pair<uint32_t, uint32_t>> waiting;  // A block, and the instruction to search it up to.
  for (const uint32_t instruction : instructions) waiting.emplace_back(block_of_[instruction], instruction);
  std::unordered_set<uint32_t> seen;
  while (!waiting.empty()) {
    if (++blocks_visited_ > kMaxBlocksVisited) return false;
    const auto [block, before] = waiting.back();
    waiting.pop_back();
    if (writes_in(block, before)) continue;
    if (block == functions_[blocks_[block].function].first_block) return false;
    for (const uint32_t predecessor : blocks_[block].predecessors) {
      if (blocks_[predecessor].order != kNone && seen.insert(predecessor).second) waiting.emplace_back(predecessor, kNone);
    }
  }
  return true;
}

bool ShaderProgram::IsWrittenBy(uint32_t function, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const {
  if (depth > kMaxCalls) return false;
  const auto [it, added] = written.try_emplace(function, false);  // Stays false for recursion in a malformed module.
  if (!added) return it->second;
  std::vector<uint32_t> ends;
  for (uint32_t block = functions_[function].first_block; block < functions_[function].end_block; ++block) {
    const uint32_t opcode = instructions_[blocks_[block].end].opcode;
    // Unreachable returns do no harm: the walk back from them never reaches the
    // first block.
    if (opcode == SpvOpReturn || opcode == SpvOpReturnValue) ends.push_back(blocks_[block].end);
  }
  return written[function] = IsWrittenBefore(ends, number, written, depth);
}

bool ShaderProgram::IsWritten(const VariablePart& number, uint32_t instruction) const {
  const auto variable = variables_.find(number.variable);
  if (variable == variables_.end() || variable->second.initialized || variable->second.escaped || !number.exact || !IsReachable(instruction)) return true;
  std::unordered_map<uint32_t, bool> written;
  std::vector<uint32_t> waiting = {instruction};
  std::unordered_set<uint32_t> seen;
  while (!waiting.empty()) {
    const uint32_t from = waiting.back();
    waiting.pop_back();
    if (IsWrittenBefore({&from, 1}, number, written, 0)) continue;
    const uint32_t function = blocks_[block_of_[from]].function;
    if (functions_[function].entry_point) return false;
    if (!seen.insert(function).second) continue;
    waiting.insert(waiting.end(), functions_[function].callers.begin(), functions_[function].callers.end());
  }
  return true;
}

bool ShaderProgram::IsWrittenAtEnd(const VariablePart& number) const {
  const auto variable = variables_.find(number.variable);
  if (variable == variables_.end() || variable->second.initialized || variable->second.escaped || !number.exact) return true;
  std::unordered_map<uint32_t, bool> written;
  for (uint32_t i = 0; i < functions_.size(); ++i) {
    if (functions_[i].entry_point && !IsWrittenBy(i, number, written, 0)) return false;
  }
  return true;
}

std::optional<Merge> ShaderProgram::FindMerge(const Component& component) const {
  const uint32_t definition = FindDefinition(component.id);
  if (definition == kNone) return std::nullopt;
  const Instruction& instruction = instructions_[definition];
  Merge merge;
  if (instruction.opcode == SpvOpPhi) {
    for (size_t i = 0; i + 1 < instruction.operands.size(); i += 2) {
      const uint32_t label = FindDefinition(instruction.operands[i + 1]);
      if (label == kNone || instructions_[label].opcode != SpvOpLabel) return std::nullopt;
      merge.sources.push_back({instruction.operands[i], component.path, component.calls});
      merge.instructions.push_back(label);
    }
    return merge;
  }
  if (instruction.opcode == SpvOpFunctionCall) {
    const Function* function = FindFunction(instruction.operands[0]);
    if (function == nullptr || function->returns.empty() || component.calls.size() >= kMaxCalls) return std::nullopt;
    merge.kind = Merge::Kind::Return;
    merge.instructions = function->returns;
    for (const uint32_t end : function->returns) {
      merge.sources.push_back({instructions_[end].operands[0], component.path, component.calls});
      merge.sources.back().calls.push_back(component.id);
    }
    return merge;
  }
  if (instruction.opcode == SpvOpLoad) {
    Reaching reaching = FindReachingStores(definition, component.path);
    if (reaching.unknown) return std::nullopt;
    if (!reaching.from_caller) {
      if (reaching.values.empty()) return std::nullopt;
      for (Component& value : reaching.values) value.calls = component.calls;
      return Merge{.kind = Merge::Kind::Variable, .sources = std::move(reaching.values), .instructions = std::move(reaching.stores)};
    }
  } else if (instruction.opcode != SpvOpFunctionParameter) {
    return std::nullopt;
  }
  Component passed = component;
  if (!FollowCall(passed)) return std::nullopt;
  const uint32_t call = FindDefinition(component.calls[passed.calls.size()]);
  return Merge{.kind = Merge::Kind::Parameter, .sources = {std::move(passed)}, .instructions = {call}};
}

const Instruction* ShaderProgram::FindDescriptorType(const Instruction& variable) const {
  const Instruction* type = FindType(variable.type);
  if (type == nullptr || type->opcode != SpvOpTypePointer) return nullptr;
  type = FindType(type->operands[1]);
  for (size_t depth = 0; depth < kMaxDepth && type != nullptr && (type->opcode == SpvOpTypeArray || type->opcode == SpvOpTypeRuntimeArray); ++depth) type = FindType(type->operands[0]);
  return type;
}

std::string ShaderProgram::FindName(uint32_t id) const {
  const auto it = names_.find(id);
  return it != names_.end() ? ReadText(instructions_[it->second].operands.subspan(1)) : std::string{};
}

std::optional<uint32_t> ShaderProgram::FindDecoration(uint32_t id, uint32_t decoration, uint32_t member) const {
  const auto it = decorations_.find({id, member, decoration});
  return it != decorations_.end() ? std::optional(it->second) : std::nullopt;
}

bool ShaderProgram::IsPixelShader() const {
  bool found = false;
  for (const Instruction& instruction : std::span(instructions_).first(first_function_)) {
    if (instruction.opcode != SpvOpEntryPoint) continue;
    if (instruction.operands[0] != SpvExecutionModelFragment) return false;
    found = true;
  }
  return found;
}

std::optional<VariablePart> ShaderProgram::FindVariable(const Component& component) const {
  Component value = component;
  for (uint32_t hop = 0; hop < kMaxHops; ++hop) {
    const uint32_t definition = FindDefinition(value.id);
    if (definition == kNone) return std::nullopt;
    const Instruction& instruction = instructions_[definition];
    const bool loaded = instruction.opcode == SpvOpLoad;
    const uint32_t id = loaded ? instruction.operands[0] : value.id;
    if (const auto pointer = pointers_.find(id); pointer != pointers_.end()) {
      Place place = pointer->second;
      while (variables_.at(place.variable).parameter) {
        const auto argument = pointers_.find(TakeArgument(place.variable, value.calls));
        if (argument == pointers_.end()) return std::nullopt;
        // The path stops at the first non-constant index, so the callee's part of
        // it cannot be appended.
        place = {.variable = argument->second.variable, .path = argument->second.exact ? Join(argument->second.path, place.path) : argument->second.path, .exact = place.exact && argument->second.exact};
      }
      const Instruction* type = FindType(TypeOf(id));
      return VariablePart{.variable = place.variable,
                          .path = std::move(place.path),
                          .exact = place.exact,
                          .type = type != nullptr && type->opcode == SpvOpTypePointer ? type->operands[1] : 0,
                          .inside = component.path,
                          .loaded = loaded};
    }
    if (instruction.opcode != SpvOpSampledImage && instruction.opcode != SpvOpImage) return std::nullopt;
    value = Trace({instruction.operands[0], {}, std::move(value.calls)});
  }
  return std::nullopt;
}

std::optional<ResourceRead> ShaderProgram::FindResource(const Component& component) const {
  const auto place = FindVariable(component);
  if (!place) return std::nullopt;
  const auto set = FindDecoration(place->variable, SpvDecorationDescriptorSet);
  const auto binding = FindDecoration(place->variable, SpvDecorationBinding);
  if (!set || !binding) return std::nullopt;
  ResourceRead read{.variable = place->variable, .set = *set, .binding = *binding};
  const uint32_t storage = variables_.at(place->variable).storage;
  if (!place->exact || (storage != SpvStorageClassUniform && storage != SpvStorageClassStorageBuffer)) return read;

  const Instruction* type = FindType(instructions_[FindDefinition(place->variable)].type);
  type = type != nullptr && type->opcode == SpvOpTypePointer ? FindType(type->operands[1]) : nullptr;
  uint64_t offset = 0;
  uint32_t stride = 0;  // MatrixStride. It decorates the structure member, not the matrix type.
  bool rows = false;
  bool in_buffer = false;  // Set inside the Block structure: an array of descriptors has no ArrayStride.
  for (const uint32_t index : Join(place->path, place->inside)) {
    if (type == nullptr) return read;
    uint32_t next = 0;
    switch (type->opcode) {
      case SpvOpTypeStruct: {
        const auto at = FindDecoration(type->id, SpvDecorationOffset, index);
        if (index >= type->operands.size() || !at) return read;
        offset += *at;
        stride = FindDecoration(type->id, SpvDecorationMatrixStride, index).value_or(0);
        rows = FindDecoration(type->id, SpvDecorationRowMajor, index).has_value();
        in_buffer = true;
        next = type->operands[index];
        break;
      }
      case SpvOpTypeArray:
      case SpvOpTypeRuntimeArray: {
        const auto each = FindDecoration(type->id, SpvDecorationArrayStride);
        if (in_buffer && !each) return read;
        if (in_buffer) offset += static_cast<uint64_t>(*each) * index;
        next = type->operands[0];
        break;
      }
      case SpvOpTypeMatrix: {
        if (stride == 0) return read;
        // In a row-major matrix, adjacent columns are one scalar apart and adjacent
        // rows are MatrixStride apart.
        const Instruction* column = FindType(type->operands[0]);
        const Instruction* number = column != nullptr && column->opcode == SpvOpTypeVector ? FindType(column->operands[0]) : nullptr;
        if (number == nullptr || number->opcode != SpvOpTypeFloat) return read;
        offset += static_cast<uint64_t>(rows ? number->operands[0] / 8 : stride) * index;
        next = type->operands[0];
        if (!rows) stride = 0;
        break;
      }
      case SpvOpTypeVector: {
        const Instruction* number = FindType(type->operands[0]);
        if (number == nullptr || (number->opcode != SpvOpTypeFloat && number->opcode != SpvOpTypeInt)) return read;
        offset += static_cast<uint64_t>(rows && stride != 0 ? stride : number->operands[0] / 8) * index;
        next = type->operands[0];
        break;
      }
      default:
        return read;
    }
    type = FindType(next);
  }
  if (in_buffer && offset < kNone) read.offset = static_cast<uint32_t>(offset);
  return read;
}

std::vector<VariableStoreInfo> ShaderProgram::StoresTo(uint32_t variable) const {
  std::vector<VariableStoreInfo> stores;
  const auto it = variables_.find(variable);
  if (it == variables_.end()) return stores;
  for (const auto& [block, writes] : it->second.writes) {
    for (const Write& write : writes) {
      if (write.store && write.place.exact && blocks_[block].order != kNone)
        stores.push_back({write.instruction, write.place.path});
    }
  }
  return stores;
}

bool ShaderProgram::IsReachable(uint32_t instruction) const {
  return block_of_[instruction] != kNone && blocks_[block_of_[instruction]].order != kNone;
}

bool ShaderProgram::IsAvailable(uint32_t id, uint32_t instruction) const {
  const uint32_t definition = FindDefinition(id);
  if (definition == kNone) return false;
  uint32_t block = block_of_[instruction];
  if (instructions_[definition].opcode == SpvOpFunctionParameter) return block != kNone && function_of_.at(id) == blocks_[block].function;
  if (block_of_[definition] == kNone) return definition < first_function_;
  if (block_of_[definition] == block) return definition < instruction;
  if (block == kNone || blocks_[block].order == kNone || !IsReachable(definition) || blocks_[block].function != blocks_[block_of_[definition]].function)
    return false;
  while (blocks_[block].order > blocks_[block_of_[definition]].order) block = blocks_[block].dominator;
  return block == block_of_[definition];
}

uint32_t ShaderProgram::BlockEnd(uint32_t instruction) const {
  const Block& block = blocks_[block_of_[instruction]];
  const uint32_t before = instructions_[block.end - 1].opcode;
  return before == SpvOpSelectionMerge || before == SpvOpLoopMerge ? block.end - 1 : block.end;
}

uint32_t ShaderProgram::VariablesBegin(uint32_t instruction) const {
  return blocks_[functions_[blocks_[block_of_[instruction]].function].first_block].begin + 1;
}

uint32_t ShaderProgram::PlaceAfter(uint32_t instruction) const {
  uint32_t place = instruction + 1;
  const uint32_t opcode = instructions_[instruction].opcode;
  bool top = opcode == SpvOpPhi || opcode == SpvOpVariable || opcode == SpvOpLabel;
  if (opcode == SpvOpFunctionParameter) {
    place = blocks_[functions_[function_of_.at(instructions_[instruction].id)].first_block].begin + 1;
    top = true;
  }
  const auto is_top = [](uint32_t next) { return next == SpvOpPhi || next == SpvOpVariable || next == SpvOpLine || next == SpvOpNoLine; };
  while (top && is_top(instructions_[place].opcode)) ++place;
  return place;
}

std::vector<std::vector<uint32_t>> ShaderProgram::CallsTo(uint32_t instruction) const {
  struct Way {
    uint32_t function = 0;
    std::vector<uint32_t> calls;  ///< Innermost call first.
  };
  std::vector<std::vector<uint32_t>> found;
  if (block_of_[instruction] == kNone) return found;
  std::vector<Way> waiting = {{.function = blocks_[block_of_[instruction]].function}};
  for (size_t steps = 0; !waiting.empty(); ++steps) {
    const Way way = std::move(waiting.back());
    waiting.pop_back();
    const Function& function = functions_[way.function];
    if (function.entry_point) found.emplace_back(way.calls.rbegin(), way.calls.rend());
    if (steps == kMaxWays * kMaxCalls || found.size() > kMaxWays || way.calls.size() == kMaxCalls || waiting.size() + function.callers.size() > kMaxWays * kMaxCalls) return {};
    for (const uint32_t call : function.callers) {
      waiting.push_back({.function = blocks_[block_of_[call]].function, .calls = way.calls});
      waiting.back().calls.push_back(instructions_[call].id);
    }
  }
  std::ranges::sort(found);
  return found;
}

bool ShaderProgram::HasCapability(uint32_t capability) const { return capabilities_.contains(capability); }

bool ShaderProgram::AddCapability(uint32_t capability) {
  if (HasCapability(capability)) return false;
  AddWithBroughtAlong(capability, capabilities_);
  added_capabilities_.push_back(capability);
  InsertInto(Insertion::Section::Capability, capabilities_end_, {.opcode = SpvOpCapability}, {capability});
  return true;
}

void ShaderProgram::AddCapabilityOf(uint32_t type) {
  const std::optional<Shape> shape = ShapeOf(type);
  if (!shape) return;
  switch (ScalarType(shape->scalar)) {
    case ComponentType::F16:
      AddCapability(SpvCapabilityFloat16);
      break;
    case ComponentType::I16:
    case ComponentType::U16:
      AddCapability(SpvCapabilityInt16);
      break;
    case ComponentType::I8:
    case ComponentType::U8:
      AddCapability(SpvCapabilityInt8);
      break;
    default:
      break;
  }
}

bool ShaderProgram::AddExtension(std::string_view extension) {
  if (!extensions_.emplace(extension).second) return false;
  added_extensions_.emplace_back(extension);
  std::vector<uint32_t> operands;
  AppendText(operands, extension);
  InsertInto(Insertion::Section::Extension, extensions_end_, {.opcode = SpvOpExtension}, std::move(operands));
  return true;
}

uint32_t ShaderProgram::Declare(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands) {
  const std::array<uint32_t, 2> key = {opcode, type};
  const auto [it, added] = declared_.try_emplace(Join(key, operands), bound_);
  if (added) {
    const uint32_t id = NewId();
    InsertAs(id, first_function_, opcode, type, std::move(operands));
    inserted_declarations_[id] = insertions_.back().instruction;
  }
  return it->second;
}

uint32_t ShaderProgram::AddType(uint32_t opcode, std::vector<uint32_t> operands) {
  return Declare(opcode, 0, std::move(operands));
}

uint32_t ShaderProgram::AddVectorType(uint32_t scalar, uint32_t count) {
  return count == 1 ? scalar : AddType(SpvOpTypeVector, {scalar, count});
}

uint32_t ShaderProgram::AddConstant(uint32_t scalar, double value) {
  const auto narrow = [&](uint32_t bits) { return Declare(SpvOpConstant, scalar, {bits}); };
  const auto wide = [&](uint64_t bits) {
    return Declare(SpvOpConstant, scalar, {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)});
  };
  const uint64_t integer = value < 0.0 ? static_cast<uint64_t>(static_cast<int64_t>(value)) : static_cast<uint64_t>(value);
  switch (ScalarType(scalar)) {
    case ComponentType::I1:
      return Declare(value != 0.0 ? SpvOpConstantTrue : SpvOpConstantFalse, scalar, {});
    case ComponentType::I8:
    case ComponentType::I16:
    case ComponentType::I32:
    case ComponentType::U32:
      return narrow(static_cast<uint32_t>(integer));
    // Narrow unsigned literals are stored zero-extended, signed ones sign-extended.
    case ComponentType::U8:
      return narrow(static_cast<uint8_t>(integer));
    case ComponentType::U16:
      return narrow(static_cast<uint16_t>(integer));
    case ComponentType::I64:
    case ComponentType::U64:
      return wide(integer);
    case ComponentType::F16:
      return narrow(DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(value)));
    case ComponentType::F32:
      return narrow(std::bit_cast<uint32_t>(static_cast<float>(value)));
    case ComponentType::F64:
      return wide(std::bit_cast<uint64_t>(value));
    default:
      return 0;
  }
}

uint32_t ShaderProgram::AddConstantVector(uint32_t type, std::vector<uint32_t> components) {
  return Declare(SpvOpConstantComposite, type, std::move(components));
}

uint32_t ShaderProgram::AddGlobal(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands) {
  const uint32_t id = NewId();
  InsertAs(id, first_function_, opcode, type, std::move(operands));
  return id;
}

uint32_t ShaderProgram::AddPrivateVariable(uint32_t type) {
  const uint32_t variable = AddGlobal(SpvOpVariable, AddType(SpvOpTypePointer, {SpvStorageClassPrivate, type}), {SpvStorageClassPrivate});
  // Since SPIR-V 1.4 the interface of an entry point lists all global variables it
  // uses, not only inputs and outputs.
  if (MajorVersion() > 1 || MinorVersion() >= 4) AddToInterface(variable);
  return variable;
}

void ShaderProgram::AddName(uint32_t id, std::string_view name, uint32_t member) {
  std::vector<uint32_t> operands = {id};
  if (member != kNone) operands.push_back(member);
  AppendText(operands, name);
  InsertAs(0, names_end_, member != kNone ? SpvOpMemberName : SpvOpName, 0, std::move(operands));
}

void ShaderProgram::AddDecoration(uint32_t id, uint32_t decoration, std::vector<uint32_t> operands, uint32_t member) {
  std::vector<uint32_t> words = {id};
  if (member != kNone) words.push_back(member);
  words.push_back(decoration);
  words.insert(words.end(), operands.begin(), operands.end());
  InsertAs(0, decorations_end_, member != kNone ? SpvOpMemberDecorate : SpvOpDecorate, 0, std::move(words));
}

void ShaderProgram::AddToInterface(uint32_t variable) {
  for (Instruction& instruction : std::span(instructions_).first(first_function_)) {
    if (instruction.opcode != SpvOpEntryPoint) continue;
    // The interface ids follow the name. The last word of a literal string is the
    // one whose highest byte is 0.
    size_t ids = 2;
    while (ids < instruction.operands.size() && instruction.operands[ids] >> 24 != 0) ++ids;
    if (std::ranges::contains(instruction.operands.subspan(std::min(ids + 1, instruction.operands.size())), variable)) continue;
    std::vector<uint32_t> operands(instruction.operands.begin(), instruction.operands.end());
    operands.push_back(variable);
    instruction.operands = Keep(std::move(operands));
  }
}

uint32_t ShaderProgram::Insert(uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner) {
  const uint32_t id = type != 0 ? NewId() : 0;
  InsertAs(id, before, opcode, type, std::move(operands), owner);
  return id;
}

void ShaderProgram::InsertAs(uint32_t id, uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner) {
  if (opcode >= kGlsl && library_ == 0) {
    library_ = NewId();
    insertions_.push_back({memory_model_, {.opcode = SpvOpExtInstImport, .id = library_, .operands = kGlslName}});
  }
  if (opcode != SpvOpLoad && opcode != SpvOpFConvert && opcode != SpvOpSConvert && opcode != SpvOpUConvert) AddCapabilityOf(type);
  InsertInto(Insertion::Section::Other, before, {.opcode = opcode, .type = type, .id = id, .owner = owner}, std::move(operands));
}

void ShaderProgram::InsertInto(Insertion::Section section, uint32_t before, Instruction instruction, std::vector<uint32_t> operands) {
  instruction.operands = Keep(std::move(operands));
  if (instruction.id != 0) inserted_types_[instruction.id] = instruction.type;
  insertions_.push_back({before, instruction, section});
}

// SPIRV-Tools' WrapOpKill pass moves OpKill into a function in the same way.
void ShaderProgram::InsertKill(uint32_t before, uint32_t condition, uint32_t owner) {
  const uint32_t nothing = AddType(SpvOpTypeVoid, {});
  if (kill_ == 0) {
    const uint32_t boolean = AddType(SpvOpTypeBool, {});
    const uint32_t type = AddType(SpvOpTypeFunction, {nothing, boolean});
    const auto add = [&](uint32_t opcode, uint32_t result, uint32_t id, std::vector<uint32_t> operands) {
      InsertInto(Insertion::Section::Function, first_function_, {.opcode = opcode, .type = result, .id = id}, std::move(operands));
      return id;
    };
    kill_ = add(SpvOpFunction, nothing, NewId(), {SpvFunctionControlMaskNone, type});
    const uint32_t parameter = add(SpvOpFunctionParameter, boolean, NewId(), {});
    const uint32_t kill = NewId();
    const uint32_t end = NewId();
    add(SpvOpLabel, 0, NewId(), {});
    add(SpvOpSelectionMerge, 0, 0, {end, SpvSelectionControlMaskNone});
    add(SpvOpBranchConditional, 0, 0, {parameter, kill, end});
    add(SpvOpLabel, 0, kill, {});
    if (HasCapability(SpvCapabilityDemoteToHelperInvocation)) {
      add(SpvOpDemoteToHelperInvocation, 0, 0, {});
      add(SpvOpBranch, 0, 0, {end});
    } else {
      add(SpvOpKill, 0, 0, {});
    }
    add(SpvOpLabel, 0, end, {});
    add(SpvOpReturn, 0, 0, {});
    add(SpvOpFunctionEnd, 0, 0, {});
  }
  Insert(before, SpvOpFunctionCall, nothing, {kill_, condition}, owner);
}

uint32_t ShaderProgram::Compose(uint32_t before, std::span<const Component> components, uint32_t scalar, uint32_t owner) {
  const uint32_t type = AddVectorType(scalar, static_cast<uint32_t>(components.size()));
  const Component& first = components[0];
  if (components.size() > 1 && std::ranges::equal(components, ComponentsOf(first.id))) return first.id;
  // Components of at most two vectors take a single OpVectorShuffle.
  std::vector<uint32_t> vectors;
  for (const Component& component : components) {
    const std::optional<Shape> shape = ShapeOf(TypeOf(component.id));
    if (component.path.size() != 1 || !shape || shape->count == 1)
      vectors.resize(3);
    else if (!std::ranges::contains(vectors, component.id))
      vectors.push_back(component.id);
  }
  if (components.size() > 1 && vectors.size() <= 2) {
    std::vector<uint32_t> operands = {vectors[0], vectors.back()};
    for (const Component& component : components)
      operands.push_back(component.path[0] + (component.id != vectors[0] ? ShapeOf(TypeOf(vectors[0]))->count : 0));
    return Insert(before, SpvOpVectorShuffle, type, std::move(operands), owner);
  }
  std::vector<uint32_t> scalars;
  for (const Component& component : components) {
    const std::array<uint32_t, 1> id = {component.id};
    scalars.push_back(component.path.empty() ? component.id : Insert(before, SpvOpCompositeExtract, scalar, Join(id, component.path), owner));
  }
  return components.size() == 1 ? scalars[0] : Insert(before, SpvOpCompositeConstruct, type, std::move(scalars), owner);
}

bool ShaderProgram::ComesBefore(uint32_t first, uint32_t second) const {
  if (!IsReachable(first)) return false;
  if (block_of_[first] == block_of_[second]) return first < second;
  return !IsAvailable(instructions_[blocks_[block_of_[second]].begin].id, first);
}

std::expected<void, std::string> ShaderProgram::Replace(uint32_t id, uint32_t with, uint32_t instruction, uint32_t owner) {
  if (id == with) return {};
  if (!IsReachable(instruction)) return std::unexpected("the instruction that replaces the value is never reached");
  if (!replacements_.try_emplace(id, Replacement{.with = with, .instruction = instruction, .owner = owner}).second) {
    return std::unexpected("the same value is replaced twice");
  }
  maybe_unused_.insert(id);
  for (uint32_t i = first_function_; i < instructions_.size(); ++i) {
    const Instruction& user = instructions_[i];
    bool early = false;
    const bool known = ForEachId(user, [&](uint32_t operand) {
      if (user.operands[operand] != id) return;
      uint32_t at = i;
      if (user.opcode == SpvOpPhi && operand + 1 < user.operands.size()) {
        // A phi uses its operand at the end of the parent block, not at the phi.
        const uint32_t label = FindDefinition(user.operands[operand + 1]);
        if (label != kNone && block_of_[label] != kNone) at = blocks_[block_of_[label]].end;
      }
      early |= ComesBefore(at, instruction);
    });
    if (!known && std::ranges::contains(user.operands, id)) {
      return std::unexpected(std::format("the replaced value may be used by an unknown instruction (opcode {})", user.opcode));
    }
    if (early) return std::unexpected("the replaced value is also used before the instruction that replaces it");
  }
  return {};
}

void ShaderProgram::SetOperand(uint32_t instruction, uint32_t operand, uint32_t id) {
  const std::span<const uint32_t> old = instructions_[instruction].operands;
  std::vector<uint32_t> operands(old.begin(), old.end());
  maybe_unused_.insert(std::exchange(operands[operand], id));
  instructions_[instruction].operands = Keep(std::move(operands));
}

void ShaderProgram::Remove(uint32_t instruction) {
  taken_out_.insert(instruction);
  ForEachId(instructions_[instruction], [&](uint32_t operand) { maybe_unused_.insert(instructions_[instruction].operands[operand]); });
}

std::expected<void, std::string> ShaderProgram::Commit(const std::unordered_set<uint32_t>& kept) {
  if (bound_ > kMaxBound) return std::unexpected("the module has too many ids");

  // Stable: insertions at the same point and section keep the order they were made in.
  std::ranges::stable_sort(insertions_, {}, [](const Insertion& insertion) { return std::pair(insertion.before, insertion.section); });
  if (!insertions_.empty() && insertions_.back().before >= instructions_.size()) return std::unexpected("an instruction is inserted outside of a block");
  std::vector<Instruction> changed;
  std::vector<uint32_t> inserted_before;
  changed.reserve(instructions_.size() + insertions_.size());
  inserted_before.reserve(changed.capacity());
  for (size_t i = 0, next = 0; i < instructions_.size(); ++i) {
    for (; next < insertions_.size() && insertions_[next].before == i; ++next) {
      changed.push_back(insertions_[next].instruction);
      inserted_before.push_back(insertions_[next].before);
    }
    if (taken_out_.contains(i)) continue;
    changed.push_back(instructions_[i]);
    inserted_before.push_back(kNone);
  }
  bool in_block = false;
  for (size_t i = 0; i < changed.size(); ++i) {
    const uint32_t opcode = changed[i].opcode;
    const bool ends = IsTerminator(opcode);
    if (inserted_before[i] != kNone && inserted_before[i] > first_function_ && !in_block) return std::unexpected("an instruction is inserted outside of a block");
    if (inserted_before[i] != kNone && ends && i + 1 < changed.size() && changed[i + 1].opcode != SpvOpLabel && changed[i + 1].opcode != SpvOpFunctionEnd) {
      return std::unexpected("an instruction that ends a block is inserted into one");
    }
    in_block = opcode == SpvOpLabel || (in_block && !ends);
  }
  std::vector<uint32_t> made(bound_, kNone);
  for (uint32_t i = 0; i < changed.size(); ++i) {
    if (changed[i].id != 0) made[changed[i].id] = i;
  }

  std::vector<uint32_t> uses(bound_);
  bool early = false;
  bool circular = false;
  for (uint32_t i = 0; i < changed.size(); ++i) {
    Instruction& instruction = changed[i];
    if (IsAnnotation(instruction.opcode)) continue;
    std::vector<uint32_t> operands;
    const bool known = ForEachId(instruction, [&](uint32_t operand) {
      uint32_t id = instruction.operands[operand];
      // The replacement can itself be replaced, so follow the chain. It stops at a
      // replacement by the instruction's own owner: when a rewrite uses the value it
      // replaces, it means the original.
      uint32_t owner = instruction.owner;
      uint32_t at = inserted_before[i];
      size_t steps = 0;
      for (auto it = replacements_.find(id); it != replacements_.end(); it = replacements_.find(id)) {
        const Replacement& replacement = it->second;
        if (owner != 0 && owner == replacement.owner) break;
        if (++steps > replacements_.size()) {
          circular = true;
          break;
        }
        // Uses by the module's own instructions were checked in Replace().
        if (at != kNone && at >= first_function_) {
          const bool same_place = at == replacement.instruction && inserted_before[i] != kNone;
          early |= same_place ? inserted_types_.contains(replacement.with) && made[replacement.with] > i : ComesBefore(at, replacement.instruction);
        }
        if (inserted_before[i] == kNone) at = replacement.instruction;
        id = replacement.with;
        owner = replacement.owner;
      }
      if (id == instruction.operands[operand]) return;
      if (operands.empty()) operands.assign(instruction.operands.begin(), instruction.operands.end());
      operands[operand] = id;
    });
    if (!operands.empty()) instruction.operands = Keep(std::move(operands));
    instruction.owner = 0;
    if (known) {
      ForEachId(instruction, [&](uint32_t operand) { ++uses[instruction.operands[operand]]; });
    } else {
      for (const uint32_t word : instruction.operands) {
        if (word < bound_) ++uses[word];
      }
    }
  }
  if (circular) return std::unexpected("values are replaced with each other");
  if (early) return std::unexpected("a replaced value is also used by a rewrite before the instruction that replaces it");

  // Constants and variables always stay, because they are not kPure in the table.
  // It lists their uses in OpEntryPoint and OpSpecConstantOp as literals, so those
  // uses are not counted here.
  std::vector<bool> removed(bound_);
  std::unordered_set<uint32_t> later;
  std::vector<uint32_t> waiting(maybe_unused_.begin(), maybe_unused_.end());
  while (!waiting.empty()) {
    const uint32_t id = waiting.back();
    waiting.pop_back();
    if (uses[id] != 0 || removed[id] || made[id] == kNone) continue;
    if (kept.contains(id)) {
      later.insert(id);
      continue;
    }
    const Instruction& instruction = changed[made[id]];
    const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
    if (info == nullptr || !info->Is(InstructionInfo::kPure)) continue;
    if (instruction.opcode == SpvOpLoad && instruction.operands.size() > 1 && (instruction.operands[1] & SpvMemoryAccessVolatileMask) != 0) continue;
    removed[id] = true;
    ForEachId(instruction, [&](uint32_t operand) {
      --uses[instruction.operands[operand]];
      waiting.push_back(instruction.operands[operand]);
    });
  }
  for (Instruction& instruction : changed) {
    if (instruction.opcode != SpvOpGroupDecorate) continue;
    std::vector<uint32_t> operands(instruction.operands.begin(), instruction.operands.end());
    if (std::erase_if(operands, [&](uint32_t id) { return removed[id]; }) != 0) instruction.operands = Keep(std::move(operands));
  }
  std::erase_if(changed, [&](const Instruction& instruction) {
    return IsAnnotation(instruction.opcode) ? removed[instruction.operands[0]] : instruction.id != 0 && removed[instruction.id];
  });

  instructions_ = std::move(changed);
  insertions_.clear();
  taken_out_.clear();
  inserted_types_.clear();
  inserted_declarations_.clear();
  replacements_.clear();
  maybe_unused_ = std::move(later);
  blocks_visited_ = 0;
  return Index();
}

std::vector<uint8_t> ShaderProgram::Serialize() const {
  std::vector<uint32_t> words = header_;
  words[kBoundWord] = bound_;
  for (const Instruction& instruction : instructions_) {
    const size_t begin = words.size();
    const bool glsl = instruction.opcode >= kGlsl;
    words.push_back(glsl ? static_cast<uint32_t>(SpvOpExtInst) : instruction.opcode);
    if (instruction.type != 0) words.push_back(instruction.type);
    if (instruction.id != 0) words.push_back(instruction.id);
    if (glsl) words.insert(words.end(), {library_, instruction.opcode - kGlsl});
    words.insert(words.end(), instruction.operands.begin(), instruction.operands.end());
    words[begin] |= static_cast<uint32_t>(words.size() - begin) << SpvWordCountShift;
  }
  std::vector<uint8_t> bytes(words.size() * sizeof(uint32_t));
  std::memcpy(bytes.data(), words.data(), bytes.size());
  return bytes;
}

}  // namespace dxp::spirv
