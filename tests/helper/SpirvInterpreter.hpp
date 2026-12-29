#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <DirectXPackedVector.h>
#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "src/dxp/spirv/ShaderProgram.hpp"

// Interprets one invocation of a shader, so a test can compare what two modules do.
// It supports what the test modules use and throws at anything else. Uniforms,
// buffers and textures have made-up values: the same access always reads the same
// value, until the shader writes another one.
namespace spirv_test {

struct Value {
  std::vector<Value> parts;  ///< Components, elements or members. Empty for a scalar.
  double number = 0.0;
  uint32_t variable = 0;       ///< The variable of a pointer.
  std::vector<uint32_t> path;  ///< The access chain indices of a pointer. For a sampled image, the image and the sampler.
  std::vector<double> texel;   ///< The place of a texel pointer: the image, the coordinate and the sample.
};

/// @brief The memory a shader reads instead of made-up values, and what it has written.
/// Several runs can share one.
struct World {
  /// @brief Returns the components of an input variable, as many as its type has.
  std::function<std::vector<double>(const dxp::spirv::ShaderProgram& program, uint32_t variable)> input;
  std::array<double, 2> offset = {};  ///< Where `input` is evaluated, in pixels from the pixel center.
  /// @brief Returns the result of an image instruction that only samples, fetches or
  /// queries. `access` has the components of the operands after the image, see
  /// AccessOf(). The image and the sampler are identified by PlaceOf().
  std::function<std::vector<double>(uint32_t opcode, uint32_t image, uint32_t sampler, const std::vector<double>& access)> image;
  std::map<std::vector<uint32_t>, uint32_t> words;  ///< Buffer words by PlaceOf() and the offset. 0 where nothing was written.
  std::map<std::vector<double>, Value> texels;      ///< Storage image texels by PlaceOf() and the coordinate.

  static uint32_t PlaceOf(uint32_t set, uint32_t binding) { return 7 + (set * 1000) + binding; }
};

class Interpreter {
 public:
  /// @brief With `clamps` false a clamp to 0..1 passes its value through, which is the
  /// expected result of a rule that removes it.
  Interpreter(const dxp::spirv::ShaderProgram& program, uint32_t seed, bool clamps = true)
      : program_(program), code_(program.Instructions()), seed_(seed), clamps_(clamps) {}

  Interpreter(const dxp::spirv::ShaderProgram& program, World& world)
      : program_(program), code_(program.Instructions()), seed_(0), clamps_(true), world_(&world) {}

  /// @brief Runs the entry point and returns the outputs by variable id. Empty when the
  /// shader kills the invocation.
  std::map<uint32_t, Value> Run() {
    uint32_t entry = 0;
    for (uint32_t i = 0; i < code_.size(); ++i) {
      const auto& it = code_[i];
      if (it.opcode == SpvOpEntryPoint) entry = it.operands[1];
      if (it.opcode == SpvOpFunction) functions_[it.id] = i;
      if (it.opcode == SpvOpLabel) labels_[it.id] = i;
      if (functions_.empty()) Declare(it);
    }
    try {
      Call(entry, {});
    } catch (const Killed&) {
      discarded_ = true;
      return {};
    }
    std::map<uint32_t, Value> outputs;
    for (const auto& it : code_) {
      if (it.opcode == SpvOpVariable && it.operands[0] == SpvStorageClassOutput) outputs[it.id] = memory_[it.id];
    }
    return outputs;
  }

  /// @brief Whether Run() has killed or demoted the invocation. A demoted one still
  /// returns outputs, but they never reach the attachment.
  bool Discarded() const { return discarded_; }

  /// @brief The memory writes, atomics and barriers of Run() in execution order. Each
  /// has the opcode, the place and the values.
  const std::vector<std::vector<double>>& Events() const { return events_; }

  /// @brief Returns the last result that Run() computed for the instruction.
  const Value& ValueOf(uint32_t id) const { return values_.at(id); }

 private:
  using Instruction = dxp::spirv::Instruction;
  struct Killed {};

  // The size of the simulated subgroup and the index of this invocation in it, see
  // Group().
  static constexpr uint32_t kGroup = 4;
  static constexpr uint32_t kIndex = 2;

  [[noreturn]] static void Fail(const std::string& what) { throw std::runtime_error("interpreter: " + what); }

  const Instruction& TypeOf(uint32_t type) const { return code_[program_.FindDefinition(type)]; }

  /// @brief Makes a value of a type. `made_up` scalars depend on the path in the type,
  /// `hash` and the seed, others are 0.
  Value Make(uint32_t type_id, bool made_up, uint32_t hash) const {
    const Instruction& type = TypeOf(type_id);
    Value value;
    const auto add = [&](uint32_t part, uint32_t count) {
      for (uint32_t i = 0; i < count; ++i) value.parts.push_back(Make(part, made_up, (hash * 31) + i + 1));
    };
    switch (type.opcode) {
      case SpvOpTypeVector:
      case SpvOpTypeMatrix:
        add(type.operands[0], type.operands[1]);
        break;
      case SpvOpTypeArray:
        add(type.operands[0], static_cast<uint32_t>(*program_.ConstantValue({type.operands[1]})));
        break;
      case SpvOpTypeStruct:
        for (uint32_t i = 0; i < type.operands.size(); ++i) value.parts.push_back(Make(type.operands[i], made_up, (hash * 31) + i + 1));
        break;
      default:
        if (made_up) {
          const uint32_t mixed = (hash ^ (seed_ * 0x9E3779B9U)) * 0x85EBCA6BU;
          value.number = type.opcode == SpvOpTypeFloat ? static_cast<float>(((mixed >> 8) % 4000) / 1000.0 - 1.0) : (mixed >> 8) % (type.opcode == SpvOpTypeBool ? 2 : 7);
        }
        break;
    }
    return value;
  }

  void Declare(const Instruction& it) {
    if (it.opcode == SpvOpVariable) {
      const uint32_t storage = it.operands[0];
      const uint32_t type = TypeOf(it.type).operands[1];
      values_[it.id] = {.variable = it.id};
      const uint32_t built_in = program_.FindDecoration(it.id, SpvDecorationBuiltIn).value_or(0);
      if (storage == SpvStorageClassInput && (built_in == SpvBuiltInSubgroupSize || built_in == SpvBuiltInSubgroupLocalInvocationId))
        memory_[it.id] = {.number = static_cast<double>(built_in == SpvBuiltInSubgroupSize ? kGroup : kIndex)};
      else if (storage == SpvStorageClassInput && world_ != nullptr)
        memory_[it.id] = Given(world_->input(program_, it.id), type);
      else if (storage == SpvStorageClassInput)
        memory_[it.id] = Make(type, true, 17 + built_in);
      if (storage == SpvStorageClassWorkgroup) memory_[it.id] = Make(type, true, 23);
      if (storage == SpvStorageClassOutput || storage == SpvStorageClassPrivate) memory_[it.id] = it.operands.size() > 1 ? values_.at(it.operands[1]) : Make(type, false, 0);
    } else if (it.opcode == SpvOpConstantComposite) {
      for (const uint32_t part : it.operands) values_[it.id].parts.push_back(values_.at(part));
    } else if (it.opcode == SpvOpConstantNull) {
      values_[it.id] = Make(it.type, false, 0);
    } else if (it.opcode == SpvOpSpecConstant) {
      values_[it.id].number = it.operands[0];
    } else if (it.opcode >= SpvOpConstantTrue && it.opcode <= SpvOpConstant) {
      values_[it.id].number = *program_.ConstantValue({it.id});
    }
  }

