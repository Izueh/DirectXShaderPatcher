#include "dxp/spirv/step/common/Emit.hpp"

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <utility>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"

namespace dxp::spirv::step::common {
namespace {

constexpr uint32_t kVector = 5;  // A vector of 2 to 4 components, see Signature::takes.

/// @brief Operand and result types of an instruction. They are checked before
/// it is inserted, because DXP does not validate the patched module.
struct Signature {
  std::string_view op;
  /// @brief One letter per operand. These share one type: `f` float, `i`
  /// integer, `u` unsigned integer, `b` bool, `*` any number, `a` any number or
  /// bool, `s` a scalar of that type. These have a type of their own: `c` bool
  /// condition, `e` integer, `n` scalar integer, `x` scalar unsigned integer.
  std::string_view operands;
  /// @brief `=` for the type of the operands. A letter from above for another
  /// type: bool for `b`, otherwise `result_component_type`. `U`, `F` and `D` for
  /// 32-bit unsigned, 32-bit float and 64-bit float. `2` for a structure of two
  /// results.
  char result = '=';
  uint32_t takes = 0;  ///< Component count of the non-scalar operands, 0 for any, kVector for 2 to 4.
  uint32_t gives = 0;  ///< Component count of the result, 0 for that of the operands.
  uint32_t bits = 0;   ///< Bit width of the operands' type, 0 for any.
};

// `u` marks operands that the specification requires to be unsigned. `i` accepts
// either signedness, because most integer instructions define it by their opcode
// (e.g. UGreaterThan) and not by the type.
constexpr Signature kSignatures[] = {
    {"FNegate", "f"},
    {"FAdd", "ff"},
    {"FSub", "ff"},
    {"FMul", "ff"},
    {"FDiv", "ff"},
    {"FRem", "ff"},
    {"FMod", "ff"},
    {"Dot", "ff", '=', kVector, 1},
    {"SNegate", "i"},
    {"IAdd", "ii"},
    {"ISub", "ii"},
    {"IMul", "ii"},
    {"UDiv", "uu"},
    {"SDiv", "ii"},
    {"UMod", "uu"},
    {"SRem", "ii"},
    {"SMod", "ii"},
    {"ShiftRightLogical", "ii"},
    {"ShiftRightArithmetic", "ii"},
    {"ShiftLeftLogical", "ii"},
    {"BitwiseOr", "ii"},
    {"BitwiseXor", "ii"},
    {"BitwiseAnd", "ii"},
    {"Not", "i"},
    {"BitFieldInsert", "iinn", '=', 0, 0, 32},
    {"BitFieldSExtract", "inn", '=', 0, 0, 32},
    {"BitFieldUExtract", "inn", '=', 0, 0, 32},
    {"BitReverse", "i", '=', 0, 0, 32},
    {"BitCount", "i", '=', 0, 0, 32},
    {"IAddCarry", "uu", '2'},
    {"ISubBorrow", "uu", '2'},
    {"UMulExtended", "uu", '2'},
    {"SMulExtended", "ii", '2'},
    {"SDot", "ii", '=', 1, 1, 32},
    {"UDot", "uu", '=', 1, 1, 32},
    {"Any", "b", '=', kVector, 1},
    {"All", "b", '=', kVector, 1},
    {"LogicalEqual", "bb"},
    {"LogicalNotEqual", "bb"},
    {"LogicalOr", "bb"},
    {"LogicalAnd", "bb"},
    {"LogicalNot", "b"},
    {"Select", "caa"},
    {"IsNan", "f", 'b'},
    {"IsInf", "f", 'b'},
    {"IEqual", "ii", 'b'},
    {"INotEqual", "ii", 'b'},
    {"UGreaterThan", "ii", 'b'},
    {"SGreaterThan", "ii", 'b'},
    {"UGreaterThanEqual", "ii", 'b'},
    {"SGreaterThanEqual", "ii", 'b'},
    {"ULessThan", "ii", 'b'},
    {"SLessThan", "ii", 'b'},
    {"ULessThanEqual", "ii", 'b'},
    {"SLessThanEqual", "ii", 'b'},
    {"FOrdEqual", "ff", 'b'},
    {"FUnordEqual", "ff", 'b'},
    {"FOrdNotEqual", "ff", 'b'},
    {"FUnordNotEqual", "ff", 'b'},
    {"FOrdLessThan", "ff", 'b'},
    {"FUnordLessThan", "ff", 'b'},
    {"FOrdGreaterThan", "ff", 'b'},
    {"FUnordGreaterThan", "ff", 'b'},
    {"FOrdLessThanEqual", "ff", 'b'},
    {"FUnordLessThanEqual", "ff", 'b'},
    {"FOrdGreaterThanEqual", "ff", 'b'},
    {"FUnordGreaterThanEqual", "ff", 'b'},
    {"ConvertFToU", "f", 'u'},
    {"ConvertFToS", "f", 'i'},
    {"ConvertSToF", "i", 'f'},
    {"ConvertUToF", "i", 'f'},
    {"UConvert", "i", 'u'},
    {"SConvert", "i", 'i'},
    {"FConvert", "f", 'f'},
    {"QuantizeToF16", "f", '=', 0, 0, 32},
    {"Bitcast", "*", '*'},
    {"VectorExtractDynamic", "an", '=', kVector, 1},
    {"VectorInsertDynamic", "asn", '=', kVector},
    {"DPdx", "f", '=', 0, 0, 32},
    {"DPdy", "f", '=', 0, 0, 32},
    {"Fwidth", "f", '=', 0, 0, 32},
    {"DPdxFine", "f", '=', 0, 0, 32},
    {"DPdyFine", "f", '=', 0, 0, 32},
    {"FwidthFine", "f", '=', 0, 0, 32},
    {"DPdxCoarse", "f", '=', 0, 0, 32},
    {"DPdyCoarse", "f", '=', 0, 0, 32},
    {"FwidthCoarse", "f", '=', 0, 0, 32},
    {"GroupNonUniformElect", "", 'b', 0, 1},
    {"GroupNonUniformAll", "b", '=', 1, 1},
    {"GroupNonUniformAny", "b", '=', 1, 1},
    {"GroupNonUniformAllEqual", "a", 'b', 0, 1},
    {"GroupNonUniformBroadcast", "ax"},
    {"GroupNonUniformBroadcastFirst", "a"},
    {"GroupNonUniformBallot", "b", 'U', 1, 4},
    {"GroupNonUniformBallotBitCount", "u", '=', 4, 1, 32},
    {"GroupNonUniformShuffle", "ax"},
    {"GroupNonUniformIAdd", "i"},
    {"GroupNonUniformFAdd", "f"},
    {"GroupNonUniformIMul", "i"},
    {"GroupNonUniformFMul", "f"},
    {"GroupNonUniformSMin", "i"},
    {"GroupNonUniformUMin", "u"},
    {"GroupNonUniformFMin", "f"},
    {"GroupNonUniformSMax", "i"},
    {"GroupNonUniformUMax", "u"},
    {"GroupNonUniformFMax", "f"},
    {"GroupNonUniformBitwiseAnd", "i"},
    {"GroupNonUniformBitwiseOr", "i"},
    {"GroupNonUniformBitwiseXor", "i"},
    {"GroupNonUniformQuadBroadcast", "ax"},
    {"GroupNonUniformQuadSwap", "ax"},
    {"GLSL.Round", "f"},
    {"GLSL.RoundEven", "f"},
    {"GLSL.Trunc", "f"},
    {"GLSL.FAbs", "f"},
    {"GLSL.SAbs", "i"},
    {"GLSL.FSign", "f"},
    {"GLSL.SSign", "i"},
    {"GLSL.Floor", "f"},
    {"GLSL.Ceil", "f"},
    {"GLSL.Fract", "f"},
    {"GLSL.Radians", "f"},
    {"GLSL.Degrees", "f"},
    {"GLSL.Sin", "f"},
    {"GLSL.Cos", "f"},
    {"GLSL.Tan", "f"},
    {"GLSL.Asin", "f"},
    {"GLSL.Acos", "f"},
    {"GLSL.Atan", "f"},
    {"GLSL.Sinh", "f"},
    {"GLSL.Cosh", "f"},
    {"GLSL.Tanh", "f"},
    {"GLSL.Asinh", "f"},
    {"GLSL.Acosh", "f"},
    {"GLSL.Atanh", "f"},
    {"GLSL.Atan2", "ff"},
    {"GLSL.Pow", "ff"},
    {"GLSL.Exp", "f"},
    {"GLSL.Log", "f"},
    {"GLSL.Exp2", "f"},
    {"GLSL.Log2", "f"},
    {"GLSL.Sqrt", "f"},
    {"GLSL.InverseSqrt", "f"},
    {"GLSL.ModfStruct", "f", '2'},
    {"GLSL.FMin", "ff"},
    {"GLSL.UMin", "ii"},
    {"GLSL.SMin", "ii"},
    {"GLSL.FMax", "ff"},
    {"GLSL.UMax", "ii"},
    {"GLSL.SMax", "ii"},
    {"GLSL.FClamp", "fff"},
    {"GLSL.UClamp", "iii"},
    {"GLSL.SClamp", "iii"},
    {"GLSL.FMix", "fff"},
    {"GLSL.Step", "ff"},
    {"GLSL.SmoothStep", "fff"},
    {"GLSL.Fma", "fff"},
    {"GLSL.FrexpStruct", "f", '2'},
    {"GLSL.Ldexp", "fe"},
    {"GLSL.PackSnorm4x8", "f", 'U', 4, 1, 32},
    {"GLSL.PackUnorm4x8", "f", 'U', 4, 1, 32},
    {"GLSL.PackSnorm2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackUnorm2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackHalf2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackDouble2x32", "i", 'D', 2, 1, 32},
    {"GLSL.UnpackSnorm2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackUnorm2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackHalf2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackSnorm4x8", "i", 'F', 1, 4, 32},
    {"GLSL.UnpackUnorm4x8", "i", 'F', 1, 4, 32},
    {"GLSL.UnpackDouble2x32", "f", 'U', 1, 2, 64},
    {"GLSL.Length", "f", '=', 0, 1},
    {"GLSL.Distance", "ff", '=', 0, 1},
    {"GLSL.Cross", "ff", '=', 3},
    {"GLSL.Normalize", "f"},
    {"GLSL.FaceForward", "fff"},
    {"GLSL.Reflect", "ff"},
    {"GLSL.Refract", "ffs"},
    {"GLSL.FindILsb", "i", '=', 0, 0, 32},
    {"GLSL.FindSMsb", "i", '=', 0, 0, 32},
    {"GLSL.FindUMsb", "i", '=', 0, 0, 32},
    {"GLSL.NMin", "ff"},
    {"GLSL.NMax", "ff"},
    {"GLSL.NClamp", "fff"},
};

/// @brief An instruction that reads, writes or queries an image. Its operands are
/// the image, then the sampler, the coordinate and the depth reference if it takes
/// them, and last ImageGather's component, ImageWrite's texel or
/// ImageQuerySizeLod's level.
struct ImageInstruction {
  std::string_view op;
  size_t operands = 0;   ///< Plain operands, the image included. Image operands do not count.
  uint32_t allowed = 0;  ///< The image operands it accepts, a SpvImageOperandsMask.
  bool level = false;    ///< Accepts one more plain operand, which is the Lod.
  bool sampler = false;
  bool coordinate = true;
  bool reference = false;  ///< Compares with a depth reference (Dref).
  bool implicit = false;   ///< Derives the level of detail from the neighboring pixels.
};

constexpr uint32_t kImplicitOperands = SpvImageOperandsBiasMask | SpvImageOperandsConstOffsetMask | SpvImageOperandsMinLodMask;
constexpr uint32_t kExplicitOperands = SpvImageOperandsLodMask | SpvImageOperandsGradMask | SpvImageOperandsConstOffsetMask | SpvImageOperandsMinLodMask;
constexpr uint32_t kGatherOperands = SpvImageOperandsConstOffsetMask | SpvImageOperandsOffsetMask;

constexpr ImageInstruction kImageInstructions[] = {
    {.op = "ImageSampleImplicitLod", .operands = 3, .allowed = kImplicitOperands, .sampler = true, .implicit = true},
    {.op = "ImageSampleExplicitLod", .operands = 3, .allowed = kExplicitOperands, .level = true, .sampler = true},
    {.op = "ImageSampleDrefImplicitLod", .operands = 4, .allowed = kImplicitOperands, .sampler = true, .reference = true, .implicit = true},
    {.op = "ImageSampleDrefExplicitLod", .operands = 4, .allowed = kExplicitOperands, .level = true, .sampler = true, .reference = true},
    {.op = "ImageFetch", .operands = 2, .allowed = SpvImageOperandsLodMask | SpvImageOperandsConstOffsetMask | SpvImageOperandsSampleMask, .level = true},
    {.op = "ImageGather", .operands = 4, .allowed = kGatherOperands, .sampler = true},
    {.op = "ImageDrefGather", .operands = 4, .allowed = kGatherOperands, .sampler = true, .reference = true},
    {.op = "ImageRead", .operands = 2, .allowed = SpvImageOperandsSampleMask},
    {.op = "ImageWrite", .operands = 3, .allowed = SpvImageOperandsSampleMask},
    {.op = "ImageQuerySizeLod", .operands = 2, .coordinate = false},
    {.op = "ImageQuerySize", .operands = 1, .coordinate = false},
    {.op = "ImageQueryLod", .operands = 3, .sampler = true, .implicit = true},
    {.op = "ImageQueryLevels", .operands = 1, .coordinate = false},
    {.op = "ImageQuerySamples", .operands = 1, .coordinate = false},
};

// ImageOperand values are written to the module without a conversion.
static_assert(static_cast<uint32_t>(ImageOperand::Bias) == SpvImageOperandsBiasMask && static_cast<uint32_t>(ImageOperand::Lod) == SpvImageOperandsLodMask && static_cast<uint32_t>(ImageOperand::Grad) == SpvImageOperandsGradMask && static_cast<uint32_t>(ImageOperand::ConstOffset) == SpvImageOperandsConstOffsetMask && static_cast<uint32_t>(ImageOperand::Offset) == SpvImageOperandsOffsetMask && static_cast<uint32_t>(ImageOperand::Sample) == SpvImageOperandsSampleMask && static_cast<uint32_t>(ImageOperand::MinLod) == SpvImageOperandsMinLodMask);

uint32_t MaskOf(ImageOperand operand) { return static_cast<uint32_t>(operand); }

/// @brief Counts the operands without an `image_operand`. Those with one follow
/// them, see ValidateImageOperands().
size_t CountPlainOperands(const EmitOperand& value) {
  return static_cast<size_t>(std::ranges::count_if(value.operands, [](const EmitOperand& operand) { return !operand.image_operand; }));
}

/// @brief An instruction that has a side effect, takes a pointer, or whose result
/// depends on where it runs. One without a result can only be an entry of `emit`.
/// The operands of image instructions are in kImageInstructions.
struct Effect {
  std::string_view op;
  size_t operands = 0;
  size_t optional = 0;  ///< How many more it accepts, for the location in a buffer or a texture.
  bool has_value = false;
  bool only_reads = false;  ///< Has no side effect. Its position still matters for writable memory, see EmitReadsWritable().
  std::expected<EmittedValue, std::string> (*make)(const EmitOperand& value, const EmitContext& ctx) = nullptr;
};

std::expected<EmittedValue, std::string> EmitLoadOutput(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitStoreOutput(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitKill(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitInterpolate(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitImage(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitLoad(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitStore(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitArrayLength(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitAtomic(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitBarrier(const EmitOperand& value, const EmitContext& ctx);

constexpr Effect kEffects[] = {
    {.op = "Nop", .make = [](const EmitOperand&, const EmitContext& ctx) -> std::expected<EmittedValue, std::string> {
       ctx.program.Insert(ctx.before, SpvOpNop, 0, {}, ctx.owner);
       return EmittedValue{};
     }},
    {.op = "Kill", .operands = 1, .make = EmitKill},
    {.op = "LoadOutput", .operands = 1, .has_value = true, .make = EmitLoadOutput},
    {.op = "StoreOutput", .operands = 2, .make = EmitStoreOutput},
    {.op = "GLSL.InterpolateAtCentroid", .operands = 1, .has_value = true, .only_reads = true, .make = EmitInterpolate},
    {.op = "GLSL.InterpolateAtSample", .operands = 2, .has_value = true, .only_reads = true, .make = EmitInterpolate},
    {.op = "GLSL.InterpolateAtOffset", .operands = 2, .has_value = true, .only_reads = true, .make = EmitInterpolate},
    // Not `only_reads`: EmitReadsWritable() does not cover images, so a read of a
    // storage image always stays at the matched instruction.
    {.op = "ImageRead", .has_value = true, .make = EmitImage},
    {.op = "ImageWrite", .make = EmitImage},
    {.op = "RawBufferLoad", .operands = 2, .optional = 1, .has_value = true, .only_reads = true, .make = EmitLoad},
    {.op = "RawBufferStore", .operands = 3, .optional = 1, .make = EmitStore},
    {.op = "Load", .operands = 1, .has_value = true, .only_reads = true, .make = EmitLoad},
    {.op = "Store", .operands = 2, .make = EmitStore},
    {.op = "ArrayLength", .operands = 1, .has_value = true, .only_reads = true, .make = EmitArrayLength},
    {.op = "AtomicExchange", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicCompareExchange", .operands = 3, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicIAdd", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicSMin", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicUMin", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicSMax", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicUMax", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicAnd", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicOr", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "AtomicXor", .operands = 2, .optional = 2, .has_value = true, .make = EmitAtomic},
    {.op = "ControlBarrier", .operands = 3, .make = EmitBarrier},
    {.op = "MemoryBarrier", .operands = 2, .make = EmitBarrier},
};

constexpr std::string_view kConstruct = "CompositeConstruct";

const Effect* FindEffect(std::string_view op) {
  const auto* found = std::ranges::find(kEffects, op, &Effect::op);
  return found != std::end(kEffects) ? found : nullptr;
}

const ImageInstruction* FindImageInstruction(std::string_view op) {
  const auto* found = std::ranges::find(kImageInstructions, op, &ImageInstruction::op);
  return found != std::end(kImageInstructions) ? found : nullptr;
}

const Signature* FindSignature(std::string_view op) {
  const auto* found = std::ranges::find(kSignatures, op, &Signature::op);
  return found != std::end(kSignatures) ? found : nullptr;
}

/// @brief Whether a scalar type fits an operand letter of Signature.
bool IsOfKind(ComponentType type, char kind) {
  switch (type) {
    case ComponentType::F16:
    case ComponentType::F32:
    case ComponentType::F64:
      return kind == 'f' || kind == '*' || kind == 'a' || kind == 's';
    case ComponentType::U8:
    case ComponentType::U16:
    case ComponentType::U32:
    case ComponentType::U64:
      return kind != 'f' && kind != 'b' && kind != 'c';
    case ComponentType::I8:
    case ComponentType::I16:
    case ComponentType::I32:
    case ComponentType::I64:
      return kind != 'u' && kind != 'x' && kind != 'f' && kind != 'b' && kind != 'c';
    case ComponentType::I1:
      return kind == 'b' || kind == 'c' || kind == 'a' || kind == 's';
    default:
      return false;
  }
}

/// @brief Whether the operand's type is independent of the other operands.
bool HasOwnType(char kind) { return kind == 'c' || kind == 'e' || kind == 'n' || kind == 'x'; }

/// @brief Whether the operand is a scalar even when the others are vectors.
bool IsScalar(char kind) { return kind == 'n' || kind == 'x' || kind == 's'; }

/// @brief Whether the recipe has to name the result type, because neither the
/// opcode nor the operands determine it.
bool NeedsType(char result) { return result == 'f' || result == 'i' || result == 'u' || result == '*'; }

// GroupOperation values are written to the module without a conversion.
static_assert(static_cast<uint32_t>(GroupOperation::Reduce) == SpvGroupOperationReduce && static_cast<uint32_t>(GroupOperation::InclusiveScan) == SpvGroupOperationInclusiveScan && static_cast<uint32_t>(GroupOperation::ExclusiveScan) == SpvGroupOperationExclusiveScan);

uint32_t BitsOf(ComponentType type) {
  switch (type) {
    case ComponentType::I8:
    case ComponentType::U8:
      return 8;
    case ComponentType::I16:
    case ComponentType::U16:
    case ComponentType::F16:
      return 16;
    case ComponentType::I64:
    case ComponentType::U64:
    case ComponentType::F64:
      return 64;
    default:
      return 32;
  }
}

/// @brief Returns the id of a scalar type. Only bool and 32-bit types are added
/// when the module lacks them: any other width needs a capability, and with it a
/// feature that the host may not have enabled.
std::expected<uint32_t, std::string> FindOrAddType(ShaderProgram& program, ComponentType type) {
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == SpvOpFunction) break;
    if (instruction.id != 0 && program.ScalarType(instruction.id) == type) return instruction.id;
  }
  switch (type) {
    case ComponentType::I1:
      return program.AddType(SpvOpTypeBool, {});
    case ComponentType::I32:
      return program.AddType(SpvOpTypeInt, {32, 1});
    case ComponentType::U32:
      return program.AddType(SpvOpTypeInt, {32, 0});
    case ComponentType::F32:
      return program.AddType(SpvOpTypeFloat, {32});
    default:
      return std::unexpected("the module doesn't have the type");
  }
}

/// @brief Whether GLSL.std.450 defines the function for 16- and 32-bit floats
/// only, which holds for the angle, trigonometric and exponential functions.
bool HasNoDoubles(uint32_t opcode) {
  return opcode >= (kGlsl | GLSLstd450Radians) && opcode <= (kGlsl | GLSLstd450Log2);
}

EmittedValue MakeConstant(ShaderProgram& program, const std::vector<double>& numbers, uint32_t scalar) {
  EmittedValue value{.components = {}, .scalar = scalar, .constant = true};
  for (const double number : numbers) value.components.push_back({program.AddConstant(scalar, number)});
  return value;
}

/// @brief Returns the capability that a group instruction requires.
SpvCapability CapabilityOfGroup(uint32_t opcode) {
  switch (opcode) {
    case SpvOpGroupNonUniformElect:
      return SpvCapabilityGroupNonUniform;
    case SpvOpGroupNonUniformAll:
    case SpvOpGroupNonUniformAny:
    case SpvOpGroupNonUniformAllEqual:
      return SpvCapabilityGroupNonUniformVote;
    case SpvOpGroupNonUniformBroadcast:
    case SpvOpGroupNonUniformBroadcastFirst:
    case SpvOpGroupNonUniformBallot:
    case SpvOpGroupNonUniformBallotBitCount:
      return SpvCapabilityGroupNonUniformBallot;
    case SpvOpGroupNonUniformShuffle:
      return SpvCapabilityGroupNonUniformShuffle;
    case SpvOpGroupNonUniformQuadBroadcast:
    case SpvOpGroupNonUniformQuadSwap:
      return SpvCapabilityGroupNonUniformQuad;
    default:
      return SpvCapabilityGroupNonUniformArithmetic;
  }
}

bool IsDerivative(uint32_t opcode) { return opcode >= SpvOpDPdx && opcode <= SpvOpFwidthCoarse; }

// These build the operand tree that a recipe would write in YAML.
EmitOperand MakeOp(std::string op, std::vector<EmitOperand> operands, std::optional<ComponentType> type = std::nullopt) {
  EmitOperand value;
  value.result_component_type = type;
  value.opcode = std::move(op);
  value.operands = std::move(operands);
  return value;
}

EmitOperand MakeNumber(double number) {
  EmitOperand value;
  value.constant = number;
  return value;
}

EmitOperand MakeCapture(std::string name) {
  EmitOperand value;
  value.capture = std::move(name);
  return value;
}

/// @brief A D3D instruction that is defined for every input where its SPIR-V
/// counterpart is not. It is expanded into several instructions.
struct Group {
  std::string_view name;
  ComponentType type = ComponentType::Invalid;  ///< Of the operands.
  size_t operands = 0;
  EmitOperand (*make)() = nullptr;  ///< Builds the expansion. It refers to the operands as the captures `a` and `b`.
};

/// @brief Builds the quotient or the remainder of D3D's udiv. Both are ~0 for a
/// divisor of 0.
template <SpvOp Opcode>
EmitOperand MakeDivision() {
  // OpUDiv and OpUMod have undefined behavior for a divisor of 0, and selecting
  // another result with OpSelect does not keep them from running, so the divisor
  // is replaced as well.
  const EmitOperand is_zero = MakeOp("IEqual", {MakeCapture("b"), MakeNumber(0.0)});
  const EmitOperand divisor = MakeOp("Select", {is_zero, MakeNumber(1.0), MakeCapture("b")});
  return MakeOp("Select", {is_zero, MakeNumber(4294967295.0), MakeOp(Opcode == SpvOpUDiv ? "UDiv" : "UMod", {MakeCapture("a"), divisor})});
}

constexpr Group kGroups[] = {
    // OpConvertFToS and OpConvertFToU have undefined behavior out of range. The
    // largest integers are not representable as floats, so the input is clamped to
    // the last float below them, and anything above selects the integer limit. NaN
    // becomes 0.
    {"ftoi", ComponentType::F32, 1, [] {
       const EmitOperand inside = MakeOp("GLSL.NClamp", {MakeCapture("a"), MakeNumber(-2147483648.0), MakeNumber(2147483520.0)});
       const EmitOperand above = MakeOp("FOrdGreaterThanEqual", {MakeCapture("a"), MakeNumber(2147483648.0)});
       const EmitOperand number = MakeOp("Select", {above, MakeNumber(2147483647.0), MakeOp("ConvertFToS", {inside}, ComponentType::I32)});
       return MakeOp("Select", {MakeOp("IsNan", {MakeCapture("a")}), MakeNumber(0.0), number});
     }},
    {"ftou", ComponentType::F32, 1, [] {
       // NClamp returns the lower limit for NaN, which is 0 here already.
       const EmitOperand inside = MakeOp("GLSL.NClamp", {MakeCapture("a"), MakeNumber(0.0), MakeNumber(4294967040.0)});
       const EmitOperand above = MakeOp("FOrdGreaterThanEqual", {MakeCapture("a"), MakeNumber(4294967296.0)});
       return MakeOp("Select", {above, MakeNumber(4294967295.0), MakeOp("ConvertFToU", {inside}, ComponentType::U32)});
     }},
    {"udiv", ComponentType::U32, 2, MakeDivision<SpvOpUDiv>},
    {"umod", ComponentType::U32, 2, MakeDivision<SpvOpUMod>},
};

const Group* FindGroup(std::string_view name) {
  const auto* found = std::ranges::find(kGroups, name, &Group::name);
  return found != std::end(kGroups) ? found : nullptr;
}

/// @brief Whether the value is a constant that takes the type of its use.
bool IsUntyped(const EmitOperand& value) { return value.constant && !value.component_type; }

std::expected<EmittedValue, std::string> Emit(const EmitOperand& value, const EmitContext& ctx);

/// @brief Selects the components that a swizzle names, all of them when it is empty.
template <typename T>
std::expected<std::vector<T>, std::string> Pick(const std::vector<T>& value, std::string_view components) {
  if (components.empty()) return value;
  std::vector<T> picked;
  for (const char component : components) {
    const size_t index = std::string_view("xyzw").find(component);
    if (index >= value.size()) return std::unexpected(std::format("a value of {} components has no '{}'", value.size(), component));
    picked.push_back(value[index]);
  }
  return picked;
}

/// @brief Emits a value. An untyped constant gets the type `scalar`, any other
/// value keeps its own, which the caller has to check.
std::expected<EmittedValue, std::string> EmitAs(const EmitOperand& value, uint32_t scalar, const EmitContext& ctx) {
  if (!IsUntyped(value)) return Emit(value, ctx);
  const auto numbers = ResolveConstantValues(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  return MakeConstant(ctx.program, *numbers, scalar);
}

/// @brief Resolves the handle of an `add_resource` step.
std::expected<const AddedResource*, std::string> FindAdded(const std::string& handle, const EmitContext& ctx) {
  const auto found = ctx.execution.resources.find(handle);
  if (found == ctx.execution.resources.end()) return std::unexpected(std::format("'{}' wasn't added, its step didn't run", handle));
  return &found->second;
}

/// @brief Loads an added input or a field of an added cbuffer.
std::expected<EmittedValue, std::string> EmitResource(const EmitOperand& value, const EmitContext& ctx) {
  const std::string& handle = value.cbuffer_field ? value.cbuffer_field->handle : value.handle;
  const auto resource = FindAdded(handle, ctx);
  if (!resource) return std::unexpected(resource.error());
  ShaderProgram& program = ctx.program;
  const auto load = [&](uint32_t type, uint32_t pointer) {
    const uint32_t id = program.Insert(ctx.before, SpvOpLoad, type, {pointer}, ctx.owner);
    return EmittedValue{.components = program.ComponentsOf(id), .scalar = program.ShapeOf(type)->scalar};
  };
  if ((*resource)->binding_class == BindingClass::Input && !value.cbuffer_field) {
    if ((*resource)->path.empty()) return load((*resource)->type, (*resource)->variable);
    std::vector<uint32_t> operands = {(*resource)->variable};
    for (const uint32_t index : (*resource)->path) operands.push_back(program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), index));
    return load((*resource)->type, program.Insert(ctx.before, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {(*resource)->storage, (*resource)->type}), std::move(operands), ctx.owner));
  }
  if ((*resource)->binding_class == BindingClass::Output && !value.cbuffer_field) return std::unexpected(std::format("'{}' is an output, only LoadOutput reads one", handle));
  if ((*resource)->binding_class != BindingClass::CBuffer || !value.cbuffer_field) return std::unexpected(std::format("'{}' has no value of its own", handle));
  const std::vector<dxp::CBufferField>& fields = (*resource)->layout.fields;
  const auto field = std::ranges::find(fields, value.cbuffer_field->field, &dxp::CBufferField::name);
  if (field == fields.end()) return std::unexpected(std::format("'{}' has no field '{}'", handle, value.cbuffer_field->field));
  const uint32_t member = static_cast<uint32_t>(field - fields.begin());
  const std::array path = {member};
  const uint32_t type = program.TypeAt((*resource)->type, path);
  const uint32_t pointer = program.AddType(SpvOpTypePointer, {SpvStorageClassUniform, type});
  const uint32_t index = program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), member);
  return load(type, program.Insert(ctx.before, SpvOpAccessChain, pointer, {(*resource)->variable, index}, ctx.owner));
}

// ── Images and samplers ─────────────────────────────────────────────────────

/// @brief Returns the instruction that defines an id, or nullptr.
const Instruction* FindDeclaration(const ShaderProgram& program, uint32_t id) {
  const uint32_t definition = program.FindDefinition(id);
  return definition != kNone ? &program.Instructions()[definition] : nullptr;
}

/// @brief Whether the module declares the Vulkan memory model. It has no Coherent
/// decoration: each access states its availability, visibility and scope itself.
bool HasVulkanMemoryModel(const ShaderProgram& program) {
  const auto globals = program.Instructions().first(program.FirstFunction());
  return std::ranges::any_of(globals, [](const Instruction& instruction) { return instruction.opcode == SpvOpMemoryModel && instruction.operands[1] == SpvMemoryModelVulkan; });
}

/// @brief Whether every entry point runs in workgroups. Vulkan allows the
/// Workgroup scope only in these stages and in tessellation control shaders.
bool HasWorkgroups(const ShaderProgram& program) {
  constexpr std::array kModels = {SpvExecutionModelGLCompute, SpvExecutionModelTaskEXT, SpvExecutionModelMeshEXT, SpvExecutionModelTaskNV, SpvExecutionModelMeshNV};
  const auto globals = program.Instructions().first(program.FirstFunction());
  return std::ranges::all_of(globals, [&](const Instruction& instruction) { return instruction.opcode != SpvOpEntryPoint || std::ranges::contains(kModels, instruction.operands[0]); });
}

/// @brief Whether a resource, or the pointer to one, is not dynamically uniform.
/// Some compilers decorate only the index with NonUniform, so the definition is
/// followed back to it.
bool IsNonUniform(const ShaderProgram& program, uint32_t id, size_t depth = 0) {
  constexpr size_t kMaxDepth = 8;
  if (program.FindDecoration(id, SpvDecorationNonUniform)) return true;
  const Instruction* made = FindDeclaration(program, id);
  if (made == nullptr || depth == kMaxDepth) return false;
  const bool follows = made->opcode == SpvOpLoad || made->opcode == SpvOpSampledImage || made->opcode == SpvOpImage || made->opcode == SpvOpCopyObject || made->opcode == SpvOpImageTexelPointer;
  const bool chain = made->opcode == SpvOpAccessChain || made->opcode == SpvOpInBoundsAccessChain;
  // Only operands that select a resource count: the base and the first index of an
  // access chain, the image and the sampler of an OpSampledImage, the image of an
  // OpImageTexelPointer. A coordinate does not make the image non-uniform.
  const size_t count = made->opcode == SpvOpSampledImage || chain ? 2 : follows ? 1
                                                                                : 0;
  return std::ranges::any_of(made->operands.first(std::min(count, made->operands.size())), [&](uint32_t operand) { return IsNonUniform(program, operand, depth + 1); });
}

/// @brief Inserts an instruction that accesses a resource or leads to an access.
/// Vulkan requires the pointer or image operand of the access to be decorated
/// with NonUniform when the resource is not dynamically uniform, so every id that
/// leads to the access is decorated.
uint32_t InsertAccess(bool non_uniform, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, const EmitContext& ctx) {
  const uint32_t id = ctx.program.Insert(ctx.before, opcode, type, std::move(operands), ctx.owner);
  if (non_uniform) ctx.program.AddDecoration(id, SpvDecorationNonUniform, {});
  return id;
}

/// @brief Adds an unsigned 32-bit constant, for an index, a scope or semantics.
uint32_t AddIndex(ShaderProgram& program, double index) { return program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), index); }

/// @brief Returns the scope a resource is coherent in, or nullopt when it is not
/// coherent. With the Vulkan memory model every access has to name that scope. For
/// a resource of the shader itself it is taken from the shader's own accesses.
std::optional<uint32_t> FindCoherentScope(uint32_t variable, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  for (const auto& [handle, resource] : ctx.execution.resources) {
    if (resource.variable == variable && !resource.own) return resource.globally_coherent ? std::optional<uint32_t>(SpvScopeQueueFamily) : std::nullopt;
  }
  for (const Instruction& instruction : program.Instructions().subspan(program.FirstFunction())) {
    const bool is_image = instruction.opcode == SpvOpImageRead || instruction.opcode == SpvOpImageWrite;
    if (!is_image && instruction.opcode != SpvOpLoad && instruction.opcode != SpvOpStore) continue;
    // The operand mask follows the pointer of a load, the pointer and value of a
    // store, or the image and coordinate, and for a write also the texel.
    const size_t at = (instruction.opcode == SpvOpLoad ? 1U : 2U) + (instruction.opcode == SpvOpImageWrite ? 1U : 0U);
    if (instruction.operands.size() <= at) continue;
    const uint32_t mask = instruction.operands[at];
    const uint32_t coherent = is_image ? SpvImageOperandsMakeTexelAvailableMask | SpvImageOperandsMakeTexelVisibleMask : SpvMemoryAccessMakePointerAvailableMask | SpvMemoryAccessMakePointerVisibleMask;
    if ((mask & coherent) == 0) continue;
    const auto part = program.FindVariable(program.Trace({instruction.operands[0]}));
    if (!part || part->variable != variable) continue;
    // The operands follow the mask in the order of its bits, so a sample index or
    // an alignment comes before the scope.
    const size_t scope = at + 1 + ((mask & (is_image ? SpvImageOperandsSampleMask : SpvMemoryAccessAlignedMask)) != 0 ? 1 : 0);
    if (scope >= instruction.operands.size()) continue;
    if (const auto number = program.ConstantValue({instruction.operands[scope]})) return static_cast<uint32_t>(*number);
  }
  return std::nullopt;
}

/// @brief An image, a sampler or a combined image sampler, added or captured.
struct Descriptor {
  std::string name;
  uint32_t type = 0;
  uint32_t pointer = 0;   ///< 0 when it is unknown, e.g. for an image that a function gets as a parameter.
  uint32_t loaded = 0;    ///< The loaded image or sampler, 0 when only the pointer is known.
  uint32_t variable = 0;  ///< 0 when it is unknown.
  bool non_uniform = false;
};

/// @brief Resolves an operand to a descriptor. When the capture is an
/// OpSampledImage, `sampler` selects which of its two operands is meant.
std::expected<Descriptor, std::string> FindDescriptor(const EmitOperand& operand, size_t index, bool sampler, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  Descriptor found{.name = operand.handle.empty() ? operand.capture : operand.handle};
  if (found.name.empty()) return std::unexpected(std::format("operand {} isn't a resource", index));
  const auto fail = [&] { return std::unexpected(std::format("'{}' isn't a {}", found.name, sampler ? "sampler" : "texture")); };
  if (!operand.handle.empty()) {
    const auto resource = FindAdded(found.name, ctx);
    if (!resource) return std::unexpected(resource.error());
    if (sampler ? (*resource)->binding_class != BindingClass::Sampler : (*resource)->binding_class != BindingClass::Texture && (*resource)->binding_class != BindingClass::TextureUav) return fail();
    found.type = (*resource)->type;
    found.pointer = found.variable = (*resource)->variable;
    return found;
  }
  const auto captured = ctx.resolve_pointer(found.name);
  if (!captured) return std::unexpected(captured.error());
  uint32_t id = captured->id;
  const Instruction* made = FindDeclaration(program, id);
  // The result of an OpSampledImage can only be used in its own block, so the rule
  // combines the image and the sampler again where it needs them.
  if (made != nullptr && made->opcode == SpvOpSampledImage) {
    id = made->operands[sampler ? 1 : 0];
    made = FindDeclaration(program, id);
  } else if (made != nullptr && made->opcode == SpvOpImageTexelPointer) {
    id = made->operands[0];
  }
  if (!captured->path.empty()) return fail();
  found.non_uniform = IsNonUniform(program, captured->id);
  const Instruction* type = FindDeclaration(program, program.TypeOf(id));
  if (type != nullptr && type->opcode == SpvOpTypePointer && type->operands[0] == SpvStorageClassUniformConstant) {
    found.pointer = id;
    type = FindDeclaration(program, type->operands[1]);
  } else {
    found.loaded = id;
    if (made != nullptr && made->opcode == SpvOpLoad) found.pointer = made->operands[0];
  }
  if (type == nullptr || (type->opcode != SpvOpTypeSampledImage && type->opcode != static_cast<uint32_t>(sampler ? SpvOpTypeSampler : SpvOpTypeImage))) return fail();
  found.type = type->id;
  if (const auto part = program.FindVariable(program.Trace({id, {}, captured->calls}))) found.variable = part->variable;
  return found;
}

/// @brief Returns the loaded image or sampler, inserting a load when only the
/// pointer is known.
uint32_t LoadDescriptor(const Descriptor& descriptor, const EmitContext& ctx) {
  return descriptor.loaded != 0 ? descriptor.loaded : InsertAccess(descriptor.non_uniform, SpvOpLoad, descriptor.type, {descriptor.pointer}, ctx);
}

/// @brief The operands of an OpTypeImage that decide which instructions, image
/// operands and coordinates are valid.
struct ImageType {
  uint32_t id = 0;
  uint32_t scalar = 0;
  uint32_t dim = 0;
  bool arrayed = false;
  bool multisampled = false;
  bool storage = false;
  uint32_t format = 0;

  [[nodiscard]] bool HasLevels() const { return !multisampled && dim != SpvDimBuffer; }
  /// @brief Component count of a coordinate without the array layer.
  [[nodiscard]] uint32_t Width() const { return dim == SpvDim1D || dim == SpvDimBuffer ? 1 : dim == SpvDim2D ? 2
                                                                                                             : 3; }
  /// @brief Component count of a coordinate with the array layer. A storage image
  /// that is an array of cubes has one component for both: layer * 6 + face.
  [[nodiscard]] uint32_t Coordinates() const { return Width() + (arrayed && !(storage && dim == SpvDimCube) ? 1 : 0); }
};

/// @brief Returns the image type of a descriptor, for a combined image sampler
/// that of its image.
std::expected<ImageType, std::string> FindImageType(const Descriptor& image, const ShaderProgram& program) {
  const Instruction* type = FindDeclaration(program, image.type);
  if (type->opcode == SpvOpTypeSampledImage) type = FindDeclaration(program, type->operands[0]);
  if (type == nullptr || type->opcode != SpvOpTypeImage) return std::unexpected(std::format("'{}' isn't a texture", image.name));
  if (type->operands[1] > SpvDimCube && type->operands[1] != SpvDimBuffer) return std::unexpected(std::format("'{}' is a kind of image that D3D doesn't have", image.name));
  // The Sampled operand is 1 for a sampled image and 2 for a storage image.
  return ImageType{.id = type->id, .scalar = type->operands[0], .dim = type->operands[1], .arrayed = type->operands[3] != 0, .multisampled = type->operands[4] != 0, .storage = type->operands[5] == 2, .format = type->operands[6]};
}

/// @brief Returns the minimum component count for the texel of an OpImageWrite.
/// Unknown can stand for any format, so it needs all 4.
uint32_t ComponentsOfFormat(uint32_t format) {
  switch (format) {
    case SpvImageFormatR32f:
    case SpvImageFormatR16f:
    case SpvImageFormatR16:
    case SpvImageFormatR8:
    case SpvImageFormatR16Snorm:
    case SpvImageFormatR8Snorm:
    case SpvImageFormatR32i:
    case SpvImageFormatR16i:
    case SpvImageFormatR8i:
    case SpvImageFormatR32ui:
    case SpvImageFormatR16ui:
    case SpvImageFormatR8ui:
    case SpvImageFormatR64ui:
    case SpvImageFormatR64i:
      return 1;
    case SpvImageFormatRg32f:
    case SpvImageFormatRg16f:
    case SpvImageFormatRg16:
    case SpvImageFormatRg8:
    case SpvImageFormatRg16Snorm:
    case SpvImageFormatRg8Snorm:
    case SpvImageFormatRg32i:
    case SpvImageFormatRg16i:
    case SpvImageFormatRg8i:
    case SpvImageFormatRg32ui:
    case SpvImageFormatRg16ui:
    case SpvImageFormatRg8ui:
      return 2;
    case SpvImageFormatR11fG11fB10f:
      return 3;
    default:
      return 4;
  }
}

/// @brief Checks that an instruction is valid for an image type.
std::expected<void, std::string> CheckImage(const ImageInstruction& instruction, uint32_t opcode, const std::string& name, const ImageType& type, const ShaderProgram& program) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}' {}", name, reason)); };
  const bool accesses = opcode == SpvOpImageRead || opcode == SpvOpImageWrite;
  if (accesses && !type.storage) return fail("isn't a UAV");
  if (accesses || opcode == SpvOpImageQuerySize) return accesses || type.storage || !type.HasLevels() ? std::expected<void, std::string>{} : fail("has levels of detail, ImageQuerySizeLod tells the size of one");
  if (opcode == SpvOpImageQuerySamples) return type.multisampled ? std::expected<void, std::string>{} : fail("has no samples");
  if (type.storage) return fail(instruction.sampler ? "is a UAV, which can't be sampled" : opcode == SpvOpImageFetch ? "is a UAV, ImageRead reads it"
                                                                                                                     : "is a UAV, which has no levels of detail");
  if (opcode == SpvOpImageFetch) return type.dim == SpvDimCube ? fail("is a cube, which can only be sampled") : std::expected<void, std::string>{};
  if (!type.HasLevels()) return fail(instruction.sampler ? "can't be sampled, ImageFetch reads it" : "has no levels of detail");
  const bool gathers = opcode == SpvOpImageGather || opcode == SpvOpImageDrefGather;
  if (gathers && type.dim != SpvDim2D && type.dim != SpvDimCube) return fail("isn't a 2D texture or a cube, others can't be gathered");
  if (instruction.reference && type.dim == SpvDim3D) return fail("is a 3D texture, which can't be compared");
  if (instruction.sampler && opcode != SpvOpImageGather && opcode != SpvOpImageQueryLod && program.ScalarType(type.scalar) != ComponentType::F32) return std::unexpected("a texture of integers can't be sampled");
  return {};
}

/// @brief Emits an operand as one id of 32-bit floats, or of 32-bit integers of
/// either signedness. `is_constant`: the specification requires a constant
/// instruction there, e.g. for ConstOffset.
std::expected<uint32_t, std::string> EmitNumbers(const EmitOperand& value, size_t index, bool is_float, uint32_t width, bool is_constant, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const uint32_t number = program.AddType(is_float ? SpvOpTypeFloat : SpvOpTypeInt, is_float ? std::vector{32U} : std::vector{32U, 1U});
  auto emitted = EmitAs(value.operands[index], number, ctx);
  if (!emitted) return std::unexpected(emitted.error());
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': operand {} {}", value.opcode, index, reason)); };
  const ComponentType type = program.ScalarType(emitted->scalar);
  if (is_float ? type != ComponentType::F32 : type != ComponentType::I32 && type != ComponentType::U32) return fail("has the wrong type");
  if (emitted->components.size() != width && (!emitted->constant || emitted->components.size() != 1)) return fail(std::format("has {} components, not {}", emitted->components.size(), width));
  if (is_constant && !emitted->constant) {
    // A constant of the shader can be a component of a larger one. Extracting it
    // would not give a constant instruction, so its numbers are declared anew.
    std::vector<double> numbers;
    for (const Component& component : emitted->components) {
      const auto part = program.ConstantValue(program.Trace(component));
      if (!part) return fail("isn't a constant");
      numbers.push_back(*part);
    }
    emitted = MakeConstant(program, numbers, emitted->scalar);
  }
  return ComposeValue(*emitted, width, ctx);
}

/// @brief Returns the number of an operand that is a constant of the recipe or of
/// the shader, or nullopt.
std::optional<double> FindNumber(const EmitOperand& operand, const EmittedValue& emitted, const EmitContext& ctx) {
  // Queries of the program do not see a constant of the recipe before Commit().
  if (operand.constant) return ResolveConstantValues(*operand.constant, ctx.execution.variables)->at(0);
  return ctx.program.ConstantValue(ctx.program.Trace(emitted.components[0]));
}

/// @brief Operand ids by their bit of SpvImageOperandsMask. The specification
/// orders the operands after the mask by these bits, and so does the map.
using ImageOperandIds = std::map<uint32_t, std::vector<uint32_t>>;

/// @brief Checks that the image operands are valid for the image type.
std::expected<void, std::string> CheckImageOperands(const EmitOperand& value, const ImageInstruction& instruction, const std::string& name, const ImageType& type) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}' {}", name, reason)); };
  bool has_sample = false;
  for (size_t i = instruction.operands; i < value.operands.size(); ++i) {
    // The optional plain operand is the level, see ImageInstruction::level.
    const ImageOperand kind = value.operands[i].image_operand.value_or(ImageOperand::Lod);
    const bool offset = kind == ImageOperand::ConstOffset || kind == ImageOperand::Offset;
    has_sample |= kind == ImageOperand::Sample;
    if (!offset && kind != ImageOperand::Sample && !type.HasLevels()) return fail("has no levels of detail");
    if (offset && type.dim == SpvDimCube) return fail("is a cube, which has no offsets");
    if (offset && type.dim == SpvDimBuffer) return fail("is a buffer, which has no offsets");
    if (kind == ImageOperand::Sample && !type.multisampled) return fail("has no samples");
  }
  if (type.multisampled && (instruction.allowed & SpvImageOperandsSampleMask) != 0 && !has_sample) return fail("has samples, so it needs the image_operand Sample");
  return {};
}