  /// @brief Converts components that the world returned to a scalar or a vector.
  Value Given(const std::vector<double>& numbers, uint32_t type) const {
    const auto shape = program_.ShapeOf(type);
    if (!shape || numbers.size() < shape->count) Fail("the world has other numbers");
    if (shape->count == 1) return {.number = numbers[0]};
    Value value;
    for (uint32_t i = 0; i < shape->count; ++i) value.parts.push_back({.number = numbers[i]});
    return value;
  }

  /// @brief Gets the result of an image instruction from the world. `mask` as in
  /// AccessOf().
  Value AskWorld(const Instruction& it, size_t mask) const {
    const Value& image = values_.at(it.operands[0]);
    const auto number = static_cast<uint32_t>(image.number);
    std::vector<double> access = AccessOf(it, mask);
    access.erase(access.begin());
    return Given(world_->image(it.opcode, image.path.empty() ? number : image.path[0], image.path.empty() ? number : image.path[1], access), it.type);
  }

  /// @brief Evaluates InterpolateAtCentroid, InterpolateAtSample and InterpolateAtOffset.
  /// A pixel of the world has one sample, at its center. Without a world every place
  /// has its own made-up values.
  Value Interpolate(const Instruction& it) {
    const Value& pointer = values_.at(it.operands[0]);
    const uint32_t type = TypeOf(TypeOf(pointer.variable).type).operands[1];
    if (TypeOf(pointer.variable).operands[0] != SpvStorageClassInput) Fail("only an input is interpolated");
    std::vector<double> at;
    if (it.operands.size() > 1) {
      const Value& operand = values_.at(it.operands[1]);
      if (operand.parts.empty()) at.push_back(operand.number);
      for (const Value& part : operand.parts) at.push_back(part.number);
    }
    Value whole;
    if (world_ != nullptr) {
      if (it.opcode == (dxp::spirv::kGlsl | GLSLstd450InterpolateAtOffset)) world_->offset = {at.at(0), at.at(1)};
      whole = Given(world_->input(program_, pointer.variable), type);
      world_->offset = {};
    } else {
      uint32_t hash = (it.opcode * 31) + program_.FindDecoration(pointer.variable, SpvDecorationLocation).value_or(0);
      for (const double number : at) hash = (hash * 31) + static_cast<uint32_t>(static_cast<int32_t>(number * 16.0));
      whole = Make(type, true, hash);
    }
    const Value* part = &whole;
    for (const uint32_t index : pointer.path) part = &part->parts.at(index);
    return *part;
  }

  Value& At(const Value& pointer) {
    Value* value = &memory_.at(pointer.variable);
    for (const uint32_t index : pointer.path) value = &value->parts.at(index);
    return *value;
  }

  // ── Buffers and textures ────────────────────────────────────────────────────

  /// @brief Hashes the descriptor set and binding of a variable. Its id cannot be used,
  /// because patching can change it.
  uint32_t HashOf(uint32_t variable) const { return World::PlaceOf(program_.FindDecoration(variable, SpvDecorationDescriptorSet).value_or(0), program_.FindDecoration(variable, SpvDecorationBinding).value_or(0)); }

  /// @brief Whether the variable is a storage buffer. Those are read by byte offset, so
  /// two declarations with different member types see the same words.
  bool IsStorage(uint32_t variable) const {
    const Instruction& declared = TypeOf(variable);
    if (declared.operands[0] == SpvStorageClassStorageBuffer) return true;
    const Instruction* type = program_.FindDescriptorType(declared);
    return declared.operands[0] == SpvStorageClassUniform && type != nullptr && program_.FindDecoration(type->id, SpvDecorationBufferBlock);
  }

  struct Word {
    std::vector<uint32_t> buffer;  ///< PlaceOf(), then the index in an array of buffers.
    uint32_t offset = 0;
    uint32_t type = 0;
    uint32_t step = 4;  ///< Bytes between two components: the matrix stride in a row major matrix, else 4.
  };

  /// @brief Resolves a pointer into a buffer to a byte offset by the layout decorations.
  Word FindWord(const Value& pointer) const {
    Word word{.buffer = {HashOf(pointer.variable)}, .type = TypeOf(TypeOf(pointer.variable).type).operands[1]};
    uint32_t stride = 0;
    bool in_buffer = false;
    bool rows = false;
    for (const uint32_t index : pointer.path) {
      const Instruction& type = TypeOf(word.type);
      if (type.opcode == SpvOpTypeStruct) {
        in_buffer = true;
        word.offset += *program_.FindDecoration(type.id, SpvDecorationOffset, index);
        stride = program_.FindDecoration(type.id, SpvDecorationMatrixStride, index).value_or(0);
        rows = program_.FindDecoration(type.id, SpvDecorationRowMajor, index).has_value();
        word.type = type.operands[index];
        continue;
      }
      if (type.opcode == SpvOpTypeVector)
        word.offset += index * word.step;
      else if (type.opcode == SpvOpTypeMatrix) {
        word.offset += index * (rows ? 4 : stride);
        if (rows) word.step = stride;
      } else if (!in_buffer)
        word.buffer.push_back(index);
      else
        word.offset += index * *program_.FindDecoration(type.id, SpvDecorationArrayStride);
      word.type = type.operands[0];
    }
    return word;
  }

  /// @brief Returns the word at an offset. Without a world, one that was never written
  /// has the bits of a small positive float.
  uint32_t& WordAt(const Word& word) {
    std::vector<uint32_t> place = word.buffer;
    place.push_back(word.offset);
    if (word.offset % 4 != 0) Fail("an offset isn't aligned");
    if (world_ != nullptr) return world_->words[place];
    const auto [it, added] = words_.try_emplace(place);
    uint32_t hash = 7;
    for (const uint32_t part : place) hash = (hash * 131) + part + 1;
    const uint32_t mixed = (hash ^ (seed_ * 0x9E3779B9U)) * 0x85EBCA6BU;
    if (added) it->second = std::bit_cast<uint32_t>(static_cast<float>((((mixed >> 8) % 4000) + 1) / 1000.0));
    return it->second;
  }

  Value LoadWords(const Word& word) {
    const Instruction& type = TypeOf(word.type);
    if (type.opcode == SpvOpTypeInt || type.opcode == SpvOpTypeFloat) return {.number = Unpack(ScalarOf(word.type), WordAt(word))};
    if (type.opcode != SpvOpTypeVector) Fail("a load of a whole array or structure");
    Value value;
    for (uint32_t i = 0; i < type.operands[1]; ++i) value.parts.push_back(LoadWords({word.buffer, word.offset + (i * word.step), type.operands[0]}));
    return value;
  }

  /// @brief Loads a value from a buffer, a structure or a matrix member by member.
  Value LoadBuffer(const Value& pointer) {
    const Word word = FindWord(pointer);
    const Instruction& type = TypeOf(word.type);
    if (type.opcode != SpvOpTypeStruct && type.opcode != SpvOpTypeMatrix) return LoadWords(word);
    Value value;
    for (uint32_t i = 0; i < (type.opcode == SpvOpTypeMatrix ? type.operands[1] : type.operands.size()); ++i) {
      Value part = pointer;
      part.path.push_back(i);
      value.parts.push_back(LoadBuffer(part));
    }
    return value;
  }

  void StoreWords(const Word& word, const Value& value) {
    for (uint32_t i = 0; i < value.parts.size(); ++i) StoreWords({word.buffer, word.offset + (i * word.step), TypeOf(word.type).operands[0]}, value.parts[i]);
    if (!value.parts.empty()) return;
    const auto bits = static_cast<uint32_t>(Pack(ScalarOf(word.type), value.number));
    WordAt(word) = bits;
    events_.push_back({static_cast<double>(SpvOpStore), static_cast<double>(word.buffer[0]), static_cast<double>(word.offset), static_cast<double>(std::bit_cast<float>(bits))});
  }