/// @brief Emits the image operands and declares the capabilities they need.
std::expected<ImageOperandIds, std::string> EmitImageOperands(const EmitOperand& value, const ImageInstruction& instruction, const ImageType& type, const EmitContext& ctx) {
  ImageOperandIds found;
  for (size_t i = instruction.operands; i < value.operands.size(); ++i) {
    const ImageOperand kind = value.operands[i].image_operand.value_or(ImageOperand::Lod);
    const bool offset = kind == ImageOperand::ConstOffset || kind == ImageOperand::Offset;
    const uint32_t width = offset || kind == ImageOperand::Grad ? type.Width() : 1;
    // The level is a float for a sampling instruction and an integer for a fetch.
    const auto id = EmitNumbers(value, i, !offset && kind != ImageOperand::Sample && instruction.sampler, width, kind == ImageOperand::ConstOffset, ctx);
    if (!id) return std::unexpected(id.error());
    found[MaskOf(kind)].push_back(*id);
  }
  if (found.contains(SpvImageOperandsOffsetMask)) ctx.program.AddCapability(SpvCapabilityImageGatherExtended);
  if (found.contains(SpvImageOperandsMinLodMask)) ctx.program.AddCapability(SpvCapabilityMinLod);
  return found;
}

/// @brief Rejects an access that NonWritable or NonReadable forbids. For a buffer
/// the decoration can also be on the accessed `member` of its `block`.
std::expected<void, std::string> CheckAccess(const std::string& name, uint32_t variable, uint32_t block, uint32_t member, bool reads, bool writes, const ShaderProgram& program) {
  const auto has = [&](uint32_t decoration) { return program.FindDecoration(variable, decoration) || (block != 0 && program.FindDecoration(block, decoration, member)); };
  if (writes && has(SpvDecorationNonWritable)) return std::unexpected(std::format("'{}' is read-only (NonWritable)", name));
  if (reads && has(SpvDecorationNonReadable)) return std::unexpected(std::format("'{}' can only be written (NonReadable)", name));
  return {};
}