  static void AddNumbers(const Value& value, std::vector<double>& numbers) {
    if (value.parts.empty()) numbers.push_back(value.number);
    for (const Value& part : value.parts) AddNumbers(part, numbers);
  }

  /// @brief Collects the components of the operands up to `mask`, the index of the image
  /// operands mask, then those of the image operands that select what is read. The
  /// memory model operands (MakeTexelAvailable and later bits) are left out.
  std::vector<double> AccessOf(const Instruction& it, size_t mask) const {
    std::vector<double> access;
    for (size_t i = 0; i < it.operands.size() && i < mask; ++i) AddNumbers(values_.at(it.operands[i]), access);
    if (it.operands.size() <= mask) return access;
    size_t next = mask + 1;
    for (uint32_t bit = 1; bit <= it.operands[mask]; bit <<= 1) {
      if ((it.operands[mask] & bit) == 0) continue;
      const size_t count = bit == SpvImageOperandsGradMask ? 2 : bit >= SpvImageOperandsNonPrivateTexelMask ? 0
                                                                                                            : 1;
      if (bit < SpvImageOperandsMakeTexelAvailableMask) access.push_back(bit);
      for (size_t i = 0; i < count; ++i, ++next) {
        if (bit < SpvImageOperandsMakeTexelAvailableMask) AddNumbers(values_.at(it.operands[next]), access);
      }
    }
    if (next != it.operands.size()) Fail("the image operands don't fit their mask");
    return access;
  }

  static uint32_t HashOf(uint32_t hash, const std::vector<double>& numbers) {
    for (const double number : numbers) hash = (hash * 131) + std::bit_cast<uint32_t>(static_cast<float>(number)) + 1;
    return hash;
  }

  /// @brief Returns the four components of a texel. Its place is the result of
  /// AccessOf(): the image, the coordinate and the image operands.
  Value& TexelAt(const std::vector<double>& place, uint32_t scalar) {
    if (world_ != nullptr) {
      Value& texel = world_->texels[place];
      texel.parts.resize(4);
      return texel;
    }
    const auto [it, added] = texels_.try_emplace(place);
    if (added) {
      for (uint32_t i = 0; i < 4; ++i) it->second.parts.push_back(Make(scalar, true, HashOf(5 + i, place)));
    }
    return it->second;
  }

  /// @brief Evaluates an image query.
  Value AskImage(const Instruction& it) const {
    if (world_ != nullptr) return AskWorld(it, it.operands.size());
    const std::vector<double> access = AccessOf(it, it.operands.size());
    const uint32_t hash = HashOf(it.opcode == SpvOpImageQueryLod ? 3 : 11, access);
    if (it.opcode == SpvOpImageQueryLod) return Make(it.type, true, hash);
    const auto shape = program_.ShapeOf(it.type);
    Value value;
    for (uint32_t i = 0; i < shape->count; ++i) value.parts.push_back({.number = 16.0 + ((hash >> (i * 6)) % 64)});
    return shape->count == 1 ? value.parts[0] : value;
  }

  /// @brief Evaluates an atomic instruction on a texel, a variable or a buffer.
  Value Exchange(const Instruction& it) {
    const Value& pointer = values_.at(it.operands[0]);
    const Type type = ScalarOf(it.type);
    const auto number = [&](size_t operand) { return values_.at(it.operands[operand]).number; };
    const bool compares = it.opcode == SpvOpAtomicCompareExchange;
    std::vector<double> event = {static_cast<double>(it.opcode)};
    double old = 0.0;
    std::optional<Word> word;
    if (!pointer.texel.empty()) {
      old = TexelAt(pointer.texel, it.type).parts[0].number;
      event.insert(event.end(), pointer.texel.begin(), pointer.texel.end());
    } else if (memory_.contains(pointer.variable)) {
      old = At(pointer).number;
      event.insert(event.end(), pointer.path.begin(), pointer.path.end());
    } else {
      word = FindWord(pointer);
      old = Unpack(type, WordAt(*word));
      event.insert(event.end(), {static_cast<double>(word->buffer[0]), static_cast<double>(word->offset)});
    }
    const double value = number(compares ? 4 : 3);
    const uint64_t a = Pack(type, old);
    const uint64_t b = Pack(type, value);
    const int64_t signed_a = Extend(a, 32);
    const int64_t signed_b = Extend(b, 32);
    uint64_t result = 0;
    switch (it.opcode) {
      case SpvOpAtomicExchange:
        result = b;
        break;
      case SpvOpAtomicCompareExchange:
        result = a == Pack(type, number(5)) ? b : a;
        break;
      case SpvOpAtomicIAdd:
        result = a + b;
        break;
      case SpvOpAtomicSMin:
        result = signed_a < signed_b ? a : b;
        break;
      case SpvOpAtomicUMin:
        result = std::min(a, b);
        break;
      case SpvOpAtomicSMax:
        result = signed_a > signed_b ? a : b;
        break;
      case SpvOpAtomicUMax:
        result = std::max(a, b);
        break;
      case SpvOpAtomicAnd:
        result = a & b;
        break;
      case SpvOpAtomicOr:
        result = a | b;
        break;
      case SpvOpAtomicXor:
        result = a ^ b;
        break;
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
    const double made = Unpack(type, result);
    if (!pointer.texel.empty())
      TexelAt(pointer.texel, it.type).parts[0].number = made;
    else if (word)
      WordAt(*word) = static_cast<uint32_t>(Cut(result, 32));
    else
      At(pointer).number = made;
    event.insert(event.end(), {number(1), number(2), value, made});
    if (compares) event.push_back(number(3));
    events_.push_back(std::move(event));
    return {.number = old};
  }

  Value Load(const Instruction& it) {
    const Value& pointer = values_.at(it.operands[0]);
    if (memory_.contains(pointer.variable)) return At(pointer);
    if (IsStorage(pointer.variable) || (world_ != nullptr && TypeOf(pointer.variable).operands[0] == SpvStorageClassUniform)) return LoadBuffer(pointer);
    uint32_t hash = HashOf(pointer.variable);
    for (const uint32_t index : pointer.path) hash = (hash * 131) + index + 1;
    const uint32_t opcode = TypeOf(it.type).opcode;
    if (opcode == SpvOpTypeImage || opcode == SpvOpTypeSampler || opcode == SpvOpTypeSampledImage) return {.number = static_cast<double>(hash)};
    return Make(it.type, true, hash);
  }

  // ── Arithmetic ──────────────────────────────────────────────────────────────
  // Undefined results (e.g. of an integer division by zero, a shift that is too large
  // or an index out of range) fail: a recipe must not depend on one.

  using Type = dxp::ComponentType;

  static uint32_t BitsOf(Type type) {
    switch (type) {
      case Type::I8:
      case Type::U8:
        return 8;
      case Type::I16:
      case Type::U16:
      case Type::F16:
        return 16;
      case Type::I64:
      case Type::U64:
      case Type::F64:
        return 64;
      default:
        return 32;
    }
  }

  static bool IsSigned(Type type) { return type == Type::I8 || type == Type::I16 || type == Type::I32 || type == Type::I64; }
  static uint64_t Cut(uint64_t bits, uint32_t count) { return count >= 64 ? bits : bits & ((uint64_t{1} << count) - 1); }

  static int64_t Extend(uint64_t bits, uint32_t count) {
    const uint64_t sign = uint64_t{1} << (count - 1);
    return static_cast<int64_t>((Cut(bits, count) ^ sign) - sign);
  }

  /// @brief Converts a number to its bits in the module.
  static uint64_t Pack(Type type, double number) {
    switch (type) {
      case Type::F16:
        return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(number));
      case Type::F32:
        return std::bit_cast<uint32_t>(static_cast<float>(number));
      case Type::F64:
        return std::bit_cast<uint64_t>(number);
      default:
        return Cut(number < 0.0 ? static_cast<uint64_t>(static_cast<int64_t>(number)) : static_cast<uint64_t>(number), BitsOf(type));
    }
  }

  static double Unpack(Type type, uint64_t bits) {
    switch (type) {
      case Type::F16:
        return DirectX::PackedVector::XMConvertHalfToFloat(static_cast<uint16_t>(bits));
      case Type::F32:
        return std::bit_cast<float>(static_cast<uint32_t>(bits));
      case Type::F64:
        return std::bit_cast<double>(bits);
      default:
        return IsSigned(type) ? static_cast<double>(Extend(bits, BitsOf(type))) : static_cast<double>(Cut(bits, BitsOf(type)));
    }
  }

  Type ScalarOf(uint32_t type) const {
    const auto shape = program_.ShapeOf(type);
    return shape ? program_.ScalarType(shape->scalar) : Type::Invalid;
  }

  double CalculateInteger(const Instruction& it, std::span<const double> x, Type type, Type result) const {
    using dxp::spirv::kGlsl;
    const uint32_t bits = BitsOf(type);
    const auto u = [&](size_t i) { return Pack(type, x[i]); };
    const auto s = [&](size_t i) { return Extend(Pack(type, x[i]), bits); };
    const auto made = [&](uint64_t value) { return Unpack(result, value); };
    // Shift counts, bit offsets and bit counts may have another integer type than the
    // base, so they are read as numbers.
    const auto count = [&](size_t i, uint32_t most) {
      if (x[i] < 0.0 || x[i] > most) Fail("a number of bits is out of range");
      return static_cast<uint32_t>(x[i]);
    };
    const auto divisor = [&] {
      if (x[1] == 0.0) Fail("a division by zero");
      return s(1);
    };
    const auto highest = [&](uint64_t value) { return value == 0 ? ~uint64_t{0} : static_cast<uint64_t>(std::bit_width(value) - 1); };
    switch (it.opcode) {
      case SpvOpIAdd:
        return made(u(0) + u(1));
      case SpvOpISub:
        return made(u(0) - u(1));
      case SpvOpIMul:
        return made(u(0) * u(1));
      case SpvOpSNegate:
        return made(0 - u(0));
      case SpvOpUDiv:
        divisor();
        return made(u(0) / u(1));
      case SpvOpUMod:
        divisor();
        return made(u(0) % u(1));
      case SpvOpSDiv:
        return made(static_cast<uint64_t>(s(0) / divisor()));
      case SpvOpSRem:
        return made(static_cast<uint64_t>(s(0) % divisor()));
      case SpvOpSMod:
        return made(static_cast<uint64_t>(((s(0) % divisor()) + s(1)) % s(1)));
      case SpvOpShiftLeftLogical:
        return made(u(0) << count(1, bits - 1));
      case SpvOpShiftRightLogical:
        return made(u(0) >> count(1, bits - 1));
      case SpvOpShiftRightArithmetic:
        return made(static_cast<uint64_t>(s(0) >> count(1, bits - 1)));
      case SpvOpBitwiseOr:
        return made(u(0) | u(1));
      case SpvOpBitwiseXor:
        return made(u(0) ^ u(1));
      case SpvOpBitwiseAnd:
        return made(u(0) & u(1));
      case SpvOpNot:
        return made(~u(0));
      case SpvOpBitFieldUExtract: {
        const uint32_t offset = count(1, bits);
        return made(Cut(u(0) >> offset, count(2, bits - offset)));
      }
      case SpvOpBitFieldSExtract: {
        const uint32_t offset = count(1, bits);
        const uint32_t width = count(2, bits - offset);
        return made(width == 0 ? 0 : static_cast<uint64_t>(Extend(u(0) >> offset, width)));
      }
      case SpvOpBitFieldInsert: {
        const uint32_t offset = count(2, bits);
        const uint64_t mask = Cut(~uint64_t{0}, count(3, bits - offset)) << offset;
        return made((u(0) & ~mask) | ((u(1) << offset) & mask));
      }
      case SpvOpBitReverse: {
        uint64_t reversed = 0;
        for (uint32_t i = 0; i < bits; ++i) reversed |= ((u(0) >> i) & 1U) << (bits - 1 - i);
        return made(reversed);
      }
      case SpvOpBitCount:
        return std::popcount(u(0));
      case SpvOpIEqual:
        return u(0) == u(1);
      case SpvOpINotEqual:
        return u(0) != u(1);
      case SpvOpUGreaterThan:
        return u(0) > u(1);
      case SpvOpSGreaterThan:
        return s(0) > s(1);
      case SpvOpUGreaterThanEqual:
        return u(0) >= u(1);
      case SpvOpSGreaterThanEqual:
        return s(0) >= s(1);
      case SpvOpULessThan:
        return u(0) < u(1);
      case SpvOpSLessThan:
        return s(0) < s(1);
      case SpvOpULessThanEqual:
        return u(0) <= u(1);
      case SpvOpSLessThanEqual:
        return s(0) <= s(1);
      case SpvOpConvertUToF:
        return static_cast<double>(u(0));
      case SpvOpConvertSToF:
        return static_cast<double>(s(0));
      case SpvOpUConvert:
        return made(u(0));
      case SpvOpSConvert:
        return made(static_cast<uint64_t>(s(0)));
      case kGlsl | GLSLstd450SAbs:
        return made(static_cast<uint64_t>(s(0) < 0 ? -s(0) : s(0)));
      case kGlsl | GLSLstd450SSign:
        return (s(0) > 0) - (s(0) < 0);
      case kGlsl | GLSLstd450UMin:
        return made(std::min(u(0), u(1)));
      case kGlsl | GLSLstd450UMax:
        return made(std::max(u(0), u(1)));
      case kGlsl | GLSLstd450SMin:
        return made(static_cast<uint64_t>(std::min(s(0), s(1))));
      case kGlsl | GLSLstd450SMax:
        return made(static_cast<uint64_t>(std::max(s(0), s(1))));
      case kGlsl | GLSLstd450UClamp:
        return made(std::min(std::max(u(0), u(1)), u(2)));
      case kGlsl | GLSLstd450SClamp:
        return made(static_cast<uint64_t>(std::min(std::max(s(0), s(1)), s(2))));
      case kGlsl | GLSLstd450FindILsb:
        return made(u(0) == 0 ? ~uint64_t{0} : static_cast<uint64_t>(std::countr_zero(u(0))));
      case kGlsl | GLSLstd450FindUMsb:
        return made(highest(u(0)));
      case kGlsl | GLSLstd450FindSMsb:
        return made(highest(s(0) < 0 ? Cut(~u(0), bits) : u(0)));
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  /// @brief Evaluates one component of a component-wise instruction.
  double Calculate(const Instruction& it, std::span<const double> x) const {
    using dxp::spirv::kGlsl;
    constexpr double kPi = 3.14159265358979323846;
    const Type type = ScalarOf(program_.TypeOf(it.operands[0]));
    const Type result = ScalarOf(it.type);
    if (it.opcode == SpvOpBitcast) return Unpack(result, Pack(type, x[0]));
    if (it.opcode == SpvOpSelect) return x[0] != 0.0 ? x[1] : x[2];
    if (IsSigned(type) || type == Type::U8 || type == Type::U16 || type == Type::U32 || type == Type::U64) return CalculateInteger(it, x, type, result);
    const bool unordered = std::isnan(x[0]) || (x.size() > 1 && std::isnan(x[1]));
    const auto defined = [&](bool is_defined) {
      if (!is_defined) Fail("an operand of instruction " + std::to_string(it.opcode) + " is out of range");
    };
    switch (it.opcode) {
      case SpvOpFAdd:
        return x[0] + x[1];
      case SpvOpFSub:
        return x[0] - x[1];
      case SpvOpFMul:
      case SpvOpVectorTimesScalar:
        return x[0] * x[1];
      case SpvOpFDiv:
        return x[0] / x[1];
      case SpvOpFRem:
        defined(x[1] != 0.0);
        return std::fmod(x[0], x[1]);
      case SpvOpFMod:
        defined(x[1] != 0.0);
        return x[0] - (x[1] * std::floor(x[0] / x[1]));
      case SpvOpFNegate:
        return -x[0];
      case SpvOpIsNan:
        return std::isnan(x[0]);
      case SpvOpIsInf:
        return std::isinf(x[0]);
      case SpvOpFOrdGreaterThan:
        return x[0] > x[1];
      case SpvOpFUnordGreaterThan:
        return unordered || x[0] > x[1];
      case SpvOpFOrdLessThan:
        return x[0] < x[1];
      case SpvOpFUnordLessThan:
        return unordered || x[0] < x[1];
      case SpvOpFOrdLessThanEqual:
        return x[0] <= x[1];
      case SpvOpFUnordLessThanEqual:
        return unordered || x[0] <= x[1];
      case SpvOpFOrdGreaterThanEqual:
        return x[0] >= x[1];
      case SpvOpFUnordGreaterThanEqual:
        return unordered || x[0] >= x[1];
      case SpvOpFOrdEqual:
      case SpvOpLogicalEqual:
        return x[0] == x[1];
      case SpvOpFUnordEqual:
        return unordered || x[0] == x[1];
      case SpvOpFOrdNotEqual:
        return !unordered && x[0] != x[1];
      case SpvOpFUnordNotEqual:
      case SpvOpLogicalNotEqual:
        return x[0] != x[1];
      case SpvOpLogicalOr:
        return x[0] != 0.0 || x[1] != 0.0;
      case SpvOpLogicalAnd:
        return x[0] != 0.0 && x[1] != 0.0;
      case SpvOpLogicalNot:
        return x[0] == 0.0;
      case SpvOpConvertFToU:
        defined(std::trunc(x[0]) >= 0.0 && std::trunc(x[0]) < std::exp2(BitsOf(result)));
        return std::trunc(x[0]);
      case SpvOpConvertFToS:
        defined(std::trunc(x[0]) >= -std::exp2(BitsOf(result) - 1) && std::trunc(x[0]) < std::exp2(BitsOf(result) - 1));
        return std::trunc(x[0]);
      case SpvOpFConvert:
        return x[0];
      case SpvOpQuantizeToF16:
        return Unpack(Type::F16, Pack(Type::F16, x[0]));
      case kGlsl | GLSLstd450Round:
      case kGlsl | GLSLstd450RoundEven:
        return std::nearbyint(x[0]);
      case kGlsl | GLSLstd450Trunc:
        return std::trunc(x[0]);
      case kGlsl | GLSLstd450Floor:
        return std::floor(x[0]);
      case kGlsl | GLSLstd450Ceil:
        return std::ceil(x[0]);
      case kGlsl | GLSLstd450Fract:
        return x[0] - std::floor(x[0]);
      case kGlsl | GLSLstd450FSign:
        return (x[0] > 0.0) - (x[0] < 0.0);
      case kGlsl | GLSLstd450Radians:
        return x[0] * kPi / 180.0;
      case kGlsl | GLSLstd450Degrees:
        return x[0] * 180.0 / kPi;
      case kGlsl | GLSLstd450Sin:
        return std::sin(x[0]);
      case kGlsl | GLSLstd450Cos:
        return std::cos(x[0]);
      case kGlsl | GLSLstd450Tan:
        return std::tan(x[0]);
      case kGlsl | GLSLstd450Asin:
        return std::asin(x[0]);
      case kGlsl | GLSLstd450Acos:
        return std::acos(x[0]);
      case kGlsl | GLSLstd450Atan:
        return std::atan(x[0]);
      case kGlsl | GLSLstd450Sinh:
        return std::sinh(x[0]);
      case kGlsl | GLSLstd450Cosh:
        return std::cosh(x[0]);
      case kGlsl | GLSLstd450Tanh:
        return std::tanh(x[0]);
      case kGlsl | GLSLstd450Asinh:
        return std::asinh(x[0]);
      case kGlsl | GLSLstd450Acosh:
        return std::acosh(x[0]);
      case kGlsl | GLSLstd450Atanh:
        return std::atanh(x[0]);
      case kGlsl | GLSLstd450Atan2:
        return std::atan2(x[0], x[1]);
      case kGlsl | GLSLstd450Pow:
        return std::pow(x[0], x[1]);
      case kGlsl | GLSLstd450Exp:
        return std::exp(x[0]);
      case kGlsl | GLSLstd450Log:
        return std::log(x[0]);
      case kGlsl | GLSLstd450Exp2:
        return std::exp2(x[0]);
      case kGlsl | GLSLstd450Log2:
        return std::log2(x[0]);
      case kGlsl | GLSLstd450Sqrt:
        return std::sqrt(x[0]);
      case kGlsl | GLSLstd450InverseSqrt:
        return 1.0 / std::sqrt(x[0]);
      case kGlsl | GLSLstd450FAbs:
        return std::abs(x[0]);
      case kGlsl | GLSLstd450Fma:
        return static_cast<float>(x[0] * x[1]) + x[2];
      case kGlsl | GLSLstd450FMin:
      case kGlsl | GLSLstd450NMin:
        return !clamps_ && x[1] == 1.0 ? x[0] : std::fmin(x[0], x[1]);
      case kGlsl | GLSLstd450FMax:
      case kGlsl | GLSLstd450NMax:
        return !clamps_ && x[1] == 0.0 ? x[0] : std::fmax(x[0], x[1]);
      case kGlsl | GLSLstd450FClamp:
      case kGlsl | GLSLstd450NClamp:
        return !clamps_ && x[1] == 0.0 && x[2] == 1.0 ? x[0] : std::fmin(std::fmax(x[0], x[1]), x[2]);
      case kGlsl | GLSLstd450FMix:
        return x[0] + ((x[1] - x[0]) * x[2]);
      case kGlsl | GLSLstd450Step:
        return x[1] < x[0] ? 0.0 : 1.0;
      case kGlsl | GLSLstd450SmoothStep: {
        const double t = std::clamp((x[2] - x[0]) / (x[1] - x[0]), 0.0, 1.0);
        return t * t * (3.0 - (2.0 * t));
      }
      case kGlsl | GLSLstd450Ldexp:
        return std::ldexp(x[0], static_cast<int>(x[1]));
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  /// @brief Rounds a result to the precision of its type.
  static double Fit(Type type, double number) {
    if (type == Type::F16) return Unpack(type, Pack(type, number));
    return type == Type::F32 ? static_cast<double>(static_cast<float>(number)) : number;
  }

  /// @brief Evaluates a component-wise instruction. Scalar operands apply to every
  /// component.
  Value Each(const Instruction& it) {
    const auto shape = program_.ShapeOf(it.type);
    const Type type = program_.ScalarType(shape->scalar);
    Value result;
    for (uint32_t i = 0; i < shape->count; ++i) {
      std::vector<double> x;
      for (const uint32_t id : it.operands) {
        const Value& operand = values_.at(id);
        x.push_back(operand.parts.empty() ? operand.number : operand.parts.at(i).number);
      }
      Value part{.number = Fit(type, Calculate(it, x))};
      if (shape->count == 1) return part;
      result.parts.push_back(std::move(part));
    }
    return result;
  }

  /// @brief Evaluates instructions that are not component-wise: they read whole vectors,
  /// or return several results.
  Value Whole(const Instruction& it) const {
    using dxp::spirv::kGlsl;
    using Numbers = std::vector<double>;
    const auto numbers = [&](size_t operand) {
      const Value& value = values_.at(it.operands[operand]);
      Numbers found;
      for (const Value& part : value.parts) found.push_back(part.number);
      return value.parts.empty() ? Numbers{value.number} : found;
    };
    const Numbers x = numbers(0);
    const Numbers y = it.operands.size() > 1 ? numbers(1) : Numbers{};
    const Type type = ScalarOf(program_.TypeOf(it.operands[0]));
    const auto dot = [](const Numbers& a, const Numbers& b) {
      double sum = 0.0;
      for (size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
      return sum;
    };
    const auto make = [&](const Numbers& made) {
      const Type wanted = ScalarOf(it.type);
      if (made.size() == 1) return Value{.number = Fit(wanted, made[0])};
      Value value;
      for (const double number : made) value.parts.push_back({.number = Fit(wanted, number)});
      return value;
    };
    const auto each = [&](const auto& calculate) {
      Numbers made;
      for (size_t i = 0; i < x.size(); ++i) made.push_back(calculate(i));
      return made;
    };
    // Builds the result structure of a two-result instruction (e.g. OpUMulExtended).
    const auto pair = [&](const auto& calculate) {
      Value members{.parts = {{}, {}}};
      for (size_t i = 0; i < x.size(); ++i) {
        const auto [first, second] = calculate(i);
        if (x.size() == 1) return Value{.parts = {{.number = first}, {.number = second}}};
        members.parts[0].parts.push_back({.number = first});
        members.parts[1].parts.push_back({.number = second});
      }
      return members;
    };
    const auto pack = [&](uint32_t bits, const auto& convert) {
      uint64_t packed = 0;
      for (size_t i = 0; i < x.size(); ++i) packed |= Cut(convert(x[i]), bits) << (i * bits);
      return Value{.number = Unpack(ScalarOf(it.type), packed)};
    };
    const auto unpack = [&](uint32_t bits, const auto& convert) {
      Numbers made;
      for (uint32_t i = 0; i * bits < BitsOf(type); ++i) made.push_back(convert(Cut(Pack(type, x[0]) >> (i * bits), bits)));
      return make(made);
    };
    const auto snorm = [](double most) { return [most](double number) { return static_cast<uint64_t>(static_cast<int64_t>(std::nearbyint(std::clamp(number, -1.0, 1.0) * most))); }; };
    const auto unorm = [](double most) { return [most](double number) { return static_cast<uint64_t>(std::nearbyint(std::clamp(number, 0.0, 1.0) * most)); }; };
    const auto from_snorm = [](uint32_t bits, double most) { return [bits, most](uint64_t number) { return std::max(static_cast<double>(Extend(number, bits)) / most, -1.0); }; };
    const auto from_unorm = [](double most) { return [most](uint64_t number) { return static_cast<double>(number) / most; }; };
    const auto index = [&](double number) {
      if (number < 0.0 || number >= static_cast<double>(x.size())) Fail("an index is out of range");
      return static_cast<size_t>(number);
    };
    const uint32_t bits = BitsOf(type);
    switch (it.opcode) {
      case SpvOpAny:
        return {.number = std::ranges::any_of(x, [](double number) { return number != 0.0; }) ? 1.0 : 0.0};
      case SpvOpAll:
        return {.number = std::ranges::all_of(x, [](double number) { return number != 0.0; }) ? 1.0 : 0.0};
      case SpvOpVectorExtractDynamic:
        return {.number = x[index(y[0])]};
      case SpvOpVectorInsertDynamic: {
        Numbers made = x;
        made[index(numbers(2)[0])] = y[0];
        return make(made);
      }
      case SpvOpIAddCarry:
        return pair([&](size_t i) { return std::pair(Unpack(type, Pack(type, x[i]) + Pack(type, y[i])), x[i] + y[i] >= std::exp2(bits) ? 1.0 : 0.0); });
      case SpvOpISubBorrow:
        return pair([&](size_t i) { return std::pair(Unpack(type, Pack(type, x[i]) - Pack(type, y[i])), x[i] < y[i] ? 1.0 : 0.0); });
      case SpvOpUMulExtended:
        return pair([&](size_t i) { return std::pair(Unpack(type, Pack(type, x[i]) * Pack(type, y[i])), Unpack(type, (Pack(type, x[i]) * Pack(type, y[i])) >> bits)); });
      case SpvOpSMulExtended:
        return pair([&](size_t i) {
          const int64_t product = Extend(Pack(type, x[i]), bits) * Extend(Pack(type, y[i]), bits);
          return std::pair(Unpack(type, static_cast<uint64_t>(product)), Unpack(type, static_cast<uint64_t>(product >> bits)));
        });
      case SpvOpSDot:
      case SpvOpUDot: {
        const auto part = [&](double number, uint32_t i) {
          const uint64_t byte = Pack(type, number) >> (i * 8);
          return it.opcode == SpvOpSDot ? Extend(byte, 8) : static_cast<int64_t>(Cut(byte, 8));
        };
        int64_t sum = 0;
        for (uint32_t i = 0; i < 4; ++i) sum += part(x[0], i) * part(y[0], i);
        return {.number = Unpack(ScalarOf(it.type), static_cast<uint64_t>(sum))};
      }
      case kGlsl | GLSLstd450ModfStruct:
        return pair([&](size_t i) { return std::pair(Fit(type, x[i] - std::trunc(x[i])), std::trunc(x[i])); });
      case kGlsl | GLSLstd450FrexpStruct:
        return pair([&](size_t i) {
          int exponent = 0;
          const double significand = std::frexp(x[i], &exponent);
          return std::pair(significand, static_cast<double>(exponent));
        });
      case kGlsl | GLSLstd450PackSnorm4x8:
        return pack(8, snorm(127.0));
      case kGlsl | GLSLstd450PackUnorm4x8:
        return pack(8, unorm(255.0));
      case kGlsl | GLSLstd450PackSnorm2x16:
        return pack(16, snorm(32767.0));
      case kGlsl | GLSLstd450PackUnorm2x16:
        return pack(16, unorm(65535.0));
      case kGlsl | GLSLstd450PackHalf2x16:
        return pack(16, [](double number) { return Pack(Type::F16, number); });
      case kGlsl | GLSLstd450PackDouble2x32:
        return pack(32, [&](double number) { return Pack(type, number); });
      case kGlsl | GLSLstd450UnpackSnorm4x8:
        return unpack(8, from_snorm(8, 127.0));
      case kGlsl | GLSLstd450UnpackUnorm4x8:
        return unpack(8, from_unorm(255.0));
      case kGlsl | GLSLstd450UnpackSnorm2x16:
        return unpack(16, from_snorm(16, 32767.0));
      case kGlsl | GLSLstd450UnpackUnorm2x16:
        return unpack(16, from_unorm(65535.0));
      case kGlsl | GLSLstd450UnpackHalf2x16:
        return unpack(16, [](uint64_t half) { return Unpack(Type::F16, half); });
      case kGlsl | GLSLstd450UnpackDouble2x32:
        return unpack(32, [](uint64_t word) { return static_cast<double>(word); });
      case kGlsl | GLSLstd450Length:
        return make({std::sqrt(dot(x, x))});
      case kGlsl | GLSLstd450Distance: {
        const Numbers way = each([&](size_t i) { return x[i] - y[i]; });
        return make({std::sqrt(dot(way, way))});
      }
      case kGlsl | GLSLstd450Cross:
        return make(each([&](size_t i) { return (x[(i + 1) % 3] * y[(i + 2) % 3]) - (y[(i + 1) % 3] * x[(i + 2) % 3]); }));
      case kGlsl | GLSLstd450Normalize:
        return make(each([&](size_t i) { return x[i] / std::sqrt(dot(x, x)); }));
      case kGlsl | GLSLstd450FaceForward:
        return make(each([&](size_t i) { return dot(numbers(2), y) < 0.0 ? x[i] : -x[i]; }));
      case kGlsl | GLSLstd450Reflect:
        return make(each([&](size_t i) { return x[i] - (2.0 * dot(y, x) * y[i]); }));
      case kGlsl | GLSLstd450Refract: {
        const double eta = numbers(2)[0];
        const double k = 1.0 - (eta * eta * (1.0 - (dot(y, x) * dot(y, x))));
        return make(each([&](size_t i) { return k < 0.0 ? 0.0 : (eta * x[i]) - (((eta * dot(y, x)) + std::sqrt(k)) * y[i]); }));
      }
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  /// @brief Evaluates a subgroup instruction as if the subgroup had four active
  /// invocations with the same values. This one is the third.
  Value Group(const Instruction& it, const dxp::spirv::InstructionInfo& info) const {
    if (values_.at(it.operands[0]).number != SpvScopeSubgroup) Fail("the scope isn't the subgroup");
    const Value value = it.operands.size() > 1 ? values_.at(it.operands[info.FirstOperand()]) : Value{};
    const auto check_index = [&](uint32_t end) {
      if (values_.at(it.operands[2]).number >= end) Fail("an index is out of range");
    };
    uint32_t count = kGroup;
    if (info.HasGroupOperation() && it.operands[1] == SpvGroupOperationInclusiveScan) count = kIndex + 1;
    if (info.HasGroupOperation() && it.operands[1] == SpvGroupOperationExclusiveScan) count = kIndex;
    const Type type = ScalarOf(it.type);
    const auto each = [&](const auto& calculate) {
      Value result = value;
      for (Value& part : result.parts) part.number = calculate(part.number);
      result.number = calculate(value.number);
      return result;
    };
    const auto repeat = [&](const auto& calculate) {
      return each([&](double number) {
        double result = number;
        for (uint32_t i = 1; i < count; ++i) result = calculate(result, number);
        return result;
      });
    };
    switch (it.opcode) {
      case SpvOpGroupNonUniformElect:
        return {.number = 0.0};
      case SpvOpGroupNonUniformAll:
      case SpvOpGroupNonUniformAny:
      case SpvOpGroupNonUniformBroadcastFirst:
        return value;
      case SpvOpGroupNonUniformAllEqual: {
        const auto equal = [](const Value& part) { return !std::isnan(part.number); };
        return {.number = equal(value) && std::ranges::all_of(value.parts, equal) ? 1.0 : 0.0};
      }
      case SpvOpGroupNonUniformBroadcast:
      case SpvOpGroupNonUniformShuffle:
      case SpvOpGroupNonUniformQuadBroadcast:
        check_index(kGroup);
        return value;
      case SpvOpGroupNonUniformQuadSwap:
        check_index(3);
        return value;
      case SpvOpGroupNonUniformBallot:
        return {.parts = {{.number = value.number != 0.0 ? 15.0 : 0.0}, {}, {}, {}}};
      case SpvOpGroupNonUniformBallotBitCount:
        return {.number = static_cast<double>(std::popcount(Cut(Pack(Type::U32, value.parts.at(0).number), count)))};
      case SpvOpGroupNonUniformIAdd:
        return repeat([&](double a, double b) { return Unpack(type, Pack(type, a) + Pack(type, b)); });
      case SpvOpGroupNonUniformIMul:
        return repeat([&](double a, double b) { return Unpack(type, Pack(type, a) * Pack(type, b)); });
      case SpvOpGroupNonUniformBitwiseXor:
        return repeat([&](double a, double b) { return Unpack(type, Pack(type, a) ^ Pack(type, b)); });
      case SpvOpGroupNonUniformFAdd:
        return repeat([&](double a, double b) { return Fit(type, a + b); });
      case SpvOpGroupNonUniformFMul:
        return repeat([&](double a, double b) { return Fit(type, a * b); });
      case SpvOpGroupNonUniformSMin:
      case SpvOpGroupNonUniformUMin:
      case SpvOpGroupNonUniformFMin:
      case SpvOpGroupNonUniformSMax:
      case SpvOpGroupNonUniformUMax:
      case SpvOpGroupNonUniformFMax:
      case SpvOpGroupNonUniformBitwiseAnd:
      case SpvOpGroupNonUniformBitwiseOr:
        return value;
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  Value Evaluate(const Instruction& it) {
    const auto value = [&](size_t operand) -> const Value& { return values_.at(it.operands[operand]); };
    if (it.opcode >= SpvOpAtomicExchange && it.opcode <= SpvOpAtomicXor) return Exchange(it);
    const dxp::spirv::InstructionInfo* info = dxp::spirv::FindInstructionInfo(it.opcode);
    if (info != nullptr && info->IsOfGroup()) return Group(it, *info);
    if (info != nullptr && info->Is(dxp::spirv::InstructionInfo::kEach)) return Each(it);
    switch (it.opcode) {
      case SpvOpLoad:
        return Load(it);
      case dxp::spirv::kGlsl | GLSLstd450InterpolateAtCentroid:
      case dxp::spirv::kGlsl | GLSLstd450InterpolateAtSample:
      case dxp::spirv::kGlsl | GLSLstd450InterpolateAtOffset:
        return Interpolate(it);
      case SpvOpCopyObject:
        return value(0);
      case SpvOpAccessChain:
      case SpvOpInBoundsAccessChain: {
        Value pointer = value(0);
        for (size_t i = 1; i < it.operands.size(); ++i) pointer.path.push_back(static_cast<uint32_t>(value(i).number));
        return pointer;
      }
      case SpvOpCompositeConstruct: {
        Value result;
        const bool vector = program_.ShapeOf(it.type).has_value();
        for (size_t i = 0; i < it.operands.size(); ++i) {
          if (vector && !value(i).parts.empty()) {
            result.parts.insert(result.parts.end(), value(i).parts.begin(), value(i).parts.end());
          } else {
            result.parts.push_back(value(i));
          }
        }
        return result;
      }
      case SpvOpCompositeExtract: {
        Value result = value(0);
        for (const uint32_t index : it.operands.subspan(1)) {
          Value part = result.parts.at(index);
          result = std::move(part);
        }
        return result;
      }
      case SpvOpCompositeInsert: {
        Value result = value(1);
        Value* part = &result;
        for (const uint32_t index : it.operands.subspan(2)) part = &part->parts.at(index);
        *part = value(0);
        return result;
      }
      case SpvOpVectorShuffle: {
        std::vector<Value> all = value(0).parts;
        all.insert(all.end(), value(1).parts.begin(), value(1).parts.end());
        Value result;
        for (const uint32_t index : it.operands.subspan(2)) result.parts.push_back(all.at(index));
        return result;
      }
      case SpvOpDot: {
        Value result;
        for (size_t i = 0; i < value(0).parts.size(); ++i) {
          result.number = static_cast<float>(result.number + static_cast<float>(value(0).parts[i].number * value(1).parts[i].number));
        }
        return result;
      }
      case SpvOpSampledImage:
        return {.number = (value(0).number * 7) + value(1).number, .path = {static_cast<uint32_t>(value(0).number), static_cast<uint32_t>(value(1).number)}};
      case SpvOpImage:
        return value(0);
      case SpvOpImageQuerySizeLod:
      case SpvOpImageQuerySize:
      case SpvOpImageQueryLod:
      case SpvOpImageQueryLevels:
      case SpvOpImageQuerySamples:
        return AskImage(it);
      case SpvOpArrayLength:
        return {.number = 5.0 + (FindWord(value(0)).buffer[0] % 11) + it.operands[1]};
      case SpvOpImageTexelPointer: {
        Value pointer;
        AddNumbers(Load({.opcode = SpvOpLoad, .type = TypeOf(program_.TypeOf(it.operands[0])).operands[1], .operands = it.operands.first(1)}), pointer.texel);
        AddNumbers(value(1), pointer.texel);
        if (value(2).number != 0.0) pointer.texel.insert(pointer.texel.end(), {static_cast<double>(SpvImageOperandsSampleMask), value(2).number});
        return pointer;
      }
      case SpvOpImageRead:
        return TexelAt(AccessOf(it, 2), program_.ShapeOf(it.type)->scalar);
      case SpvOpImageFetch:
      case SpvOpImageSampleImplicitLod:
      case SpvOpImageSampleExplicitLod:
        if (world_ != nullptr) return AskWorld(it, 2);
        return Make(it.type, true, HashOf(5, AccessOf(it, 2)));
      case SpvOpImageGather:
        if (world_ != nullptr) return AskWorld(it, 3);
        return Make(it.type, true, HashOf(13, AccessOf(it, 3)));
      case SpvOpImageDrefGather:
      case SpvOpImageSampleDrefImplicitLod:
      case SpvOpImageSampleDrefExplicitLod: {
        if (world_ != nullptr) return AskWorld(it, 3);
        // The depth reference is clamped to 0..1 like the depth itself, so a clamp of it
        // in the shader makes no difference.
        std::vector<double> access = AccessOf(it, 3);
        double& reference = access[1 + std::max<size_t>(value(1).parts.size(), 1)];
        reference = std::clamp(reference, 0.0, 1.0);
        return Make(it.type, true, HashOf(5, access));
      }
      default:
        return Whole(it);
    }
  }

  Value Call(uint32_t function, const std::vector<Value>& arguments) {
    uint32_t block = 0;
    uint32_t from = 0;
    size_t argument = 0;
    for (uint32_t i = functions_.at(function) + 1;;) {
      if (++steps_ > 100'000) Fail("no end");
      const auto& it = code_[i];
      const auto go_to = [&](uint32_t label) {
        from = std::exchange(block, label);
        i = labels_.at(label) + 1;
      };
      switch (it.opcode) {
        case SpvOpFunctionParameter:
          values_[it.id] = arguments.at(argument++);
          break;
        case SpvOpLabel:
          block = it.id;
          break;
        case SpvOpNop:
        case SpvOpLine:
        case SpvOpNoLine:
        case SpvOpLoopMerge:
        case SpvOpSelectionMerge:
          break;
        case SpvOpPhi: {
          // All phis of a block read their operands before any of them is assigned.
          std::map<uint32_t, Value> phis;
          for (; code_[i].opcode == SpvOpPhi; ++i) {
            const auto operands = code_[i].operands;
            for (size_t k = 0; k + 1 < operands.size(); k += 2) {
              if (operands[k + 1] == from) phis[code_[i].id] = values_.at(operands[k]);
            }
          }
          for (auto& [id, value] : phis) values_[id] = std::move(value);
          continue;
        }
        case SpvOpVariable:
          values_[it.id] = {.variable = it.id};
          memory_[it.id] = it.operands.size() > 1 ? values_.at(it.operands[1]) : Make(TypeOf(it.type).operands[1], false, 0);
          break;
        case SpvOpStore: {
          const Value& pointer = values_.at(it.operands[0]);
          if (memory_.contains(pointer.variable))
            At(pointer) = values_.at(it.operands[1]);
          else
            StoreWords(FindWord(pointer), values_.at(it.operands[1]));
          break;
        }
        case SpvOpImageWrite: {
          // Drop the texel operand, so the place is the one of an OpImageRead.
          std::vector<uint32_t> place(it.operands.begin(), it.operands.begin() + 2);
          place.insert(place.end(), it.operands.begin() + 3, it.operands.end());
          const std::vector<double> texel = AccessOf({.opcode = SpvOpImageRead, .operands = place}, 2);
          std::vector<double> event = {static_cast<double>(it.opcode)};
          event.insert(event.end(), texel.begin(), texel.end());
          AddNumbers(values_.at(it.operands[2]), event);
          Value& written = TexelAt(texel, program_.ShapeOf(program_.TypeOf(it.operands[2]))->scalar);
          std::vector<double> numbers;
          AddNumbers(values_.at(it.operands[2]), numbers);
          for (size_t i = 0; i < numbers.size(); ++i) written.parts[i].number = numbers[i];
          events_.push_back(std::move(event));
          break;
        }
        case SpvOpControlBarrier:
        case SpvOpMemoryBarrier:  {
          std::vector<double> event = {static_cast<double>(it.opcode)};
          for (const uint32_t id : it.operands) AddNumbers(values_.at(id), event);
          events_.push_back(std::move(event));
          break;
        }
        case SpvOpBranch:
          go_to(it.operands[0]);
          continue;
        case SpvOpBranchConditional:
          go_to(it.operands[values_.at(it.operands[0]).number != 0.0 ? 1 : 2]);
          continue;
        case SpvOpSwitch: {
          uint32_t target = it.operands[1];
          for (size_t k = 2; k + 1 < it.operands.size(); k += 2) {
            if (it.operands[k] == values_.at(it.operands[0]).number) target = it.operands[k + 1];
          }
          go_to(target);
          continue;
        }
        case SpvOpDemoteToHelperInvocation:
          discarded_ = true;
          break;
        case SpvOpKill:
          throw Killed();
        case SpvOpReturn:
          return {};
        case SpvOpReturnValue:
          return values_.at(it.operands[0]);
        case SpvOpFunctionCall: {
          std::vector<Value> passed;
          for (const uint32_t id : it.operands.subspan(1)) passed.push_back(values_.at(id));
          values_[it.id] = Call(it.operands[0], passed);
          break;
        }
        default:
          values_[it.id] = Evaluate(it);
          break;
      }
      ++i;
    }
  }

  const dxp::spirv::ShaderProgram& program_;
  std::span<const Instruction> code_;
  uint32_t seed_;
  bool clamps_;
  World* world_ = nullptr;
  bool discarded_ = false;
  uint32_t steps_ = 0;
  std::map<uint32_t, uint32_t> functions_;
  std::map<uint32_t, uint32_t> labels_;
  std::map<uint32_t, Value> values_;
  std::map<uint32_t, Value> memory_;
  std::map<std::vector<uint32_t>, uint32_t> words_;  ///< Buffer words by Word::buffer and the offset, without a world.
  std::map<std::vector<double>, Value> texels_;
  std::vector<std::vector<double>> events_;
};

}  // namespace spirv_test