/// @brief Emits an instruction that reads, writes or queries an image. Atomics are
/// in EmitAtomic().
std::expected<EmittedValue, std::string> EmitImage(const EmitOperand& value, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const ImageInstruction& instruction = *FindImageInstruction(value.opcode);
  const uint32_t opcode = FindInstructionInfo(value.opcode)->opcode;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  const auto image = FindDescriptor(value.operands[0], 0, false, ctx);
  if (!image) return fail(image.error());
  const auto type = FindImageType(*image, program);
  if (!type) return fail(type.error());
  if (auto valid = CheckImage(instruction, opcode, image->name, *type, program); !valid) return fail(valid.error());
  if (auto valid = CheckImageOperands(value, instruction, image->name, *type); !valid) return fail(valid.error());
  if (instruction.implicit && !program.IsPixelShader()) return fail("only a pixel shader has an implicit level of detail");
  const bool reads = opcode == SpvOpImageRead;
  const bool writes = opcode == SpvOpImageWrite;
  if (auto valid = CheckAccess(image->name, image->variable, 0, 0, reads, writes, program); !valid) return fail(valid.error());

  size_t next = instruction.sampler ? 2 : 1;
  std::vector<uint32_t> operands = {0};  // The image, filled in below.
  if (instruction.coordinate) {
    const auto at = EmitNumbers(value, next++, instruction.sampler, opcode == SpvOpImageQueryLod ? type->Width() : type->Coordinates(), false, ctx);
    if (!at) return std::unexpected(at.error());
    operands.push_back(*at);
  }

  // OpSampledImage must be in the block that consumes its result, so the rule
  // cannot reuse one from the shader and inserts its own.
  const bool combined = FindDeclaration(program, image->type)->opcode == SpvOpTypeSampledImage;
  operands[0] = LoadDescriptor(*image, ctx);
  if (instruction.sampler) {
    const auto sampler = FindDescriptor(value.operands[1], 1, true, ctx);
    if (!sampler) return fail(sampler.error());
    if (FindDeclaration(program, sampler->type)->opcode == SpvOpTypeSampledImage) {
      // OpImage extracts the image of a combined image sampler. Nothing extracts the
      // sampler, so it cannot be combined with another image.
      const bool same = combined && (sampler->loaded != 0 ? sampler->loaded == image->loaded : sampler->pointer == image->pointer);
      if (!same) return fail(std::format("the sampler of '{}' only works with its own image", sampler->name));
    } else {
      const uint32_t taken = combined ? InsertAccess(image->non_uniform, SpvOpImage, type->id, {operands[0]}, ctx) : operands[0];
      const uint32_t loaded = LoadDescriptor(*sampler, ctx);
      operands[0] = InsertAccess(image->non_uniform || sampler->non_uniform, SpvOpSampledImage, program.AddType(SpvOpTypeSampledImage, {type->id}), {taken, loaded}, ctx);
    }
  } else if (combined) {
    operands[0] = InsertAccess(image->non_uniform, SpvOpImage, type->id, {operands[0]}, ctx);
  }

  if (instruction.reference) {
    const auto reference = EmitNumbers(value, next++, true, 1, false, ctx);
    if (!reference) return std::unexpected(reference.error());
    operands.push_back(*reference);
  }
  if (opcode == SpvOpImageGather) {
    const auto component = EmitNumbers(value, next, false, 1, true, ctx);
    if (!component) return std::unexpected(component.error());
    if (const auto& constant = value.operands[next].constant) {
      const double number = ResolveConstantValues(*constant, ctx.execution.variables)->at(0);
      if (number < 0.0 || number > 3.0) return fail(std::format("operand {} is {}, not 0 to 3", next, number));
    }
    operands.push_back(*component);
  }
  if (opcode == SpvOpImageQuerySizeLod) {
    const auto level = EmitNumbers(value, next, false, 1, false, ctx);
    if (!level) return std::unexpected(level.error());
    operands.push_back(*level);
  }
  if (writes) {
    const uint32_t components = ComponentsOfFormat(type->format);
    const auto texel = EmitAs(value.operands[next], type->scalar, ctx);
    if (!texel) return texel;
    if (texel->scalar != type->scalar) return fail(std::format("the value has another type than '{}'", image->name));
    if (texel->components.size() != 1 && texel->components.size() < components) return fail(std::format("the value has {} components, the format of '{}' needs {}", texel->components.size(), image->name, components));
    operands.push_back(ComposeValue(*texel, texel->components.size() == 1 ? components : static_cast<uint32_t>(texel->components.size()), ctx));
  }

  auto more = EmitImageOperands(value, instruction, *type, ctx);
  if (!more) return std::unexpected(more.error());
  if ((reads || writes) && HasVulkanMemoryModel(program)) {
    // Other invocations can see the access, as in D3D. Without NonPrivateTexel it
    // would be private to the invocation, and barriers would not order it.
    (*more)[SpvImageOperandsNonPrivateTexelMask];
    if (const auto scope = FindCoherentScope(image->variable, ctx)) (*more)[reads ? SpvImageOperandsMakeTexelVisibleMask : SpvImageOperandsMakeTexelAvailableMask] = {AddIndex(program, *scope)};
  }
  if (!more->empty()) {
    const size_t mask = operands.size();
    operands.push_back(0);
    for (const auto& [bit, ids] : *more) {
      operands[mask] |= bit;
      operands.insert(operands.end(), ids.begin(), ids.end());
    }
  }

  if (type->storage && type->format == SpvImageFormatUnknown) {
    if (reads) program.AddCapability(SpvCapabilityStorageImageReadWithoutFormat);
    if (writes) program.AddCapability(SpvCapabilityStorageImageWriteWithoutFormat);
  }
  uint32_t scalar = type->scalar;
  uint32_t width = 4;
  if (opcode >= SpvOpImageQuerySizeLod && opcode <= SpvOpImageQuerySamples) {
    program.AddCapability(SpvCapabilityImageQuery);
    scalar = opcode == SpvOpImageQueryLod ? program.AddType(SpvOpTypeFloat, {32}) : program.AddType(SpvOpTypeInt, {32, 0});
    // The size of a cube is the width and height of a face.
    const uint32_t size = (type->dim == SpvDimCube ? 2 : type->Width()) + (type->arrayed ? 1 : 0);
    width = opcode == SpvOpImageQueryLod ? 2 : opcode == SpvOpImageQuerySizeLod || opcode == SpvOpImageQuerySize ? size
                                                                                                                 : 1;
  } else if (instruction.reference && opcode != SpvOpImageDrefGather) {
    width = 1;
  }
  if (writes) {
    program.Insert(ctx.before, opcode, 0, std::move(operands), ctx.owner);
    return EmittedValue{};
  }
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddVectorType(scalar, width), std::move(operands), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = scalar};
}

// ── Buffers and shared memory ───────────────────────────────────────────────

/// @brief The access chain indices of a number inside a type, and its scalar type.
struct NumberPath {
  std::vector<uint32_t> indices;
  uint32_t scalar = 0;
};

/// @brief Resolves a byte offset to the number that begins there, by the layout
/// decorations of the type (Offset, ArrayStride, MatrixStride). Fails for padding
/// and for an offset in the middle of a number.
std::expected<NumberPath, std::string> FindNumberAt(const ShaderProgram& program, uint32_t type_id, uint64_t offset) {
  const uint64_t whole = offset;
  const auto fail = [&] { return std::unexpected(std::format("there is no number at the offset {}", whole)); };
  NumberPath path;
  // MatrixStride and RowMajor decorate the member of the enclosing structure, not
  // the matrix type.
  uint32_t stride = 0;
  bool rows = false;
  constexpr size_t kMaxNesting = 255;  // SPIR-V's limit for structures, and for the indices of an access chain.
  while (path.indices.size() <= kMaxNesting) {
    const Instruction* type = FindDeclaration(program, type_id);
    if (type == nullptr) return fail();
    uint64_t index = 0;
    switch (type->opcode) {
      case SpvOpTypeStruct: {
        // The member with the highest offset up to the wanted one. Members do not have
        // to be declared in the order of their offsets.
        std::optional<uint32_t> member;
        uint32_t begin = 0;
        for (uint32_t i = 0; i < type->operands.size(); ++i) {
          const auto at = program.FindDecoration(type_id, SpvDecorationOffset, i);
          if (!at || *at > offset || (member && *at < begin)) continue;
          member = i;
          begin = *at;
        }
        if (!member) return fail();
        index = *member;
        offset -= begin;
        stride = program.FindDecoration(type_id, SpvDecorationMatrixStride, *member).value_or(0);
        rows = program.FindDecoration(type_id, SpvDecorationRowMajor, *member).has_value();
        type_id = type->operands[*member];
        break;
      }
      case SpvOpTypeArray:
      case SpvOpTypeRuntimeArray: {
        const uint32_t each = program.FindDecoration(type_id, SpvDecorationArrayStride).value_or(0);
        if (each == 0) return fail();
        index = offset / each;
        if (type->opcode == SpvOpTypeArray && static_cast<double>(index) >= program.ConstantValue({type->operands[1]}).value_or(0.0)) return fail();
        offset %= each;
        type_id = type->operands[0];
        break;
      }
      case SpvOpTypeMatrix: {
        const auto column = program.ShapeOf(type->operands[0]);
        if (!column || stride == 0) return fail();
        const uint32_t size = BitsOf(program.ScalarType(column->scalar)) / 8;
        // An access chain names the column first in both layouts. In a RowMajor
        // matrix the stride is between rows, and columns are one number apart.
        index = rows ? offset % stride / size : offset / stride;
        const uint64_t row = rows ? offset / stride : offset % stride / size;
        if (index >= type->operands[1] || row >= column->count || offset % stride % size != 0) return fail();
        path.indices.push_back(static_cast<uint32_t>(index));
        index = row;
        offset = 0;
        type_id = column->scalar;
        break;
      }
      default: {
        const auto shape = program.ShapeOf(type_id);
        if (!shape || program.ScalarType(shape->scalar) == ComponentType::I1) return fail();
        const uint32_t size = BitsOf(program.ScalarType(shape->scalar)) / 8;
        if (offset % size != 0 || offset / size >= shape->count) return fail();
        if (type->opcode == SpvOpTypeVector) path.indices.push_back(static_cast<uint32_t>(offset / size));
        path.scalar = shape->scalar;
        return path;
      }
    }
    if (index > std::numeric_limits<int32_t>::max()) return fail();
    path.indices.push_back(static_cast<uint32_t>(index));
  }
  return fail();
}

/// @brief The runtime array that is the only member of a raw or structured buffer.
/// `stride` is 0 when it is unknown.
struct BufferArray {
  uint32_t element = 0;
  uint32_t stride = 0;
};

std::optional<BufferArray> FindBufferArray(const ShaderProgram& program, uint32_t block) {
  const Instruction* type = FindDeclaration(program, block);
  if (type == nullptr || type->opcode != SpvOpTypeStruct || type->operands.size() != 1) return std::nullopt;
  type = FindDeclaration(program, type->operands[0]);
  if (type == nullptr || type->opcode != SpvOpTypeRuntimeArray) return std::nullopt;
  return BufferArray{.element = type->operands[0], .stride = program.FindDecoration(type->id, SpvDecorationArrayStride).value_or(0)};
}

/// @brief Whether an array consists of 32-bit numbers without gaps. Then a byte
/// offset divided by 4 is an index, even when it is not constant.
bool IsOfWords(const ShaderProgram& program, uint32_t element, uint32_t stride) {
  const ComponentType type = program.ScalarType(element);
  return stride == 4 && (type == ComponentType::U32 || type == ComponentType::I32 || type == ComponentType::F32);
}

/// @brief A location in memory: in an added buffer or one of the shader, or what a
/// captured pointer points to.
struct MemoryPlace {
  std::string name;
  uint32_t pointer = 0;
  uint32_t storage = 0;
  uint32_t variable = 0;  ///< 0 when it is unknown.
  uint32_t block = 0;     ///< The structure type of a buffer.
  uint32_t member = 0;    ///< The accessed member of the block.
  uint32_t scalar = 0;    ///< The type the recipe reads and writes, 0 for that of the module.
  bool non_uniform = false;
  // The remaining path from the pointer to the numbers.
  bool is_buffer = false;         ///< `offset` or `word` selects the number. Otherwise `type` is a number or a vector.
  std::vector<uint32_t> indices;  ///< Access chain ids from the pointer to `type`.
  uint32_t type = 0;
  std::vector<uint32_t> numbers;  ///< The vector components that a captured value consists of, empty for all.
  uint64_t offset = 0;            ///< In bytes from `type`.
  uint32_t word = 0;              ///< Id of an index into an array of words, used instead of `offset`.
};

/// @brief Returns a pointer to the whole buffer that a captured pointer leads into:
/// the variable, or an element of an array of buffers.
std::expected<uint32_t, std::string> PointToBlock(const std::string& name, uint32_t pointer, uint32_t variable, uint32_t storage, uint32_t block, bool non_uniform, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const Instruction* type = FindDeclaration(program, FindDeclaration(program, variable)->type);
  if (type->operands[1] == block) return variable;
  // Follow the access chains back to the variable. The first index after it selects
  // the buffer.
  uint32_t index = 0;
  uint32_t from = pointer;
  while (from != variable) {
    const Instruction* chain = FindDeclaration(program, from);
    if (chain == nullptr || (chain->opcode != SpvOpAccessChain && chain->opcode != SpvOpInBoundsAccessChain) || chain->operands.size() < 2) return std::unexpected(std::format("'{}' is in an array of buffers, and it isn't known here in which of them", name));
    index = chain->operands[1];
    from = chain->operands[0];
  }
  if (index == 0) return std::unexpected(std::format("'{}' is an array of buffers, not one of them", name));
  return InsertAccess(non_uniform, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {storage, block}), {variable, index}, ctx);
}

/// @brief Narrows a location from everything a load reads to the part that was
/// captured (e.g. `y` of a vector). Returns the indices to that part.
std::expected<std::vector<uint32_t>, std::string> EnterLoaded(MemoryPlace& place, const std::vector<Component>& value, ShaderProgram& program) {
  // The last index selects a component when the value is part of a vector. It goes
  // into `numbers`, so that `type` stays the vector.
  std::vector<uint32_t> way = value[0].path;
  if (!way.empty()) way.pop_back();
  const bool is_vector = !value[0].path.empty() && program.ShapeOf(program.TypeAt(place.type, way)).has_value();
  const auto is_there = [&](const Component& component) { return component.id == value[0].id && component.path.size() == way.size() + 1 && std::ranges::starts_with(component.path, way); };
  if (value.size() > 1 && (!is_vector || !std::ranges::all_of(value, is_there))) return std::unexpected(std::format("'{}' is made of parts of other values", place.name));
  if (is_vector) {
    for (const Component& component : value) place.numbers.push_back(component.path.back());
  } else {
    way = value[0].path;
  }
  for (const uint32_t index : way) place.indices.push_back(AddIndex(program, index));
  place.type = program.TypeAt(place.type, way);
  return way;
}

/// @brief Resolves operand 0 to memory. `whole`: the instruction takes a whole
/// buffer (RawBufferLoad, ArrayLength), so a captured pointer stands for all of its
/// buffer.
std::expected<MemoryPlace, std::string> FindMemory(const EmitOperand& operand, bool whole, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  MemoryPlace place{.name = operand.handle.empty() ? operand.capture : operand.handle};
  if (place.name.empty()) return std::unexpected("operand 0 isn't a buffer");
  if (!operand.handle.empty()) {
    const auto resource = FindAdded(place.name, ctx);
    if (!resource) return std::unexpected(resource.error());
    if ((*resource)->binding_class != BindingClass::RawResource && (*resource)->binding_class != BindingClass::StructuredResource) return std::unexpected(std::format("'{}' isn't a buffer", place.name));
    if (!whole) return std::unexpected(std::format("'{}' is a whole buffer, only RawBufferLoad and RawBufferStore take one", place.name));
    place.pointer = place.variable = (*resource)->variable;
    place.storage = (*resource)->storage;
    place.block = (*resource)->type;
    place.scalar = (*resource)->scalar;
    return place;
  }
  const auto captured = ctx.resolve_pointer(place.name);
  if (!captured) return std::unexpected(captured.error());
  place.pointer = captured->id;
  // A value that is loaded from memory stands for the pointer it is loaded from.
  const Instruction* made = FindDeclaration(program, captured->id);
  const bool loaded = made != nullptr && made->opcode == SpvOpLoad;
  if (loaded) place.pointer = made->operands[0];
  const Instruction* type = FindDeclaration(program, program.TypeOf(place.pointer));
  const auto fail = [&] { return std::unexpected(std::format("'{}' isn't {}", place.name, whole ? "a buffer" : "a pointer to a buffer or to shared memory")); };
  if (type == nullptr || type->opcode != SpvOpTypePointer) return fail();
  place.storage = type->operands[0];
  place.type = type->operands[1];
  place.non_uniform = IsNonUniform(program, place.pointer);
  const bool is_buffer = place.storage == SpvStorageClassStorageBuffer || place.storage == SpvStorageClassUniform;
  if (!is_buffer && (whole || (place.storage != SpvStorageClassWorkgroup && place.storage != SpvStorageClassImage))) return fail();
  std::vector<uint32_t> inside;
  if (!whole && loaded && program.ScalarType(program.TypeAt(made->type, captured->path)) != ComponentType::Invalid) {
    const auto value = ctx.resolve(place.name);
    if (!value) return std::unexpected(value.error());
    auto entered = EnterLoaded(place, value->components, program);
    if (!entered) return std::unexpected(entered.error());
    inside = std::move(*entered);
  }
  auto part = program.FindVariable(program.Trace({place.pointer, {}, captured->calls}));
  if (part) {
    if (part->exact) part->path.append_range(inside);
    place.variable = part->variable;
    const Instruction& variable = *FindDeclaration(program, part->variable);
    const Instruction* block = is_buffer ? program.FindDescriptorType(variable) : nullptr;
    if (block != nullptr && block->opcode == SpvOpTypeStruct) {
      place.block = block->id;
      // In an array of buffers the first index selects the buffer, the next one the
      // member.
      const bool is_array = FindDeclaration(program, variable.type)->operands[1] != block->id;
      if (part->path.size() > (is_array ? 1U : 0U)) place.member = part->path[is_array ? 1 : 0];
    }
  }
  if (!whole) return place;
  if (place.block == 0) return fail();
  const auto pointer = PointToBlock(place.name, place.pointer, place.variable, place.storage, place.block, place.non_uniform, ctx);
  if (!pointer) return std::unexpected(pointer.error());
  place.pointer = *pointer;
  return place;
}

/// @brief An element index or a byte offset. `number` is set when it is constant.
struct MemoryIndex {
  std::optional<double> number;
  EmittedValue value;
};

std::expected<MemoryIndex, std::string> EmitIndex(const EmitOperand& value, size_t index, const EmitContext& ctx) {
  auto emitted = EmitAs(value.operands[index], ctx.program.AddType(SpvOpTypeInt, {32, 0}), ctx);
  if (!emitted) return std::unexpected(emitted.error());
  const ComponentType type = ctx.program.ScalarType(emitted->scalar);
  if (type != ComponentType::I32 && type != ComponentType::U32) return std::unexpected(std::format("operand {} has the wrong type", index));
  if (emitted->components.size() != 1) return std::unexpected(std::format("operand {} has {} components, not one", index, emitted->components.size()));
  const auto number = FindNumber(value.operands[index], *emitted, ctx);
  if (number && *number < 0.0) return std::unexpected(std::format("operand {} is {}, below 0", index, *number));
  return MemoryIndex{.number = number, .value = std::move(*emitted)};
}

/// @brief Resolves the location that the leading operands name: a pointer alone, a
/// buffer and a byte offset, or a structured buffer, an element and a byte offset
/// in it. `indices`: the number of these operands after the first.
std::expected<MemoryPlace, std::string> FindPlace(const EmitOperand& value, size_t indices, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  auto place = FindMemory(value.operands[0], indices != 0, ctx);
  if (!place || indices == 0) return place;
  place->is_buffer = true;
  const auto array = FindBufferArray(program, place->block);
  // A StructuredBuffer<uint> has the same type as a raw buffer, so it counts as one.
  const bool structured = array && !IsOfWords(program, array->element, array->stride);
  if (structured != (indices == 2)) return std::unexpected(std::format("'{}' {}", place->name, structured ? "has elements, so it needs an element and an offset in it" : "has no elements, so it only needs an offset"));
  const auto offset = EmitIndex(value, indices, ctx);
  if (!offset) return std::unexpected(offset.error());
  place->type = place->block;
  bool words = array && !structured;
  if (structured) {
    const auto element = EmitIndex(value, 1, ctx);
    if (!element) return std::unexpected(element.error());
    const uint32_t id = element->number ? AddIndex(program, *element->number) : ComposeValue(element->value, 1, ctx);
    place->indices = {AddIndex(program, 0), id};
    place->type = array->element;
    if (offset->number && *offset->number >= array->stride) return std::unexpected(std::format("the offset {} is outside of an element of '{}', which has {} bytes", *offset->number, place->name, array->stride));
    const Instruction* element_type = FindDeclaration(program, array->element);
    words = element_type->opcode == SpvOpTypeArray && IsOfWords(program, element_type->operands[0], program.FindDecoration(element_type->id, SpvDecorationArrayStride).value_or(0));
  }
  if (offset->number) {
    place->offset = static_cast<uint64_t>(*offset->number);
    return place;
  }
  // The indices of an access chain depend on what is at the offset. An offset that is
  // not constant can only be converted to an index in an array of 32-bit numbers.
  if (!words) return std::unexpected(std::format("operand {} isn't a constant, which it has to be as '{}' has other things than an array of numbers of 4 bytes", indices, place->name));
  if (!structured) {
    place->indices = {AddIndex(program, 0)};
    place->type = array->element;
  } else {
    place->type = FindDeclaration(program, array->element)->operands[0];
  }
  const uint32_t number = program.AddType(SpvOpTypeInt, {32, 0});
  uint32_t bytes = ComposeValue(offset->value, 1, ctx);
  if (offset->value.scalar != number) bytes = program.Insert(ctx.before, SpvOpBitcast, number, {bytes}, ctx.owner);
  place->word = program.Insert(ctx.before, SpvOpShiftRightLogical, number, {bytes, AddIndex(program, 2)}, ctx.owner);
  return place;
}

/// @brief A pointer to a number, and the type of the number.
struct NumberPointer {
  uint32_t id = 0;
  uint32_t scalar = 0;
};

/// @brief Returns how many components are accessed when the recipe names none: all
/// that a pointer or a captured value has, one for an offset in a buffer.
size_t WidthOf(const MemoryPlace& place, const ShaderProgram& program) {
  if (!place.numbers.empty()) return place.numbers.size();
  const auto shape = place.is_buffer ? std::nullopt : program.ShapeOf(place.type);
  return shape ? shape->count : 1;
}

/// @brief Returns a pointer to the number `component` positions after the location.
std::expected<NumberPointer, std::string> PointToNumber(const MemoryPlace& place, uint32_t component, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  std::vector<uint32_t> operands = {place.pointer};
  operands.insert(operands.end(), place.indices.begin(), place.indices.end());
  uint32_t scalar = place.type;
  if (!place.is_buffer) {
    const auto shape = program.ShapeOf(place.type);
    if (!shape) return std::unexpected(std::format("'{}' isn't a number or a vector", place.name));
    if (component >= WidthOf(place, program)) return std::unexpected(std::format("'{}' has {} components and no '{}'", place.name, WidthOf(place, program), "xyzw"[component]));
    scalar = shape->scalar;
    if (shape->count > 1) operands.push_back(AddIndex(program, place.numbers.empty() ? component : place.numbers[component]));
  } else if (place.word != 0) {
    const uint32_t number = program.AddType(SpvOpTypeInt, {32, 0});
    operands.push_back(component == 0 ? place.word : program.Insert(ctx.before, SpvOpIAdd, number, {place.word, AddIndex(program, component)}, ctx.owner));
  } else {
    // The numbers follow each other in memory, but can be in different members or
    // array elements, so each one is resolved by its own offset.
    const auto first = FindNumberAt(program, place.type, place.offset);
    if (!first) return std::unexpected(std::format("'{}': {}", place.name, first.error()));
    const auto path = component == 0 ? first : FindNumberAt(program, place.type, place.offset + (static_cast<uint64_t>(component) * BitsOf(program.ScalarType(first->scalar)) / 8));
    if (!path) return std::unexpected(std::format("'{}': {}", place.name, path.error()));
    for (const uint32_t index : path->indices) operands.push_back(AddIndex(program, index));
    scalar = path->scalar;
  }
  if (operands.size() == 1) return NumberPointer{.id = place.pointer, .scalar = scalar};
  return NumberPointer{.id = InsertAccess(place.non_uniform, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {place.storage, scalar}), std::move(operands), ctx), .scalar = scalar};
}

/// @brief Rejects a forbidden read or write of memory. A cbuffer is read-only without
/// a decoration: in the Uniform storage class only a BufferBlock can be written.
std::expected<void, std::string> CheckAccess(const MemoryPlace& place, bool reads, bool writes, const ShaderProgram& program) {
  if (writes && place.storage == SpvStorageClassUniform && place.block != 0 && !program.FindDecoration(place.block, SpvDecorationBufferBlock)) return std::unexpected(std::format("'{}' is in a cbuffer, which can't be written", place.name));
  // In a buffer the offset decides which member is accessed. With indices or a word
  // index it is the runtime array, the only member.
  uint32_t member = place.member;
  if (place.is_buffer && place.indices.empty() && place.word == 0) {
    if (const auto path = FindNumberAt(program, place.type, place.offset)) member = path->indices[0];
  } else if (place.is_buffer) {
    member = 0;
  }
  return CheckAccess(place.name, place.variable, place.block, member, reads, writes, program);
}

/// @brief Returns the memory operands that make a load or store visible to other
/// invocations with the Vulkan memory model. Read-only memory needs none.
std::vector<uint32_t> MemoryOperandsOf(const MemoryPlace& place, bool reads, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const bool constant = place.block != 0 && ((place.storage == SpvStorageClassUniform && !program.FindDecoration(place.block, SpvDecorationBufferBlock)) || !CheckAccess(place, false, true, program));
  if (constant || !HasVulkanMemoryModel(program)) return {};
  auto scope = place.variable != 0 ? FindCoherentScope(place.variable, ctx) : std::nullopt;
  // Workgroup memory is always shared, whatever the shader's own accesses state.
  if (place.storage == SpvStorageClassWorkgroup) scope = SpvScopeWorkgroup;
  if (!scope) return {SpvMemoryAccessNonPrivatePointerMask};
  return {static_cast<uint32_t>(SpvMemoryAccessNonPrivatePointerMask) | (reads ? SpvMemoryAccessMakePointerVisibleMask : SpvMemoryAccessMakePointerAvailableMask), AddIndex(ctx.program, *scope)};
}

/// @brief Returns the component indices that operand 0 names, or the first `count`
/// when it names none.
std::expected<std::vector<uint32_t>, std::string> PickComponents(const EmitOperand& operand, size_t count) {
  if (count > 4) return std::unexpected("a value has more than 4 components");
  std::vector<uint32_t> picked;
  for (const char component : operand.components.empty() ? std::string_view("xyzw").substr(0, count) : std::string_view(operand.components)) picked.push_back(static_cast<uint32_t>(std::string_view("xyzw").find(component)));
  return picked;
}

/// @brief Bitcasts a value to another scalar type of the same width.
EmittedValue Reinterpret(const EmittedValue& value, uint32_t scalar, const EmitContext& ctx) {
  if (value.scalar == scalar) return value;
  const auto width = static_cast<uint32_t>(value.components.size());
  const uint32_t id = ctx.program.Insert(ctx.before, SpvOpBitcast, ctx.program.AddVectorType(scalar, width), {ComposeValue(value, width, ctx)}, ctx.owner);
  return {.components = ctx.program.ComponentsOf(id), .scalar = scalar};
}

std::expected<EmittedValue, std::string> EmitLoad(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const auto place = FindPlace(value, value.operands.size() - 1, ctx);
  if (!place) return fail(place.error());
  if (place->storage == SpvStorageClassImage) return fail(std::format("'{}' is a texel, ImageRead reads one", place->name));
  if (auto valid = CheckAccess(*place, true, false, program); !valid) return fail(valid.error());
  const auto components = PickComponents(value.operands[0], WidthOf(*place, program));
  if (!components) return fail(components.error());
  // Consecutive numbers of a buffer do not have to form a vector in its type, so
  // each component gets its own load.
  EmittedValue loaded;
  for (const uint32_t component : *components) {
    const auto number = PointToNumber(*place, component, ctx);
    if (!number) return fail(number.error());
    if (loaded.scalar != 0 && loaded.scalar != number->scalar) return fail(std::format("the numbers of '{}' there have different types", place->name));
    loaded.scalar = number->scalar;
    std::vector<uint32_t> operands = {number->id};
    operands.append_range(MemoryOperandsOf(*place, true, ctx));
    loaded.components.push_back({InsertAccess(place->non_uniform, SpvOpLoad, number->scalar, std::move(operands), ctx)});
  }
  return place->scalar != 0 ? Reinterpret(loaded, place->scalar, ctx) : loaded;
}

std::expected<EmittedValue, std::string> EmitStore(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const auto place = FindPlace(value, value.operands.size() - 2, ctx);
  if (!place) return fail(place.error());
  if (place->storage == SpvStorageClassImage) return fail(std::format("'{}' is a texel, ImageWrite writes one", place->name));
  if (auto valid = CheckAccess(*place, false, true, program); !valid) return fail(valid.error());
  // An untyped constant takes the type of the memory, so the location is resolved
  // before the value is emitted.
  const std::string& picked = value.operands[0].components;
  const auto number = PointToNumber(*place, picked.empty() ? 0 : static_cast<uint32_t>(std::string_view("xyzw").find(picked[0])), ctx);
  if (!number) return fail(number.error());
  const uint32_t scalar = place->scalar != 0 ? place->scalar : number->scalar;
  const auto stored = EmitAs(value.operands.back(), scalar, ctx);
  if (!stored) return stored;
  if (stored->scalar != scalar) return fail(std::format("the value has another type than '{}'", place->name));
  const auto components = PickComponents(value.operands[0], place->is_buffer ? stored->components.size() : WidthOf(*place, program));
  if (!components) return fail(components.error());
  if (stored->components.size() != 1 && stored->components.size() != components->size()) return fail(std::format("the value has {} components, not {}", stored->components.size(), components->size()));
  for (size_t i = 0; i < components->size(); ++i) {
    if (std::ranges::count(*components, (*components)[i]) != 1) return fail(std::format("'{}' has the component '{}' twice", place->name, "xyzw"[(*components)[i]]));
  }
  if (std::ranges::any_of(place->numbers, [&](uint32_t each) { return std::ranges::count(place->numbers, each) != 1; })) return fail(std::format("'{}' has the same number twice", place->name));
  const EmittedValue numbers = Reinterpret(*stored, number->scalar, ctx);
  for (size_t i = 0; i < components->size(); ++i) {
    const auto to = i == 0 ? number : PointToNumber(*place, (*components)[i], ctx);
    if (!to) return fail(to.error());
    if (to->scalar != number->scalar) return fail(std::format("the numbers of '{}' there have different types", place->name));
    const EmittedValue part{.components = {numbers.components[numbers.components.size() == 1 ? 0 : i]}, .scalar = numbers.scalar, .constant = numbers.constant};
    std::vector<uint32_t> operands = {to->id, ComposeValue(part, 1, ctx)};
    operands.append_range(MemoryOperandsOf(*place, false, ctx));
    program.Insert(ctx.before, SpvOpStore, 0, std::move(operands), ctx.owner);
  }
  return EmittedValue{};
}

std::expected<EmittedValue, std::string> EmitArrayLength(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const auto place = FindMemory(value.operands[0], true, ctx);
  if (!place) return fail(place.error());
  const Instruction& block = *FindDeclaration(program, place->block);
  const Instruction* last = block.operands.empty() ? nullptr : FindDeclaration(program, block.operands.back());
  if (last == nullptr || last->opcode != SpvOpTypeRuntimeArray) return fail(std::format("'{}' has no array without a length", place->name));
  const uint32_t number = program.AddType(SpvOpTypeInt, {32, 0});
  return EmittedValue{.components = {{program.Insert(ctx.before, SpvOpArrayLength, number, {place->pointer, static_cast<uint32_t>(block.operands.size() - 1)}, ctx.owner)}}, .scalar = number};
}

// ── Atomics and barriers ────────────────────────────────────────────────────

/// @brief Returns a pointer to the texel that the leading operands name: the image,
/// the coordinate and, for an image with samples, the sample.
std::expected<NumberPointer, std::string> PointToTexel(const EmitOperand& value, size_t places, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const auto image = FindDescriptor(value.operands[0], 0, false, ctx);
  if (!image) return std::unexpected(image.error());
  const auto type = FindImageType(*image, program);
  if (!type) return std::unexpected(type.error());
  if (!type->storage) return std::unexpected(std::format("'{}' isn't a UAV", image->name));
  // OpImageTexelPointer takes the pointer to the image, not the loaded image.
  if (image->pointer == 0) return std::unexpected(std::format("'{}' is passed to a function, so it isn't known where it comes from", image->name));
  if (auto valid = CheckAccess(image->name, image->variable, 0, 0, true, true, program); !valid) return std::unexpected(valid.error());
  // Vulkan's list also has R64i and R64ui, but atomics of recipes are 32-bit only.
  if (!std::ranges::contains(std::array{SpvImageFormatR32i, SpvImageFormatR32ui, SpvImageFormatR32f}, type->format)) return std::unexpected(std::format("atomics only work with the formats R32i, R32ui and R32f, which '{}' doesn't have", image->name));
  if (places != 2) return std::unexpected(std::format("'{}' is a texture, {}", image->name, places < 2 ? "so it needs a coordinate" : "which takes one coordinate"));
  const auto at = EmitNumbers(value, 1, false, type->Coordinates(), false, ctx);
  if (!at) return std::unexpected(at.error());
  if (value.operands.back().image_operand.has_value() != type->multisampled) return std::unexpected(std::format("'{}' has {}", image->name, type->multisampled ? "samples, so it needs the image_operand Sample" : "no samples"));
  // Without samples the operand has to be a constant 0.
  const auto index = type->multisampled ? EmitNumbers(value, value.operands.size() - 1, false, 1, false, ctx) : AddIndex(program, 0);
  if (!index) return std::unexpected(index.error());
  return NumberPointer{.id = InsertAccess(image->non_uniform, SpvOpImageTexelPointer, program.AddType(SpvOpTypePointer, {SpvStorageClassImage, type->scalar}), {image->pointer, *at, *index}, ctx), .scalar = type->scalar};
}

/// @brief Whether operand 0 is an image, and not a captured pointer to a texel.
bool IsImage(const EmitOperand& operand, const EmitContext& ctx) {
  if (!operand.handle.empty()) {
    const auto resource = FindAdded(operand.handle, ctx);
    return resource && ((*resource)->binding_class == BindingClass::Texture || (*resource)->binding_class == BindingClass::TextureUav);
  }
  const auto captured = operand.capture.empty() ? std::unexpected(std::string{}) : ctx.resolve_pointer(operand.capture);
  const Instruction* type = captured ? FindDeclaration(ctx.program, ctx.program.TypeOf(captured->id)) : nullptr;
  if (type != nullptr && type->opcode == SpvOpTypePointer) type = FindDeclaration(ctx.program, type->operands[1]);
  return type != nullptr && (type->opcode == SpvOpTypeImage || type->opcode == SpvOpTypeSampledImage);
}

/// @brief Emits an atomic on a texel, a buffer or what a captured pointer points
/// to. The result is the value in memory before the operation.
std::expected<EmittedValue, std::string> EmitAtomic(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const uint32_t opcode = FindInstructionInfo(value.opcode)->opcode;
  const size_t values = opcode == SpvOpAtomicCompareExchange ? 2 : 1;
  const size_t places = CountPlainOperands(value) - values;
  uint32_t storage = SpvStorageClassImage;
  uint32_t scalar = 0;  // The type the recipe sees. An added buffer stores uints.
  NumberPointer pointer;
  if (IsImage(value.operands[0], ctx)) {
    const auto texel = PointToTexel(value, places, ctx);
    if (!texel) return fail(texel.error());
    pointer = *texel;
  } else {
    if (values + places != value.operands.size()) return fail("only a texture has samples");
    const auto place = FindPlace(value, places - 1, ctx);
    if (!place) return fail(place.error());
    if (auto valid = CheckAccess(*place, true, true, program); !valid) return fail(valid.error());
    const auto components = PickComponents(value.operands[0], 1);
    if (components->size() != 1) return fail("it works with one number");
    if (value.operands[0].components.empty() && WidthOf(*place, program) != 1) return fail(std::format("'{}' is a vector, components picks one of its numbers", place->name));
    const auto number = PointToNumber(*place, components->front(), ctx);
    if (!number) return fail(number.error());
    pointer = *number;
    storage = place->storage;
    scalar = place->scalar;
  }
  if (scalar == 0) scalar = pointer.scalar;
  const ComponentType type = program.ScalarType(scalar);
  const ComponentType stored = program.ScalarType(pointer.scalar);
  if (stored != ComponentType::U32 && stored != ComponentType::I32 && stored != ComponentType::F32) return fail("atomics only work with numbers of 32 bits");
  const bool exchanges = opcode == SpvOpAtomicExchange || opcode == SpvOpAtomicCompareExchange;
  if (type == ComponentType::F32 && !exchanges) return fail("it doesn't work with floats");
  if (stored == ComponentType::F32 && opcode != SpvOpAtomicExchange) return fail("floats can only be exchanged");

  // Like D3D's atomics, these do not order other memory accesses: that takes a
  // barrier. With the Vulkan memory model the Device scope needs another capability
  // (VulkanMemoryModelDeviceScope), QueueFamily does not.
  const uint32_t shared = HasVulkanMemoryModel(program) ? SpvScopeQueueFamily : SpvScopeDevice;
  std::vector<uint32_t> operands = {pointer.id, AddIndex(program, storage == SpvStorageClassWorkgroup ? static_cast<uint32_t>(SpvScopeWorkgroup) : shared), AddIndex(program, SpvMemorySemanticsMaskNone)};
  // OpAtomicCompareExchange has separate semantics for a failed comparison.
  if (opcode == SpvOpAtomicCompareExchange) operands.push_back(operands.back());
  for (size_t i = places; i < places + values; ++i) {
    const auto number = EmitAs(value.operands[i], scalar, ctx);
    if (!number) return number;
    if (number->scalar != scalar) return fail(std::format("operand {} has another type than the memory", i));
    if (number->components.size() != 1) return fail(std::format("operand {} has {} components, not one", i, number->components.size()));
    operands.push_back(ComposeValue(Reinterpret(*number, pointer.scalar, ctx), 1, ctx));
  }
  const uint32_t id = program.Insert(ctx.before, opcode, pointer.scalar, std::move(operands), ctx.owner);
  return Reinterpret({.components = {{id}}, .scalar = pointer.scalar}, scalar, ctx);
}

/// @brief Emits a barrier. The operands are SPIR-V's numbers for scopes and
/// semantics, as compilers write them for the GLSL450 memory model. They are
/// adapted when the module declares the Vulkan memory model.
std::expected<EmittedValue, std::string> EmitBarrier(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  std::vector<uint32_t> numbers;
  for (size_t i = 0; i < value.operands.size(); ++i) {
    const auto index = EmitIndex(value, i, ctx);
    if (!index) return fail(index.error());
    if (!index->number) return fail(std::format("operand {} isn't a constant", i));
    numbers.push_back(static_cast<uint32_t>(*index->number));
  }
  const bool waits = value.opcode == "ControlBarrier";
  uint32_t& scope = numbers[numbers.size() - 2];
  uint32_t& semantics = numbers.back();
  if ((waits || scope == SpvScopeWorkgroup) && !HasWorkgroups(program)) return fail("only a compute shader has groups");
  if (waits && numbers[0] != SpvScopeWorkgroup) return fail(std::format("operand 0 is {}, threads can only wait for their group (2)", numbers[0]));
  if (scope != SpvScopeDevice && scope != SpvScopeWorkgroup && scope != SpvScopeQueueFamily) return fail(std::format("operand {} is {}, not the scope 1 (device) or 2 (group)", numbers.size() - 2, scope));
  // Vulkan requires exactly one memory order and at least one kind of memory. Only a
  // control barrier can do without both, and then it orders no memory.
  constexpr uint32_t kOrders = SpvMemorySemanticsAcquireMask | SpvMemorySemanticsReleaseMask | SpvMemorySemanticsAcquireReleaseMask;
  constexpr uint32_t kMemory = SpvMemorySemanticsUniformMemoryMask | SpvMemorySemanticsWorkgroupMemoryMask | SpvMemorySemanticsImageMemoryMask;
  const bool nothing = waits && semantics == 0;
  if (!nothing && ((semantics & ~(kOrders | kMemory)) != 0 || !std::has_single_bit(semantics & kOrders) || (semantics & kMemory) == 0)) {
    return fail(std::format("operand {} is {}, not an order (2, 4 or 8) and the memory it is for (64: buffers, 256: shared memory, 2048: textures)", numbers.size() - 1, semantics));
  }
  if (HasVulkanMemoryModel(program)) {
    // Device would need the capability VulkanMemoryModelDeviceScope. In this
    // model a release makes writes available, and an acquire makes them visible, only
    // with the flag for it.
    if (scope == SpvScopeDevice) scope = SpvScopeQueueFamily;
    if ((semantics & (SpvMemorySemanticsReleaseMask | SpvMemorySemanticsAcquireReleaseMask)) != 0) semantics |= SpvMemorySemanticsMakeAvailableMask;
    if ((semantics & (SpvMemorySemanticsAcquireMask | SpvMemorySemanticsAcquireReleaseMask)) != 0) semantics |= SpvMemorySemanticsMakeVisibleMask;
  } else if (scope == SpvScopeQueueFamily) {
    return fail("the scope 5 (queue family) needs the Vulkan memory model, 1 is the device");
  }
  std::vector<uint32_t> operands;
  for (const uint32_t number : numbers) operands.push_back(AddIndex(program, number));
  program.Insert(ctx.before, FindInstructionInfo(value.opcode)->opcode, 0, std::move(operands), ctx.owner);
  return EmittedValue{};
}

/// @brief An input or output, or a part of one, that operand 0 names.
struct InterfacePlace {
  uint32_t pointer = 0;
  std::vector<uint32_t> path;  ///< Indices from the pointer to the number or vector.
  uint32_t variable = 0;       ///< 0 when it is unknown, e.g. for a pointer that is a function parameter.
  uint32_t storage = SpvStorageClassOutput;
  Shape shape;
  std::vector<uint32_t> components;  ///< Those that are read or written, in the order of the recipe.
};

/// @brief Resolves operand 0 to an added output or a captured pointer to one.
std::expected<InterfacePlace, std::string> FindOutput(const EmitOperand& output, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const std::string& name = output.handle.empty() ? output.capture : output.handle;
  if (name.empty()) return std::unexpected("operand 0 isn't an output");
  InterfacePlace place;
  uint32_t type = 0;
  if (!output.handle.empty()) {
    const auto resource = FindAdded(name, ctx);
    if (!resource) return std::unexpected(resource.error());
    if ((*resource)->binding_class != BindingClass::Output) return std::unexpected(std::format("'{}' isn't an output", name));
    place = {.pointer = (*resource)->variable, .path = (*resource)->path, .variable = (*resource)->variable};
    type = (*resource)->type;
  } else {
    const auto pointer = ctx.resolve_pointer(name);
    if (!pointer) return std::unexpected(pointer.error());
    const uint32_t declared = program.FindDefinition(program.TypeOf(pointer->id));
    const Instruction* pointer_type = declared != kNone ? &program.Instructions()[declared] : nullptr;
    if (pointer_type == nullptr || pointer_type->opcode != SpvOpTypePointer || pointer_type->operands[0] != SpvStorageClassOutput) return std::unexpected(std::format("'{}' isn't a pointer to an output", name));
    place.pointer = pointer->id;
    if (const auto part = program.FindVariable(*pointer)) place.variable = part->variable;
    type = pointer_type->operands[1];
  }
  const auto shape = program.ShapeOf(type);
  if (!shape) return std::unexpected(std::format("'{}' isn't a number or a vector", name));
  place.shape = *shape;
  for (const char component : output.components.empty() ? std::string_view("xyzw").substr(0, shape->count) : std::string_view(output.components)) {
    const auto index = static_cast<uint32_t>(std::string_view("xyzw").find(component));
    if (index >= shape->count) return std::unexpected(std::format("'{}' has {} components and no '{}'", name, shape->count, component));
    if (std::ranges::contains(place.components, index)) return std::unexpected(std::format("'{}' has the component '{}' twice", name, component));
    place.components.push_back(index);
  }
  return place;
}

/// @brief Returns a pointer to the place, or to one component of it.
uint32_t PointTo(const InterfacePlace& place, std::optional<uint32_t> component, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  std::vector<uint32_t> path = place.path;
  if (component) path.push_back(*component);
  if (path.empty()) return place.pointer;
  const uint32_t number = program.AddType(SpvOpTypeInt, {32, 0});
  std::vector<uint32_t> operands = {place.pointer};
  for (const uint32_t index : path) operands.push_back(program.AddConstant(number, index));
  const uint32_t type = component ? place.shape.scalar : program.AddVectorType(place.shape.scalar, place.shape.count);
  return program.Insert(ctx.before, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {place.storage, type}), std::move(operands), ctx.owner);
}

/// @brief Resolves operand 0 to an added input, or to the one that a captured value
/// is read from or a captured pointer points to. The interpolation functions take a
/// pointer to the input, so a value is traced back to its variable.
std::expected<InterfacePlace, std::string> FindInput(const EmitOperand& input, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const std::string& name = input.handle.empty() ? input.capture : input.handle;
  if (name.empty()) return std::unexpected("operand 0 isn't an input");
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}' {}", name, reason)); };
  const auto is_pointer = [&](const Component& value) {
    const auto part = program.FindVariable(program.Trace(value));
    return part && !part->loaded;
  };
  std::vector<Component> components;
  if (!input.handle.empty()) {
    const auto resource = FindAdded(name, ctx);
    if (!resource) return std::unexpected(resource.error());
    if ((*resource)->binding_class != BindingClass::Input) return fail("isn't an input");
    components.push_back({(*resource)->variable});
  } else if (const auto pointer = ctx.resolve_pointer(name); pointer && is_pointer(*pointer)) {
    components.push_back(*pointer);
  } else {
    auto value = ctx.resolve(name);
    if (!value) return std::unexpected(value.error());
    components = std::move(value->components);
  }
  InterfacePlace place{.storage = SpvStorageClassInput};
  uint32_t type = 0;
  for (const Component& component : components) {
    const Component traced = program.Trace(component);
    const auto part = program.FindVariable(traced);
    const auto found = FindInterface(program, traced);
    if (!part || !found || found->output) return fail("isn't read from an input");
    if (!found->built_in.empty()) return fail("is a built-in, only an input with a location can be interpolated at another place");
    if (!part->exact) return fail("is read with an index that isn't constant");
    const uint32_t whole = FindDeclaration(program, program.Instructions()[program.FindDefinition(part->variable)].type)->operands[1];
    std::vector<uint32_t> path = part->path;
    path.insert(path.end(), part->inside.begin(), part->inside.end());
    // Interpolate the whole vector once and select the components from the result.
    const auto shape = program.ShapeOf(program.TypeAt(whole, path));
    const bool in_vector = !path.empty() && program.ShapeOf(program.TypeAt(whole, std::span(path).first(path.size() - 1)));
    for (uint32_t i = 0; i < (shape ? shape->count : 1); ++i) place.components.push_back(in_vector ? path.back() : i);
    if (in_vector) path.pop_back();
    if (place.pointer != 0 && (place.pointer != part->variable || place.path != path)) return fail("is read from several inputs");
    place.pointer = place.variable = part->variable;
    place.path = std::move(path);
    type = program.TypeAt(whole, place.path);
  }
  const auto shape = program.ShapeOf(type);
  if (!shape || program.ScalarType(shape->scalar) != ComponentType::F32) return fail("isn't a 32 bit float or a vector of them");
  place.shape = *shape;
  if (input.components.empty()) return place;
  std::vector<uint32_t> picked;
  for (const char component : input.components) {
    const size_t index = std::string_view("xyzw").find(component);
    if (index >= place.components.size()) return fail(std::format("has {} components and no '{}'", place.components.size(), component));
    picked.push_back(place.components[index]);
  }
  place.components = std::move(picked);
  return place;
}

std::expected<EmittedValue, std::string> EmitInterpolate(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  if (!program.IsPixelShader()) return fail("only a pixel shader has interpolated inputs");
  const auto input = FindInput(value.operands[0], ctx);
  if (!input) return fail(input.error());
  const uint32_t opcode = FindInstructionInfo(value.opcode)->opcode;
  std::vector<uint32_t> operands;
  if (value.operands.size() == 2) {
    const bool is_offset = opcode == (kGlsl | GLSLstd450InterpolateAtOffset);
    const auto at = EmitNumbers(value, 1, is_offset, is_offset ? 2 : 1, false, ctx);
    if (!at) return std::unexpected(at.error());
    operands.push_back(*at);
  }
  operands.insert(operands.begin(), PointTo(*input, std::nullopt, ctx));
  program.AddCapability(SpvCapabilityInterpolationFunction);
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddVectorType(input->shape.scalar, input->shape.count), std::move(operands), ctx.owner);
  EmittedValue interpolated{.scalar = input->shape.scalar};
  for (const uint32_t component : input->components) interpolated.components.push_back(program.ComponentOf(id, component));
  return interpolated;
}

/// @brief Removes the execution modes that let the depth test assume how the written
/// FragDepth compares with the interpolated depth. A depth from a rule can break
/// that promise, and removing it only costs the early test.
std::expected<void, std::string> PrepareDepth(ShaderProgram& program) {
  constexpr std::array kPromises = {SpvExecutionModeDepthGreater, SpvExecutionModeDepthLess, SpvExecutionModeDepthUnchanged, SpvExecutionModeEarlyAndLateFragmentTestsAMD};  // With DepthReplacing the last one is only valid together with one of the others.
  for (uint32_t i = 0; i < program.FirstFunction(); ++i) {
    const Instruction& instruction = program.Instructions()[i];
    if (instruction.opcode != SpvOpExecutionMode) continue;
    if (instruction.operands[1] == SpvExecutionModeEarlyFragmentTests) return std::unexpected("the depth test comes before the shader (EarlyFragmentTests), so 'FragDepth' would do nothing");
    if (std::ranges::contains(kPromises, instruction.operands[1])) program.Remove(i);
  }
  return {};
}

/// @brief Loads what has been written to an output. Whether every component is
/// written on every path is only known when the recipe has run, so the read is
/// recorded for CheckOutputs() in Recipe.cpp.
std::expected<EmittedValue, std::string> EmitLoadOutput(const EmitOperand& value, const EmitContext& ctx) {
  const auto output = FindOutput(value.operands[0], ctx);
  if (!output) return std::unexpected(std::format("can't emit '{}': {}", value.opcode, output.error()));
  ShaderProgram& program = ctx.program;
  const uint32_t id = program.Insert(ctx.before, SpvOpLoad, program.AddVectorType(output->shape.scalar, output->shape.count), {PointTo(*output, std::nullopt, ctx)}, ctx.owner);
  EmittedValue loaded{.scalar = output->shape.scalar};
  for (const uint32_t component : output->components) loaded.components.push_back(program.ComponentOf(id, component));
  ctx.execution.output_reads.push_back({value.operands[0].handle.empty() ? value.operands[0].capture : value.operands[0].handle, loaded.components});
  return loaded;
}

std::expected<EmittedValue, std::string> EmitStoreOutput(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const auto output = FindOutput(value.operands[0], ctx);
  if (!output) return fail(output.error());
  const auto stored = EmitAs(value.operands[1], output->shape.scalar, ctx);
  if (!stored) return stored;
  if (stored->scalar != output->shape.scalar) return fail("the value has another type than the output");
  const size_t width = output->components.size();
  if (stored->components.size() != width && stored->components.size() != 1) return fail(std::format("the value has {} components, not {}", stored->components.size(), width));
  if (output->variable != 0 && program.FindDecoration(output->variable, SpvDecorationBuiltIn) == SpvBuiltInFragDepth) {
    if (auto prepared = PrepareDepth(program); !prepared) return fail(prepared.error());
  }
  const auto store = [&](std::optional<uint32_t> component, const EmittedValue& part, uint32_t count) {
    const uint32_t pointer = PointTo(*output, component, ctx);
    program.Insert(ctx.before, SpvOpStore, 0, {pointer, ComposeValue(part, count, ctx)}, ctx.owner);
  };
  if (std::ranges::is_sorted(output->components) && width == output->shape.count) {
    store(std::nullopt, *stored, output->shape.count);
    return EmittedValue{};
  }
  // Store the components one by one, so that the others keep their value.
  for (size_t i = 0; i < width; ++i) store(output->components[i], {.components = {stored->components[stored->components.size() == 1 ? 0 : i]}, .scalar = stored->scalar, .constant = stored->constant}, 1);
  return EmittedValue{};
}

std::expected<EmittedValue, std::string> EmitKill(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  if (!ctx.program.IsPixelShader()) return fail("only a pixel shader can discard its pixel");
  const auto condition = EmitAs(value.operands[0], ctx.program.AddType(SpvOpTypeBool, {}), ctx);
  if (!condition) return condition;
  if (ctx.program.ScalarType(condition->scalar) != ComponentType::I1) return fail("operand 0 has the wrong type");
  if (condition->components.size() != 1) return fail(std::format("operand 0 has {} components, not one", condition->components.size()));
  ctx.program.InsertKill(ctx.before, ComposeValue(*condition, 1, ctx), ctx.owner);
  return EmittedValue{};
}

/// @brief Joins the components of all operands. This inserts no instruction:
/// ComposeValue() builds the vector where it is used.
std::expected<EmittedValue, std::string> EmitConstruct(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  std::vector<std::optional<EmittedValue>> parts(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (IsUntyped(value.operands[i])) continue;
    auto part = Emit(value.operands[i], ctx);
    if (!part) return part;
    if (scalar == 0) scalar = part->scalar;
    if (part->scalar != scalar) return fail("its operands have different types");
    parts[i] = std::move(*part);
  }
  if (scalar == 0) return fail("all of its operands are constants, give one a component_type");
  EmittedValue vector{.scalar = scalar, .constant = true};
  for (size_t i = 0; i < parts.size(); ++i) {
    if (!parts[i]) {
      auto part = EmitAs(value.operands[i], scalar, ctx);
      if (!part) return fail(part.error());
      parts[i] = std::move(*part);
    }
    vector.constant &= parts[i]->constant;
    vector.components.insert(vector.components.end(), parts[i]->components.begin(), parts[i]->components.end());
  }
  if (vector.components.size() > 4) return fail("a value has more than 4 components");
  return vector;
}

/// @brief Substitutes the untyped constants that a call passes into the body of a
/// function, because each use there gives them its own type. The `components` and
/// the `image_operand` that the body gives to the parameter are kept.
std::expected<void, std::string> PassConstants(EmitOperand& value, const std::map<std::string, const EmitOperand*>& constants) {
  for (EmitOperand& operand : value.operands) {
    if (auto passed = PassConstants(operand, constants); !passed) return passed;
  }
  const auto constant = value.capture.empty() ? constants.end() : constants.find(value.capture);
  if (constant == constants.end()) return {};
  EmitOperand passed = *constant->second;
  passed.image_operand = value.image_operand;
  if (!value.components.empty()) {
    const auto* listed = std::get_if<std::vector<Number>>(&*passed.constant);
    const auto* name = std::get_if<std::string>(&*passed.constant);
    const auto numbers = Pick(listed != nullptr ? *listed : std::vector<Number>{name != nullptr ? Number(*name) : Number(std::get<double>(*passed.constant))}, value.components);
    if (!numbers) return std::unexpected(numbers.error());
    passed.constant = *numbers;
  }
  value = std::move(passed);
  return {};
}

/// @brief Expands a declared function at the call site. It does not become an
/// OpFunction, so its parameters have no declared types.
std::expected<EmittedValue, std::string> EmitFunction(const EmitOperand& value, const EmitContext& ctx) {
  const auto found = ctx.execution.functions.find(value.function_name);
  if (found == ctx.execution.functions.end()) return std::unexpected(std::format("the function '{}' wasn't declared, its step didn't run", value.function_name));
  const DeclareFunctionStep& function = *found->second;
  std::map<std::string, const EmitOperand*> constants;
  std::map<std::string, EmittedValue> values;
  for (size_t i = 0; i < value.operands.size(); ++i) {
    if (IsUntyped(value.operands[i])) {
      constants.emplace(function.params[i], &value.operands[i]);
      continue;
    }
    auto argument = Emit(value.operands[i], ctx);
    if (!argument) return argument;
    values.emplace(function.params[i], std::move(*argument));
  }
  EmitContext body = ctx;
  // ValidateFunction() has checked that every name is a parameter or an earlier emit.
  body.resolve = [&](const std::string& name) -> std::expected<EmittedValue, std::string> { return values.at(name); };
  body.resolve_pointer = [](const std::string& name) -> std::expected<Component, std::string> { return std::unexpected(std::format("'{}' is a value, not an output or a resource", name)); };
  const auto emit = [&](EmitOperand inner) -> std::expected<EmittedValue, std::string> {
    const auto passed = PassConstants(inner, constants);
    auto emitted = passed ? Emit(inner, body) : std::unexpected(passed.error());
    if (!emitted) return std::unexpected(std::format("in '{}': {}", function.name, emitted.error()));
    return emitted;
  };
  for (const EmitPattern& pattern : function.emits) {
    auto emitted = emit(pattern);
    if (!emitted) return emitted;
    if (!pattern.name.empty()) values.emplace(pattern.name, std::move(*emitted));
  }
  return IsEmpty(function.return_value) ? EmittedValue{} : emit(function.return_value);
}

/// @brief Emits the expansion of a D3D instruction. The operands are emitted first
/// and bound to `a` and `b`, so an operand that is used twice is calculated once.
std::expected<EmittedValue, std::string> EmitGroup(const EmitOperand& value, const Group& group, const EmitContext& ctx) {
  constexpr std::array kNames = {"a", "b"};
  std::map<std::string, EmittedValue> values;
  for (size_t i = 0; i < value.operands.size(); ++i) {
    EmitOperand operand = value.operands[i];
    if (IsUntyped(operand)) operand.component_type = group.type;
    auto emitted = Emit(operand, ctx);
    if (!emitted) return emitted;
    if (ctx.program.ScalarType(emitted->scalar) != group.type) return std::unexpected(std::format("can't emit '{}': operand {} has the wrong type", value.opcode, i));
    values.emplace(kNames[i], std::move(*emitted));
  }
  EmitContext body = ctx;
  body.resolve = [&](const std::string& name) -> std::expected<EmittedValue, std::string> { return values.at(name); };
  return Emit(group.make(), body);
}

/// @brief Emits an instruction that returns a structure of two scalars, as a value
/// with a component for each.
std::expected<EmittedValue, std::string> EmitPair(uint32_t opcode, std::vector<uint32_t> operands, uint32_t scalar, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const bool is_frexp = opcode == (kGlsl | GLSLstd450FrexpStruct);
  const uint32_t second = is_frexp ? program.AddType(SpvOpTypeInt, {32, 1}) : scalar;
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddType(SpvOpTypeStruct, {scalar, second}), std::move(operands), ctx.owner);
  EmittedValue pair{.components = {{id, {0}}, {id, {1}}}, .scalar = scalar};
  // The components of a value share one type, so the integer exponent is converted
  // to a float, which is also what HLSL's frexp returns.
  if (is_frexp) {
    const uint32_t exponent = program.Compose(ctx.before, std::span(pair.components).last(1), second, ctx.owner);
    pair.components[1] = {program.Insert(ctx.before, SpvOpConvertSToF, scalar, {exponent}, ctx.owner)};
  }
  return pair;
}

std::expected<EmittedValue, std::string> EmitOp(const EmitOperand& value, const EmitContext& ctx) {
  // NClamp returns the lower limit for NaN, so it becomes 0 as in D3D. With
  // FClamp the result for NaN depends on the implementation.
  if (value.opcode == "saturate") return EmitOp(MakeOp("GLSL.NClamp", {value.operands[0], MakeNumber(0.0), MakeNumber(1.0)}), ctx);
  if (value.opcode == "mad") return EmitOp(MakeOp("FAdd", {MakeOp("FMul", {value.operands[0], value.operands[1]}), value.operands[2]}), ctx);

  if (const Group* group = FindGroup(value.opcode)) return EmitGroup(value, *group, ctx);
  if (value.opcode == kConstruct) return EmitConstruct(value, ctx);
  if (FindImageInstruction(value.opcode) != nullptr) return EmitImage(value, ctx);
  if (const Effect* effect = FindEffect(value.opcode)) return effect->make(value, ctx);

  ShaderProgram& program = ctx.program;
  const Signature& signature = *FindSignature(value.opcode);
  const InstructionInfo& info = *FindInstructionInfo(value.opcode);
  const uint32_t opcode = info.opcode;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  const bool has_groups = program.MajorVersion() > 1 || program.MinorVersion() >= 3;
  if (info.IsOfGroup() && !has_groups) return fail(std::format("it needs SPIR-V 1.3, the module has {}.{}", program.MajorVersion(), program.MinorVersion()));

  // Operands with a type go first, as an untyped constant takes the type of the
  // others.
  std::vector<std::optional<EmittedValue>> operands(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < operands.size(); ++i) {
    if (IsUntyped(value.operands[i])) continue;
    auto operand = Emit(value.operands[i], ctx);
    if (!operand) return operand;
    const char kind = signature.operands[i];
    if (!HasOwnType(kind)) {
      if (scalar == 0) scalar = operand->scalar;
      if (operand->scalar != scalar) return fail("its operands have different types");
    }
    if (!IsOfKind(program.ScalarType(operand->scalar), kind)) return fail(std::format("operand {} has the wrong type", i));
    operands[i] = std::move(*operand);
  }
  if (scalar == 0 && !operands.empty()) return fail("all of its operands are constants, give one a component_type");
  const ComponentType type = operands.empty() ? ComponentType::Invalid : program.ScalarType(scalar);
  for (size_t i = 0; i < operands.size(); ++i) {
    if (operands[i]) continue;
    const char kind = signature.operands[i];
    if (kind == 'c') return fail("its condition is a constant");
    if (!HasOwnType(kind) && !IsOfKind(type, kind)) return fail(std::format("operand {} has the wrong type", i));
    auto operand = EmitAs(value.operands[i], HasOwnType(kind) ? program.AddType(SpvOpTypeInt, {32, kind == 'x' ? 0U : 1U}) : scalar, ctx);
    if (!operand) return fail(operand.error());
    operands[i] = std::move(*operand);
  }
  if (type == ComponentType::F64 && HasNoDoubles(opcode)) return fail("it doesn't work with 64 bit numbers");
  if (signature.bits != 0 && BitsOf(type) != signature.bits) return fail(std::format("it only works with {} bit numbers", signature.bits));

  // A scalar is repeated for every component, so any other width has to be the same.
  uint32_t width = 1;
  for (size_t i = 0; i < operands.size(); ++i) {
    const auto count = static_cast<uint32_t>(operands[i]->components.size());
    if (!IsScalar(signature.operands[i]))
      width = std::max(width, count);
    else if (count != 1)
      return fail(std::format("operand {} has {} components, not one", i, count));
  }
  if (width > 4) return fail("a value has more than 4 components");
  for (const auto& operand : operands) {
    const size_t count = operand->components.size();
    if (count != width && count != 1) return fail(std::format("its operands have {} and {} components", count, width));
  }
  if (signature.takes == kVector && width == 1) return fail("its operands have one component, not a vector's");
  if (signature.takes != 0 && signature.takes != kVector && signature.takes != width) return fail(std::format("its operands have {} components, not {}", width, signature.takes));
  if (signature.result == '2' && width != 1) return fail("it has two results, so its operands have one component");
  if (IsDerivative(opcode) && !program.IsPixelShader()) return fail("only a pixel shader has derivatives");
  if (opcode == SpvOpGroupNonUniformBroadcast || opcode == SpvOpGroupNonUniformQuadBroadcast || opcode == SpvOpGroupNonUniformQuadSwap) {
    // The specification requires a constant instruction for the direction of a swap,
    // and before SPIR-V 1.5 for the index of a broadcast. As in FindNumber(), queries
    // of the program do not see a constant of the recipe before Commit().
    const auto index = value.operands[1].constant ? ResolveConstantValues(*value.operands[1].constant, ctx.execution.variables)->at(0) : program.ConstantValue(operands[1]->components[0]);
    const bool is_swap = opcode == SpvOpGroupNonUniformQuadSwap;
    const bool needs_constant = !operands[1]->constant && (is_swap || (program.MajorVersion() == 1 && program.MinorVersion() < 5));
    if (!index && needs_constant) return fail(is_swap ? "operand 1 isn't a constant" : "operand 1 isn't a constant, which it has to be before SPIR-V 1.5");
    const double most = is_swap ? 2.0 : 3.0;
    if (index && opcode != SpvOpGroupNonUniformBroadcast && (*index < 0.0 || *index > most)) return fail(std::format("operand 1 is {}, not 0 to {}", *index, most));
    // Extracting a component of a constant vector does not give a constant
    // instruction, so the number is declared as a constant of its own.
    if (needs_constant) operands[1] = MakeConstant(program, {*index}, operands[1]->scalar);
  }

  uint32_t result = scalar;
  if (signature.result != '=' && signature.result != '2') {
    ComponentType wanted = ComponentType::I1;
    if (signature.result == 'U') wanted = ComponentType::U32;
    if (signature.result == 'F') wanted = ComponentType::F32;
    if (signature.result == 'D') wanted = ComponentType::F64;
    if (NeedsType(signature.result)) {
      wanted = *value.result_component_type;
      if (!IsOfKind(wanted, signature.result)) return fail("its type doesn't fit");
    }
    if (opcode == SpvOpBitcast && BitsOf(wanted) != BitsOf(type)) return fail("its type has another size");
    if ((opcode == SpvOpUConvert || opcode == SpvOpSConvert || opcode == SpvOpFConvert) && BitsOf(wanted) == BitsOf(type)) return fail("its type has the same size");
    const auto added = FindOrAddType(program, wanted);
    if (!added) return fail(added.error());
    result = *added;
    if (opcode == SpvOpBitcast && result == scalar) return operands[0].value();
  }
  // The 8- and 16-bit storage capabilities allow width conversions, but no other
  // arithmetic.
  if (opcode != SpvOpFConvert && opcode != SpvOpSConvert && opcode != SpvOpUConvert) program.AddCapabilityOf(scalar);

  std::vector<uint32_t> ids;
  if (info.IsOfGroup()) {
    program.AddCapability(CapabilityOfGroup(opcode));
    // The only scope that Vulkan allows for group operations.
    ids.push_back(program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), SpvScopeSubgroup));
    if (info.HasGroupOperation()) ids.push_back(static_cast<uint32_t>(*value.group_operation));
  }
  for (size_t i = 0; i < operands.size(); ++i) ids.push_back(ComposeValue(*operands[i], IsScalar(signature.operands[i]) ? 1 : width, ctx));
  if (signature.result == '2') return EmitPair(opcode, std::move(ids), scalar, ctx);
  if (opcode >= SpvOpDPdxFine && opcode <= SpvOpFwidthCoarse) program.AddCapability(SpvCapabilityDerivativeControl);
  if (opcode == SpvOpSDot || opcode == SpvOpUDot) {
    // Scalar operands need the format that tells how they are read as vectors.
    ids.push_back(SpvPackedVectorFormatPackedVectorFormat4x8Bit);
    program.AddCapability(SpvCapabilityDotProduct);
    program.AddCapability(SpvCapabilityDotProductInput4x8BitPacked);
    if (program.MajorVersion() == 1 && program.MinorVersion() < 6) program.AddExtension("SPV_KHR_integer_dot_product");
  }
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddVectorType(result, signature.gives != 0 ? signature.gives : width), std::move(ids), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = result};
}

/// @brief Emits a value before its `components` are selected.
std::expected<EmittedValue, std::string> EmitWhole(const EmitOperand& value, const EmitContext& ctx) {
  if (!value.opcode.empty()) return EmitOp(value, ctx);
  if (!value.function_name.empty()) return EmitFunction(value, ctx);
  if (!value.handle.empty() || value.cbuffer_field) return EmitResource(value, ctx);
  if (!value.capture.empty()) return ctx.resolve(value.capture);
  if (!value.component_type) return std::unexpected("a constant that isn't an operand needs a component_type");
  const auto numbers = ResolveConstantValues(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  const auto scalar = FindOrAddType(ctx.program, *value.component_type);
  if (!scalar) return std::unexpected(scalar.error());
  return MakeConstant(ctx.program, *numbers, *scalar);
}

/// @brief Emits a value with its operands, and selects its `components`.
std::expected<EmittedValue, std::string> Emit(const EmitOperand& value, const EmitContext& ctx) {
  auto emitted = EmitWhole(value, ctx);
  if (!emitted) return emitted;
  auto picked = Pick(emitted->components, value.components);
  if (!picked) return std::unexpected(std::move(picked.error()));
  emitted->components = std::move(*picked);
  return emitted;
}

}  // namespace

std::expected<EmitResult, std::string> EmitInstruction(const EmitPattern& pattern, const EmitContext& ctx) {
  const size_t first = ctx.program.Insertions().size();
  auto emitted = Emit(pattern, ctx);
  if (!emitted) return std::unexpected(std::move(emitted.error()));
  EmitResult result;
  if (!emitted->components.empty()) result.value = std::move(*emitted);
  // Types, constants, decorations and capabilities are inserted before other
  // instructions and are not part of the emit.
  for (const Insertion& insertion : ctx.program.Insertions().subspan(first)) {
    if (insertion.before == ctx.before) result.instructions.push_back(insertion.instruction);
  }
  return result;
}

bool EmitHasEffect(const EmitOperand& value, const dxp::ValidationContext& context) {
  const Effect* effect = FindEffect(value.opcode);
  return (effect != nullptr && !effect->only_reads) || context.output_writing_functions.contains(value.function_name) || std::ranges::any_of(value.operands, [&](const EmitOperand& operand) { return EmitHasEffect(operand, context); });
}

bool EmitHasValue(const EmitOperand& value, const dxp::ValidationContext& context) {
  if (!value.function_name.empty()) return !context.void_functions.contains(value.function_name);
  const Effect* effect = FindEffect(value.opcode);
  return effect == nullptr || effect->has_value;
}

bool EmitReadsWritable(const EmitOperand& value, const Captures& captures, const ExecutionContext& ctx) {
  if (value.opcode != "RawBufferLoad" && value.opcode != "Load") return false;
  const EmitOperand& buffer = value.operands[0];
  if (!buffer.handle.empty()) {
    const auto added = ctx.resources.find(buffer.handle);
    return added != ctx.resources.end() && added->second.writable;
  }
  const auto local = captures.find(buffer.capture);
  const auto earlier = ctx.captures.find(buffer.capture);
  if (local == captures.end() && earlier == ctx.captures.end()) return false;  // Not captured: emitting the value reports that.
  const auto part = ctx.program.FindVariable(ctx.program.Trace(local != captures.end() ? local->second[0] : earlier->second.components[0]));
  // Memory that is not a known read-only descriptor counts as writable.
  if (!part) return true;
  const auto info = DescribeResource(ctx.program, ctx.program.Instructions()[ctx.program.FindDefinition(part->variable)]);
  return !info || info->resource_class == dxp::sm6::ResourceClass::UAV;
}

uint32_t ComposeValue(const EmittedValue& value, uint32_t width, const EmitContext& ctx) {
  std::vector<Component> components = value.components;
  if (components.size() == 1) components.resize(width, components[0]);
  if (!value.constant || width == 1) return ctx.program.Compose(ctx.before, components, value.scalar, ctx.owner);
  // Some operands have to be constant instructions (e.g. ConstOffset), so constants
  // form a constant composite instead of an OpCompositeConstruct.
  std::vector<uint32_t> ids;
  for (const Component& component : components) ids.push_back(component.id);
  return ctx.program.AddConstantVector(ctx.program.AddVectorType(value.scalar, width), std::move(ids));
}

namespace {

/// @brief Checks what does not depend on the image: which image operands the
/// instruction accepts, that they come last, and how many there are of each kind.
std::expected<void, std::string> ValidateImageOperands(const EmitOperand& value) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("'{}' {}", value.opcode, reason)); };
  const ImageInstruction* instruction = FindImageInstruction(value.opcode);
  const uint32_t allowed = instruction != nullptr ? instruction->allowed : value.opcode.starts_with("Atomic") ? SpvImageOperandsSampleMask
                                                                                                              : SpvImageOperandsMaskNone;
  const size_t plain = CountPlainOperands(value);
  std::map<ImageOperand, size_t> counts;
  if (instruction != nullptr && instruction->level && plain > instruction->operands) ++counts[ImageOperand::Lod];
  for (size_t i = 0; i < value.operands.size(); ++i) {
    const auto& kind = value.operands[i].image_operand;
    if (kind && (MaskOf(*kind) & allowed) == 0) return fail(std::format("can't have the image_operand of operand {}", i));
    if (kind.has_value() != (i >= plain)) return fail("has its operands with an image_operand at the end");
    if (kind) ++counts[*kind];
  }
  for (const auto& [kind, count] : counts) {
    if (kind == ImageOperand::Grad ? count != 2 : count != 1) return fail(kind == ImageOperand::Grad ? "needs two operands Grad, the changes from pixel to pixel in x and in y" : "has the same image_operand twice");
  }
  if (counts.contains(ImageOperand::ConstOffset) && counts.contains(ImageOperand::Offset)) return fail("has two offsets");
  // An explicit sample takes its level from either Lod or Grad, and MinLod is only
  // valid with Grad.
  if ((allowed & SpvImageOperandsGradMask) == 0) return {};
  if (counts.contains(ImageOperand::Lod) == counts.contains(ImageOperand::Grad)) return fail("needs either a level or two operands Grad");
  if (counts.contains(ImageOperand::MinLod) && counts.contains(ImageOperand::Lod)) return fail("can't have a MinLod with a level");
  return {};
}

}  // namespace

std::expected<void, std::string> ValidateEmitOpcode(const EmitOperand& value) {
  const std::string& op = value.opcode;
  const size_t operands = CountPlainOperands(value);
  const bool typed = value.result_component_type.has_value();
  size_t wanted = 0;
  size_t optional = 0;
  bool needs_type = false;
  bool has_value = true;
  if (op == "saturate") {
    wanted = 1;
  } else if (op == "mad") {
    wanted = 3;
  } else if (const Group* group = FindGroup(op)) {
    wanted = group->operands;
  } else if (op == kConstruct) {
    if (operands < 2 || operands > 4) return std::unexpected(std::format("'{}' has 2 to 4 operands, not {}", op, operands));
    wanted = operands;
  } else if (const ImageInstruction* image = FindImageInstruction(op)) {
    wanted = image->operands;
    optional = image->level ? 1 : 0;
    has_value = EmitHasValue(value, {});
  } else if (const Effect* effect = FindEffect(op)) {
    wanted = effect->operands;
    optional = effect->optional;
    has_value = effect->has_value;
  } else if (const Signature* signature = FindSignature(op)) {
    wanted = signature->operands.size();
    needs_type = NeedsType(signature->result);
  } else {
    return std::unexpected(std::format("'{}' can't be emitted", op));
  }
  if (operands < wanted || operands > wanted + optional) {
    const std::string range = optional == 0 ? std::to_string(wanted) : std::format("{} to {}", wanted, wanted + optional);
    return std::unexpected(std::format("'{}' has {} operands, not {}", op, range, operands));
  }
  if (auto valid = ValidateImageOperands(value); !valid) return valid;
  if (typed != needs_type) return std::unexpected(std::format("'{}' {}", op, needs_type ? "needs a result_component_type" : has_value ? "has the type of its operands"
                                                                                                                                      : "has no result, so it has no type"));
  const InstructionInfo* info = FindInstructionInfo(op);
  const bool needs_group = info != nullptr && info->HasGroupOperation();
  if (value.group_operation.has_value() != needs_group) return std::unexpected(std::format("'{}' {} group_operation", op, needs_group ? "needs a" : "has no"));
  return {};
}

}  // namespace dxp::spirv::step::common
