// Arithmetic test for dxp::spirv recipes.
//
// Every arithmetic instruction that a recipe can emit needs a case here and a
// row in the table of docs/spirv_arithmetic.md, see TestCoverage().

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;
using dxp::spirv::FindInstructionInfo;
using dxp::spirv::Instruction;
using dxp::spirv::InstructionInfo;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

/// @brief Builds a constant operand with a type, e.g. `F32("1")` or
/// `F32("[1, 2]")`.
std::string Typed(const std::string& value, const std::string& type) { return std::format("{{constant: {}, component_type: {}}}", value, type); }
std::string F16(const std::string& value) { return Typed(value, "F16"); }
std::string F32(const std::string& value) { return Typed(value, "F32"); }
std::string F64(const std::string& value) { return Typed(value, "F64"); }
std::string I32(const std::string& value) { return Typed(value, "I32"); }
std::string U32(const std::string& value) { return Typed(value, "U32"); }
std::string Any(const std::string& value) { return std::format("{{constant: {}}}", value); }
std::string Op(const std::string& op, const std::string& operands, const std::string& type = "", const std::string& group = "") {
  return std::format("{{opcode: {}, operands: [{}]{}{}}}", op, operands, type.empty() ? "" : ", result_component_type: " + type, group.empty() ? "" : ", group_operation: " + group);
}
std::string Bits(const std::string& value) { return Op("Bitcast", U32(value), "F32"); }
std::string Bool(const std::string& value) { return Op("INotEqual", U32(value) + ", " + Any("0")); }

const std::string kNanBits = Bits("2143289344");
const std::string kInfBits = Bits("2139095040");

struct Case {
  std::string op;
  std::vector<std::string> operands;
  std::string type;              ///< The result_component_type of a conversion.
  char result = 'f';             ///< `f`, `i`, `u`, `b`, or `d` for a float of another size.
  std::vector<double> expected;  ///< Result of the instruction. Empty when a single pixel cannot give one.
  std::string made;              ///< The instruction that gives the result, when it is not `op`.
  std::string group;             ///< The group_operation of `op`.
};

/// @brief One case per instruction, with inputs at the edges of the range where
/// they matter.
const std::vector<Case>& Cases() {
  static const std::vector<Case> cases = {
      // Floats.
      {"FNegate", {F32("[1.5, -2]")}, "", 'f', {-1.5, 2}},
      {"FAdd", {F32("[1.5, -2]"), Any("0.25")}, "", 'f', {1.75, -1.75}},
      {"FSub", {F32("1.5"), Any("2")}, "", 'f', {-0.5}},
      {"FMul", {F32("[1.5, 2, 3]"), Any("2")}, "", 'f', {3, 4, 6}},
      {"FDiv", {F32("1"), F32("[4, 0]")}, "", 'f', {0.25, kInf}},
      {"FRem", {F32("[5.5, -5.5]"), Any("2")}, "", 'f', {1.5, -1.5}},
      {"FMod", {F32("[5.5, -5.5]"), Any("2")}, "", 'f', {1.5, 0.5}},
      {"Dot", {F32("[1, 2, 3]"), F32("[4, 5, 6]")}, "", 'f', {32}},
      {"mad", {F32("2"), Any("3"), Any("4")}, "", 'f', {10}, "FAdd"},
      {"saturate", {Op("CompositeConstruct", F32("[-1, 0.5, 2]") + ", " + kNanBits)}, "", 'f', {0, 0.5, 1, 0}, "GLSL.NClamp"},
      {"GLSL.Fma", {F32("2"), Any("3"), Any("4")}, "", 'f', {10}},
      {"GLSL.Round", {F32("[1.25, -1.75]")}, "", 'f', {1, -2}},
      {"GLSL.RoundEven", {F32("[2.5, 3.5]")}, "", 'f', {2, 4}},
      {"GLSL.Trunc", {F32("[2.5, -3.5]")}, "", 'f', {2, -3}},
      {"GLSL.Floor", {F32("[2.5, -3.5]")}, "", 'f', {2, -4}},
      {"GLSL.Ceil", {F32("[2.5, -3.5]")}, "", 'f', {3, -3}},
      {"GLSL.Fract", {F32("[2.75, -3.75]")}, "", 'f', {0.75, 0.25}},
      {"GLSL.FAbs", {F32("[2.5, -3.5]")}, "", 'f', {2.5, 3.5}},
      {"GLSL.FSign", {F32("[2.5, -3.5, 0]")}, "", 'f', {1, -1, 0}},
      {"GLSL.Radians", {F32("180")}, "", 'f', {3.14159265}},
      {"GLSL.Degrees", {F32("3.14159265")}, "", 'f', {180}},
      {"GLSL.Sin", {F32("1")}, "", 'f', {0.84147098}},
      {"GLSL.Cos", {F32("1")}, "", 'f', {0.54030231}},
      {"GLSL.Tan", {F32("1")}, "", 'f', {1.55740772}},
      {"GLSL.Asin", {F32("0.5")}, "", 'f', {0.52359878}},
      {"GLSL.Acos", {F32("0.5")}, "", 'f', {1.04719755}},
      {"GLSL.Atan", {F32("1")}, "", 'f', {0.78539816}},
      {"GLSL.Sinh", {F32("1")}, "", 'f', {1.17520119}},
      {"GLSL.Cosh", {F32("1")}, "", 'f', {1.54308063}},
      {"GLSL.Tanh", {F32("1")}, "", 'f', {0.76159416}},
      {"GLSL.Asinh", {F32("1")}, "", 'f', {0.88137359}},
      {"GLSL.Acosh", {F32("2")}, "", 'f', {1.31695790}},
      {"GLSL.Atanh", {F32("0.5")}, "", 'f', {0.54930614}},
      {"GLSL.Atan2", {F32("1"), Any("-1")}, "", 'f', {2.35619449}},
      {"GLSL.Pow", {F32("2"), Any("10")}, "", 'f', {1024}},
      {"GLSL.Exp", {F32("1")}, "", 'f', {2.71828183}},
      {"GLSL.Log", {F32("10")}, "", 'f', {2.30258509}},
      {"GLSL.Exp2", {F32("[3, -1]")}, "", 'f', {8, 0.5}},
      {"GLSL.Log2", {F32("[8, 0.5]")}, "", 'f', {3, -1}},
      {"GLSL.Sqrt", {F32("16")}, "", 'f', {4}},
      {"GLSL.InverseSqrt", {F32("16")}, "", 'f', {0.25}},
      {"GLSL.FMin", {F32("[1, 5]"), Any("3")}, "", 'f', {1, 3}},
      {"GLSL.FMax", {F32("[1, 5]"), Any("3")}, "", 'f', {3, 5}},
      {"GLSL.FClamp", {F32("[1, 3, 9]"), Any("2"), Any("4")}, "", 'f', {2, 3, 4}},
      {"GLSL.NMin", {kNanBits, F32("[1, 5]")}, "", 'f', {1, 5}},
      {"GLSL.NMax", {F32("[1, 5]"), kNanBits}, "", 'f', {1, 5}},
      {"GLSL.NClamp", {kNanBits, F32("[2, 3]"), Any("4")}, "", 'f', {2, 3}},
      {"GLSL.FMix", {F32("2"), Any("4"), Any("0.25")}, "", 'f', {2.5}},
      {"GLSL.Step", {F32("2"), F32("[1, 2, 3]")}, "", 'f', {0, 1, 1}},
      {"GLSL.SmoothStep", {F32("0"), Any("2"), F32("[0.5, 3]")}, "", 'f', {0.15625, 1}},
      {"GLSL.ModfStruct", {F32("-2.75")}, "", 'f', {-0.75, -2}},
      {"GLSL.FrexpStruct", {F32("12")}, "", 'f', {0.75, 4}},
      {"GLSL.Ldexp", {F32("[0.75, 3]"), Any("[4, -1]")}, "", 'f', {12, 1.5}},
      {"GLSL.Length", {F32("[3, 4]")}, "", 'f', {5}},
      {"GLSL.Distance", {F32("[4, 6, 1]"), F32("[1, 2, 1]")}, "", 'f', {5}},
      {"GLSL.Cross", {F32("[1, 2, 3]"), F32("[4, 5, 6]")}, "", 'f', {-3, 6, -3}},
      {"GLSL.Normalize", {F32("[3, 4]")}, "", 'f', {0.6, 0.8}},
      {"GLSL.FaceForward", {F32("[1, 2]"), F32("[1, 0]"), F32("[3, 1]")}, "", 'f', {-1, -2}},
      {"GLSL.Reflect", {F32("[1, -1]"), F32("[0, 1]")}, "", 'f', {1, 1}},
      {"GLSL.Refract", {F32("[0.6, -0.8]"), F32("[0, 1]"), Any("0.5")}, "", 'f', {0.3, -0.95393920}},
      {"IsNan", {Op("CompositeConstruct", kNanBits + ", " + kInfBits + ", " + F32("1"))}, "", 'b', {1, 0, 0}},
      {"IsInf", {Op("CompositeConstruct", kNanBits + ", " + kInfBits + ", " + F32("1"))}, "", 'b', {0, 1, 0}},

      // Integers.
      {"SNegate", {I32("[5, -5]")}, "", 'i', {-5, 5}},
      {"IAdd", {U32("4294967295"), Any("2")}, "", 'u', {1}},
      {"ISub", {U32("1"), Any("2")}, "", 'u', {4294967295}},
      {"IMul", {U32("65537"), Any("65537")}, "", 'u', {131073}},
      {"UDiv", {U32("4294967295"), Any("2")}, "", 'u', {2147483647}},
      {"SDiv", {I32("-7"), Any("2")}, "", 'i', {-3}},
      {"UMod", {U32("4294967295"), Any("10")}, "", 'u', {5}},
      {"SRem", {I32("-7"), Any("3")}, "", 'i', {-1}},
      {"SMod", {I32("-7"), Any("3")}, "", 'i', {2}},
      {"udiv", {U32("[7, 7]"), U32("[2, 0]")}, "", 'u', {3, 4294967295}, "Select"},
      {"umod", {U32("7"), U32("[4, 0]")}, "", 'u', {3, 4294967295}, "Select"},
      {"ShiftRightLogical", {U32("4026531840"), Any("[4, 31]")}, "", 'u', {251658240, 1}},
      {"ShiftRightArithmetic", {I32("-16"), Any("[2, 31]")}, "", 'i', {-4, -1}},
      {"ShiftLeftLogical", {U32("3"), Any("[4, 31]")}, "", 'u', {48, 2147483648}},
      {"BitwiseOr", {U32("12"), Any("10")}, "", 'u', {14}},
      {"BitwiseXor", {U32("12"), Any("10")}, "", 'u', {6}},
      {"BitwiseAnd", {U32("12"), Any("10")}, "", 'u', {8}},
      {"Not", {U32("12")}, "", 'u', {4294967283}},
      {"BitFieldInsert", {U32("4294967295"), U32("[5, 0]"), Any("4"), Any("8")}, "", 'u', {4294963295, 4294963215}},
      {"BitFieldSExtract", {I32("[240, 112]"), Any("4"), Any("4")}, "", 'i', {-1, 7}},
      {"BitFieldUExtract", {U32("[4660, 65535]"), Any("4"), U32("8")}, "", 'u', {35, 255}},
      {"BitReverse", {U32("305419896")}, "", 'u', {510274632}},
      {"BitCount", {U32("[255, 0, 4294967295]")}, "", 'u', {8, 0, 32}},
      {"GLSL.FindILsb", {U32("[24, 0]")}, "", 'u', {3, 4294967295}},
      {"GLSL.FindUMsb", {U32("[268435456, 0]")}, "", 'u', {28, 4294967295}},
      {"GLSL.FindSMsb", {I32("[24, -24, -1]")}, "", 'i', {4, 4, -1}},
      {"IAddCarry", {U32("4294967295"), Any("2")}, "", 'u', {1, 1}},
      {"ISubBorrow", {U32("1"), Any("2")}, "", 'u', {4294967295, 1}},
      {"UMulExtended", {U32("4294967295"), Any("4")}, "", 'u', {4294967292, 3}},
      {"SMulExtended", {I32("-1"), Any("4")}, "", 'i', {-4, -1}},
      {"SDot", {U32("4294836225"), Any("50529027")}, "", 'u', {4294967290}},
      {"UDot", {U32("4294836225"), Any("50529027")}, "", 'u', {1530}},
      {"GLSL.SAbs", {I32("[5, -5]")}, "", 'i', {5, 5}},
      {"GLSL.SSign", {I32("[5, -5, 0]")}, "", 'i', {1, -1, 0}},
      {"GLSL.UMin", {U32("4294967295"), Any("1")}, "", 'u', {1}},
      {"GLSL.SMin", {I32("-1"), Any("1")}, "", 'i', {-1}},
      {"GLSL.UMax", {U32("4294967295"), Any("1")}, "", 'u', {4294967295}},
      {"GLSL.SMax", {I32("-1"), Any("1")}, "", 'i', {1}},
      {"GLSL.UClamp", {U32("[1, 4294967295]"), Any("2"), Any("4")}, "", 'u', {2, 4}},
      {"GLSL.SClamp", {I32("[-9, 9]"), Any("-2"), Any("4")}, "", 'i', {-2, 4}},

      // Bools and comparisons.
      {"LogicalEqual", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {1, 0, 0, 1}},
      {"LogicalNotEqual", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 1, 1, 0}},
      {"LogicalOr", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 1, 1, 1}},
      {"LogicalAnd", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 0, 0, 1}},
      {"LogicalNot", {Bool("[0, 1]")}, "", 'b', {1, 0}},
      {"Any", {Bool("[0, 1, 0]")}, "", 'b', {1}},
      {"All", {Bool("[1, 0, 1]")}, "", 'b', {0}},
      {"Select", {Bool("[0, 1]"), F32("[1, 2]"), Any("3")}, "", 'f', {3, 2}},
      {"IEqual", {I32("[1, 2, 3]"), Any("2")}, "", 'b', {0, 1, 0}},
      {"INotEqual", {I32("[1, 2, 3]"), Any("2")}, "", 'b', {1, 0, 1}},
      {"UGreaterThan", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {1, 0, 0}},
      {"SGreaterThan", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {0, 0, 1}},
      {"UGreaterThanEqual", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {1, 1, 0}},
      {"SGreaterThanEqual", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {0, 1, 1}},
      {"ULessThan", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {0, 0, 1}},
      {"SLessThan", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {1, 0, 0}},
      {"ULessThanEqual", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {0, 1, 1}},
      {"SLessThanEqual", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {1, 1, 0}},
      {"FOrdEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 0, 0}},
      {"FUnordEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 0, 1}},
      {"FOrdNotEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 1, 0}},
      {"FUnordNotEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 1, 1}},
      {"FOrdLessThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 0, 0}},
      {"FUnordLessThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 0, 1}},
      {"FOrdGreaterThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 0, 1, 0}},
      {"FUnordGreaterThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 0, 1, 1}},
      {"FOrdLessThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 1, 0, 0}},
      {"FUnordLessThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 1, 0, 1}},
      {"FOrdGreaterThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 1, 0}},
      {"FUnordGreaterThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 1, 1}},

      // Conversions.
      {"ConvertFToU", {F32("[2.75, 4294967040]")}, "U32", 'u', {2, 4294967040}},
      {"ConvertFToS", {F32("[2.75, -2.75]")}, "I32", 'i', {2, -2}},
      {"ConvertSToF", {I32("-3")}, "F32", 'f', {-3}},
      {"ConvertUToF", {I32("-1")}, "F32", 'f', {4294967296}},
      {"ftoi", {Op("CompositeConstruct", F32("[-2.75, 1e10, -1e10]") + ", " + kNanBits)}, "", 'i', {-2, 2147483647, -2147483648, 0}, "Select"},
      {"ftou", {Op("CompositeConstruct", F32("[2.75, 1e10, -3]") + ", " + kNanBits)}, "", 'u', {2, 4294967295, 0, 0}, "Select"},
      {"UConvert", {I32("-1")}, "U16", 'u', {65535}},
      {"SConvert", {Typed("-2", "I16")}, "I32", 'i', {-2}},
      {"FConvert", {F32("[1.5, 65536]")}, "F16", 'd', {1.5, kInf}},
      {"QuantizeToF16", {F32("0.1")}, "", 'f', {0.0999755859375}},
      {"Bitcast", {F32("1")}, "U32", 'u', {1065353216}},
      {"GLSL.PackSnorm4x8", {F32("[1, -1, 0, 0.5]")}, "", 'u', {1073774975}},
      {"GLSL.PackUnorm4x8", {F32("[1, 0, 0.2, 9]")}, "", 'u', {4281532671}},
      {"GLSL.PackSnorm2x16", {F32("[1, -1]")}, "", 'u', {2147581951}},
      {"GLSL.PackUnorm2x16", {F32("[0, 1]")}, "", 'u', {4294901760}},
      {"GLSL.PackHalf2x16", {F32("[1, -2]")}, "", 'u', {3221240832}},
      {"GLSL.PackDouble2x32", {U32("[0, 1073217536]")}, "", 'd', {1.5}},
      {"GLSL.UnpackSnorm2x16", {U32("2147581951")}, "", 'f', {1, -1}},
      {"GLSL.UnpackUnorm2x16", {U32("4294901760")}, "", 'f', {0, 1}},
      {"GLSL.UnpackHalf2x16", {U32("3221240832")}, "", 'f', {1, -2}},
      {"GLSL.UnpackSnorm4x8", {U32("8487551")}, "", 'f', {1, -0.99212598, -1, 0}},
      {"GLSL.UnpackUnorm4x8", {U32("4281532671")}, "", 'f', {1, 0, 0.2, 1}},
      {"GLSL.UnpackDouble2x32", {F64("1.5")}, "", 'u', {0, 1073217536}},

      // Vectors. The two Dynamic instructions accept an index that is not constant.
      {"CompositeConstruct", {F32("[1, 2]"), F32("3")}, "", 'f', {1, 2, 3}},
      {"VectorExtractDynamic", {F32("[1, 2, 3]"), U32("2")}, "", 'f', {3}},
      {"VectorInsertDynamic", {F32("[1, 2, 3]"), Any("9"), Any("1")}, "", 'f', {1, 9, 3}},

      // Group operations. The interpreter runs the third invocation of a group
      // of four, which all have the same values.
      {"GroupNonUniformElect", {}, "", 'b', {0}},
      {"GroupNonUniformAll", {Bool("1")}, "", 'b', {1}},
      {"GroupNonUniformAny", {Bool("0")}, "", 'b', {0}},
      {"GroupNonUniformAllEqual", {F32("[1, 2]")}, "", 'b', {1}},
      {"GroupNonUniformBroadcast", {F32("[1, 2]"), Any("3")}, "", 'f', {1, 2}},
      {"GroupNonUniformBroadcastFirst", {Bool("[1, 0]")}, "", 'b', {1, 0}},
      {"GroupNonUniformBallot", {Bool("1")}, "", 'u', {15, 0, 0, 0}},
      {"GroupNonUniformBallotBitCount", {U32("[13, 0, 0, 0]")}, "", 'u', {3}, "", "reduce"},
      {"GroupNonUniformShuffle", {I32("[1, 2]"), Any("3")}, "", 'i', {1, 2}},
      {"GroupNonUniformIAdd", {I32("[5, -5]")}, "", 'i', {20, -20}, "", "reduce"},
      {"GroupNonUniformFAdd", {F32("[1.5, 2]")}, "", 'f', {4.5, 6}, "", "inclusive_scan"},
      {"GroupNonUniformIMul", {U32("65537")}, "", 'u', {131073}, "", "exclusive_scan"},
      {"GroupNonUniformFMul", {F32("[2, 3]")}, "", 'f', {4, 9}, "", "exclusive_scan"},
      {"GroupNonUniformSMin", {I32("-1")}, "", 'i', {-1}, "", "reduce"},
      {"GroupNonUniformUMin", {U32("4294967295")}, "", 'u', {4294967295}, "", "reduce"},
      {"GroupNonUniformFMin", {F32("[1, 2]")}, "", 'f', {1, 2}, "", "reduce"},
      {"GroupNonUniformSMax", {I32("-1")}, "", 'i', {-1}, "", "reduce"},
      {"GroupNonUniformUMax", {U32("4294967295")}, "", 'u', {4294967295}, "", "reduce"},
      {"GroupNonUniformFMax", {F32("[1, 2]")}, "", 'f', {1, 2}, "", "reduce"},
      {"GroupNonUniformBitwiseAnd", {U32("12")}, "", 'u', {12}, "", "reduce"},
      {"GroupNonUniformBitwiseOr", {U32("12")}, "", 'u', {12}, "", "reduce"},
      {"GroupNonUniformBitwiseXor", {U32("12")}, "", 'u', {12}, "", "inclusive_scan"},
      {"GroupNonUniformQuadBroadcast", {F32("[1, 2]"), Any("3")}, "", 'f', {1, 2}},
      {"GroupNonUniformQuadSwap", {F32("[1, 2]"), Any("2")}, "", 'f', {1, 2}},

      // Derivatives.
      {"DPdx", {"{capture: color}"}},
      {"DPdy", {"{capture: color}"}},
      {"Fwidth", {"{capture: color}"}},
      {"DPdxFine", {"{capture: color}"}},
      {"DPdyFine", {"{capture: color}"}},
      {"FwidthFine", {"{capture: color}"}},
      {"DPdxCoarse", {"{capture: color}"}},
      {"DPdyCoarse", {"{capture: color}"}},
      {"FwidthCoarse", {"{capture: color}"}},
  };
  return cases;
}

std::string Join(const std::vector<std::string>& texts) {
  std::string joined;
  for (const std::string& text : texts) joined += (joined.empty() ? "" : ", ") + text;
  return joined;
}

/// @brief Builds the test module with 16 and 64 bit scalar types added.
Bytes Wide(spv_target_env version = SPV_ENV_VULKAN_1_1) {
  std::string module = Module(Color("OpStore %out %color\n"), "%half_t = OpTypeFloat 16\n%double = OpTypeFloat 64\n%short = OpTypeInt 16 1\n%ushort = OpTypeInt 16 0\n%long = OpTypeInt 64 1\n%ulong = OpTypeInt 64 0\n");
  for (const char* capability : {"Float16", "Float64", "Int16", "Int64"}) module = WithCapability(std::move(module), capability);
  return Assemble(module, version);
}

/// @brief Builds a rule that emits the value `made` and multiplies the color
/// with its first component.
std::string Uses(const std::string& emit, char result) {
  const std::string part = "{capture: made, components: x}";
  std::string factor = part;
  if (result == 'i') factor = Op("ConvertSToF", part, "F32");
  if (result == 'u') factor = Op("ConvertUToF", part, "F32");
  if (result == 'd') factor = Op("FConvert", part, "F32");
  if (result == 'b') factor = Op("Select", part + ", " + F32("1") + ", " + Any("0"));
  return Rule(kSum + "      emit:\n        - " + emit + "\n        - {opcode: FMul, operands: [{capture: sum}, " + factor + "], replace_captured: sum}\n");
}

std::string Named(const std::string& entry) { return "{name: made, " + entry.substr(1); }

/// @brief Finds the last instruction with an opcode. `used` is how many
/// instructions with the same opcode Uses() adds after it.
const Instruction* FindLast(const ShaderProgram& program, uint32_t opcode, size_t used = 0) {
  std::vector<const Instruction*> found;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == opcode) found.push_back(&instruction);
  }
  return found.size() > used ? found[found.size() - 1 - used] : nullptr;
}

/// @brief Evaluates the instruction that FindLast() returns and gives its
/// components.
std::vector<double> Numbers(const Bytes& module, uint32_t opcode, size_t used = 0) {
  std::vector<double> numbers;
  const auto program = ShaderProgram::FromBytes(module);
  const Instruction* instruction = FindLast(*program, opcode, used);
  if (instruction == nullptr) return numbers;
  try {
    Interpreter interpreter(*program, 1);
    interpreter.Run();
    Flatten(interpreter.ValueOf(instruction->id), numbers);
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return numbers;
}

std::string Text(const std::vector<double>& numbers) {
  std::string text;
  for (const double number : numbers) text += std::format(" {}", number);
  return text;
}

/// @brief Compares integers exactly, and infinity only with infinity, since
/// IsClose() accepts any value when the other one is infinite.
bool IsSame(double a, double b) { return a == b || (std::isfinite(a) == std::isfinite(b) && IsClose(a, b) && std::abs(a - b) < 0.5); }
bool AreSame(const std::vector<double>& a, const std::vector<double>& b) {
  return std::ranges::equal(a, b, [](double x, double y) { return (std::isnan(x) && std::isnan(y)) || IsSame(x, y); });
}

void CheckMakes(const std::string& entry, char result, const std::vector<double>& expected, const std::string& made, const std::string& what) {
  const RecipeReport report = Apply(Uses(Named(entry), result), Wide(), what);
  if (!report.modified) return;
  const std::vector<double> numbers = Numbers(report.output_bytes, FindInstructionInfo(made)->opcode);
  Check(AreSame(numbers, expected), std::format("{} makes{}, not{}", what, Text(expected), Text(numbers)));
}

void TestCases() {
  for (const Case& test : Cases()) {
    const std::string made = test.made.empty() ? test.op : test.made;
    const std::string entry = Op(test.op, Join(test.operands), test.type, test.group);
    const bool constructs = test.op == "CompositeConstruct";  // Only becomes an instruction when the whole vector is used.
    const bool pair = test.op.ends_with("Extended") || test.op.ends_with("Struct") || test.op == "IAddCarry" || test.op == "ISubBorrow";
    Check(FindInstructionInfo(made)->Is(pair ? InstructionInfo::kPair : InstructionInfo::kPure), test.op + " can be removed when its result is unused");
    for (spv_target_env version : kVersions) {
      if (version == SPV_ENV_UNIVERSAL_1_0 && test.op.starts_with("GroupNonUniform")) version = SPV_ENV_UNIVERSAL_1_3;
      const RecipeReport report = Apply(Uses(Named(entry), test.result), Wide(version), test.op);
      if (!report.modified || constructs) continue;
      const auto program = ShaderProgram::FromBytes(report.output_bytes);
      const uint32_t opcode = FindInstructionInfo(made)->opcode;
      Check(FindLast(*program, opcode) != nullptr, test.op + " is in the patched module");
      if (!test.expected.empty()) {
        const std::vector<double> numbers = Numbers(report.output_bytes, opcode, test.op == "FMul" || test.op == "FConvert" ? 1 : 0);
        Check(AreSame(numbers, test.expected), std::format("{} makes{}, not{}", test.op, Text(test.expected), Text(numbers)));
      }
      // The emitted instruction must match a pattern with all of its operands.
      std::string operands;
      for (size_t i = 0; i < test.operands.size(); ++i) operands += std::format("{}{{capture: operand{}}}", i == 0 ? "" : ", ", i);
      const auto matched = Run(Rule(std::format("      match: {{opcode: {}, capture: all, operands: [{}]{}}}\n", test.op, operands, test.group.empty() ? "" : ", group_operation: " + test.group)), report.output_bytes);
      Check(matched && Matches(*matched) >= 1, test.op + " is matched with all of its operands");
    }
  }
}

bool CanEmit(const std::string& op) {
  const auto report = Run(Uses(Named(Op(op, F32("1"))), 'f'), Wide());
  return report || !report.error().contains(std::format("'{}' can't be emitted", op));
}

/// @brief Checks that the instructions a recipe can emit, the cases here and
/// the table in the docs are the same set.
void TestCoverage(const std::filesystem::path& docs) {
  std::set<std::string> tested;
  for (const Case& test : Cases()) tested.insert(test.op);
  // These read an input, so spirv_interface_test covers them.
  tested.insert({"GLSL.InterpolateAtCentroid", "GLSL.InterpolateAtSample", "GLSL.InterpolateAtOffset"});
  for (const InstructionInfo& info : dxp::spirv::GetInstructionInfos()) {
    const std::string name(info.name);
    // Resource reads are not arithmetic and have their own tests.
    if (!info.Is(InstructionInfo::kPure) || name.starts_with("Image") || name == "Load" || name == "ArrayLength") continue;
    if (CanEmit(name)) Check(tested.contains(name), name + " can be emitted, so it needs a case in this test");
  }
  std::set<std::string> documented;
  std::istringstream lines(ReadText(docs / "spirv_arithmetic.md"));
  for (std::string line; std::getline(lines, line);) {
    if (!line.starts_with("| ")) continue;
    // The third column has the recipe, with the names of its instructions.
    size_t begin = 0;
    for (int cell = 0; cell < 2 && begin != std::string::npos; ++cell) begin = line.find("| ", begin + 1);
    if (begin == std::string::npos) continue;
    std::string word;
    for (const char letter : line.substr(begin + 2, line.find(" |", begin + 1) - begin - 2) + " ") {
      if (std::isalnum(static_cast<unsigned char>(letter)) != 0 || letter == '.') {
        word += letter;
        continue;
      }
      if (FindInstructionInfo(word) != nullptr || std::ranges::contains(std::array{"saturate", "mad", "ftoi", "ftou", "udiv", "umod"}, word)) documented.insert(word);
      word.clear();
    }
  }
  for (const std::string& name : tested) Check(documented.contains(name), name + " has a case, so docs/spirv_arithmetic.md must list it");
  for (const std::string& name : documented) Check(tested.contains(name), name + " is listed in docs/spirv_arithmetic.md, so it needs a case in this test");
}

/// @brief Checks the recipes in the docs that need several instructions to
/// reproduce D3D's semantics.
void TestMeaningOfD3d() {
  const auto clamped_field = [](const std::string& op, const std::string& value, const std::string& offset, const std::string& width) {
    const std::string at = Op("BitwiseAnd", offset + ", " + Any("31"));
    const std::string count = Op("GLSL.UMin", Op("BitwiseAnd", width + ", " + Any("31")) + ", " + Op("ISub", Any("32") + ", " + at));
    return Op(op, value + ", " + at + ", " + count);
  };
  CheckMakes(clamped_field("BitFieldUExtract", U32("4026531840"), U32("28"), U32("8")), 'u', {15}, "BitFieldUExtract", "ubfe over the end");
  CheckMakes(clamped_field("BitFieldUExtract", U32("4026531840"), U32("28"), U32("32")), 'u', {0}, "BitFieldUExtract", "ubfe of 32 bits");
  CheckMakes(clamped_field("BitFieldSExtract", I32("-268435456"), U32("28"), U32("8")), 'i', {-1}, "BitFieldSExtract", "ibfe over the end");
  CheckMakes(Op("ShiftLeftLogical", U32("3") + ", " + Op("BitwiseAnd", U32("33") + ", " + Any("31"))), 'u', {6}, "ShiftLeftLogical", "ishl by 33");
  const auto from_top = [](const std::string& op, const std::string& value) {
    const std::string bit = Op(op, value);
    return Op("Select", Op("IEqual", bit + ", " + Any("4294967295")) + ", " + bit + ", " + Op("ISub", Any("31") + ", " + bit));
  };
  CheckMakes(from_top("GLSL.FindUMsb", U32("[268435456, 0]")), 'u', {3, 4294967295}, "Select", "firstbit_hi");
  CheckMakes(Op("GLSL.PackHalf2x16", Op("CompositeConstruct", F32("1") + ", " + Any("0"))), 'u', {15360}, "GLSL.PackHalf2x16", "f32tof16");
  CheckMakes(Op("LogicalNot", Op("LogicalOr", Op("IsNan", kInfBits) + ", " + Op("IsInf", kInfBits))), 'b', {0}, "LogicalNot", "IsFinite");
  CheckMakes(Op("Select", Bool("[1, 0]") + ", " + I32("-1") + ", " + Any("0")), 'i', {-1, 0}, "Select", "a mask");
  const std::string magnitude = Op("BitwiseAnd", Op("Bitcast", F32("[1, 0, -1e38]"), "U32") + ", " + Any("2147483647"));
  CheckMakes(Op("ULessThan", Op("ISub", magnitude + ", " + Any("8388608")) + ", " + Any("2130706432")), 'b', {1, 0, 1}, "ULessThan", "IsNormal");
  CheckMakes(Op("ULessThan", Op("ISub", Op("BitwiseAnd", U32("2139095040") + ", " + Any("2147483647")) + ", " + Any("8388608")) + ", " + Any("2130706432")), 'b', {0}, "ULessThan", "IsNormal of infinity");
  // Constants without a component_type take the type that the opcode needs.
  CheckMakes(Op("udiv", Any("7") + ", " + Any("0")), 'u', {4294967295}, "Select", "udiv of constants");
  CheckMakes(Op("ftoi", kInfBits), 'i', {2147483647}, "Select", "ftoi of infinity");
  // FClamp of NaN is undefined, NClamp returns a bound. The interpreter treats
  // both alike, so check the opcode.
  for (const std::string op : {"ftoi", "ftou"}) {
    const auto program = ShaderProgram::FromBytes(Apply(Uses(Named(Op(op, kNanBits)), op == "ftoi" ? 'i' : 'u'), Wide(), op + " of NaN").output_bytes);
    Check(program && FindLast(*program, FindInstructionInfo("GLSL.NClamp")->opcode) != nullptr, op + " clamps with GLSL.NClamp, which is defined for NaN");
  }
  CheckMakes(Op("ftou", F32("4294967040")), 'u', {4294967040}, "Select", "ftou of the last float in range");
}

/// @brief Checks instructions on values that the shader calculates, with
/// results used by component.
void TestPixels() {
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  const auto check = [&](const std::string& emit, const std::string& what, const auto& change) {
    const RecipeReport report = Apply(Rule(kSum + "      emit:\n" + emit), module, what);
    if (report.modified) CheckPixels(module, report.output_bytes, what, [&](std::vector<double> pixel, const auto&) { change(pixel); return pixel; });
  };
  const auto length = [](const std::vector<double>& x) { return std::sqrt((x[0] * x[0]) + (x[1] * x[1]) + (x[2] * x[2])); };
  check(
      "        - {name: unit, opcode: GLSL.Normalize, operands: [{capture: sum, components: xyz}]}\n"
      "        - {name: size, opcode: GLSL.Length, operands: [{capture: sum, components: xyz}]}\n"
      "        - {opcode: CompositeConstruct, operands: [{capture: unit}, {capture: size}], replace_captured: sum}\n",
      "normalize and length", [&](std::vector<double>& x) {
        const double size = length(x);
        for (size_t i = 0; i < 3; ++i) x[i] /= size;
        x[3] = size;
      });
  check(
      "        - {name: parts, opcode: GLSL.FrexpStruct, operands: [{capture: sum, components: y}]}\n"
      "        - {name: whole, opcode: GLSL.ModfStruct, operands: [{capture: sum, components: x}]}\n"
      "        - {opcode: CompositeConstruct, operands: [{capture: whole}, {capture: parts}], replace_captured: sum}\n",
      "results of two numbers", [](std::vector<double>& x) {
        int exponent = 0;
        const double y = x[1];
        x[1] = std::trunc(x[0]);
        x[0] -= x[1];
        x[2] = std::frexp(y, &exponent);
        x[3] = exponent;
      });
  check(
      "        - {name: any, opcode: Any, operands: [{opcode: FOrdLessThan, operands: [{capture: sum}, {constant: -1.5}]}]}\n"
      "        - {opcode: Select, operands: [{capture: any}, {constant: 9}, {capture: sum}], replace_captured: sum}\n",
      "one bool for all", [](std::vector<double>& x) {
        if (std::ranges::any_of(x.begin(), x.begin() + 4, [](double number) { return number < -1.5; })) std::fill(x.begin(), x.begin() + 4, 9.0);
      });
}

/// @brief Checks two-result instructions on vectors, in the form that compilers
/// emit.
void TestPairs() {
  const std::string body = R"(%input = OpLoad %vec4 %in
%bits = OpBitcast %uvec4 %input
%sum = OpUMulExtended %pair %bits %three
%low = OpCompositeExtract %uvec4 %sum 0
%high = OpCompositeExtract %uvec4 %sum 1
%mixed = OpIAdd %uvec4 %low %high
%color = OpConvertUToF %vec4 %mixed
OpStore %out %color
)";
  const Bytes module = Assemble(Module(body, "%uint = OpTypeInt 32 0\n%uvec4 = OpTypeVector %uint 4\n%pair = OpTypeStruct %uvec4 %uvec4\n%u3 = OpConstant %uint 3\n%three = OpConstantComposite %uvec4 %u3 %u3 %u3 %u3\n"));
  CheckValid(module, "a pair of vectors");
  const std::string pattern = "{opcode: UMulExtended, operands: [{constant: 3}, {opcode: Bitcast, capture: bits}]}";
  Apply(Rule("      match: " + pattern + "\n"), module, "a pair of vectors is matched");
  Apply(Rule("      match: {opcode: UMulExtended, operands: [{constant: 4}]}\n"), module, "a pair of vectors with another constant", 0);
  const RecipeReport report = Apply(Rule("      match: {opcode: IAdd, capture: mixed, operands: [" + pattern + ", {opcode: UMulExtended}]}\n      emit:\n        - {opcode: IMul, operands: [{capture: bits}, {constant: 3}], replace_captured: mixed}\n"), module, "the results of a pair are matched");
  Check(report.modified && FindLast(*ShaderProgram::FromBytes(report.output_bytes), 151) == nullptr, "a two-result instruction is removed when nothing uses it");
  CheckError(Rule("      match: {opcode: UMulExtended, capture: pair}\n      emit:\n        - {constant: 1, component_type: U32, replace_captured: pair}\n"), module, "can't replace 'pair': the new value has another type");
}

/// @brief Checks `extract`, which selects one result of a two-result
/// instruction.
void TestExtract() {
  const auto product = [](const std::string& low, const std::string& high, spv_target_env version = SPV_ENV_VULKAN_1_1) {
    const std::string body =
        "%input = OpLoad %vec4 %in\n%bits = OpBitcast %uvec4 %input\n%sum = OpUMulExtended %pair %bits %three\n"
        "%low = OpCompositeExtract %uvec4 %sum 0\n%high = OpCompositeExtract %uvec4 %sum 1\n%changed = OpIAdd %uvec4 %high %three\n";
    return Assemble(Module(body + "%top = OpShiftRightLogical %uvec4 " + low + " %u28\n%tall = OpIMul %uvec4 " + high + " %u16\n%mixed = OpIAdd %uvec4 %top %tall\n%color = OpConvertUToF %vec4 %mixed\nOpStore %out %color\n",
                           "%uint = OpTypeInt 32 0\n%uvec4 = OpTypeVector %uint 4\n%pair = OpTypeStruct %uvec4 %uvec4\n%c3 = OpConstant %uint 3\n%c16 = OpConstant %uint 16\n%c28 = OpConstant %uint 28\n%big = OpConstant %uint 1610612736\n"
                           "%three = OpConstantComposite %uvec4 %c3 %c3 %c3 %c3\n%u16 = OpConstantComposite %uvec4 %c16 %c16 %c16 %c16\n%u28 = OpConstantComposite %uvec4 %c28 %c28 %c28 %c28\n%bigs = OpConstantComposite %uvec4 %big %big %big %big\n"),
                    version);
  };
  const auto match = [](const std::string& index, const std::string& emit) {
    return Rule("      match: {opcode: UMulExtended, extract: {indices: [" + index + "]}, capture: half, operands: [{opcode: Bitcast}, {constant: 3}]}\n" + (emit.empty() ? "" : "      emit: [{" + emit + ", replace_captured: half}]\n"));
  };
  const std::string add = "opcode: IAdd, operands: [{capture: half}, {constant: 3}]";
  const std::string big = "constant: 1610612736, component_type: U32";
  for (const auto version : {SPV_ENV_UNIVERSAL_1_0, SPV_ENV_UNIVERSAL_1_6}) {
    const Bytes module = product("%low", "%high", version);
    CheckSame(match("1", add), module, product("%low", "%changed", version), "the second result is replaced");
    CheckSame(match("0", big), module, product("%bigs", "%high", version), "the first result is replaced");
  }
  const Bytes module = product("%low", "%high");

  // The extract in an operand pattern.
  const auto operands = [](const std::string& low, const std::string& high, const std::string& emit = "") {
    return Rule("      match: {opcode: IAdd, operands: [{opcode: ShiftRightLogical, operands: [{opcode: UMulExtended, extract: {indices: [" + low + "]}, capture: low}]}, {opcode: IMul, operands: [{opcode: UMulExtended, extract: {indices: [" + high + "]}, capture: high}]}]}\n" + emit);
  };
  Apply(operands("0", "1"), module, "both results are told apart");
  Apply(operands("1", "1"), module, "the first result isn't the second", 0);
  Apply(operands("0", "0"), module, "the second result isn't the first", 0);
  const std::string both = "      emit:\n        - {" + big + ", replace_captured: low}\n        - {opcode: Bitcast, result_component_type: U32, operands: [{constant: [1, 2, 3, 4], component_type: I32}], replace_captured: high}\n";
  const auto report = Run(operands("0", "1", both), module);
  Check(report && report->modified && FindLast(*ShaderProgram::FromBytes(report->output_bytes), 151) == nullptr, "a two-result instruction is removed when both results are replaced" + (report ? "" : ": " + report.error()));
  if (report) {
    CheckValid(report->output_bytes, "both results are replaced");
    const std::vector<double> drawn = Draw(report->output_bytes, 1);
    Check(std::ranges::equal(std::span(drawn).first(4), std::vector<double>{6 + 16, 6 + 32, 6 + 48, 6 + 64}), "each result gets its own new value");
  }
  CheckError(operands("0", "0", both), product("%low", "%low"), "can't replace 'high': the same value is replaced twice");

  // The results can have different types.
  const auto split = [](const std::string& significand, const std::string& exponent) {
    return Assemble(Module(Color("%parts = OpExtInst %pair %glsl FrexpStruct %color\n%s = OpCompositeExtract %vec4 %parts 0\n%e = OpCompositeExtract %ivec4 %parts 1\n%scaled = OpFMul %vec4 %s %twos\n"
                                 "%f = OpConvertSToF %vec4 "
                                 + exponent + "\n%both = OpFAdd %vec4 %s %f\nOpStore %out " + significand + "\nOpStore %out1 %both\n"),
                           "%ivec4 = OpTypeVector %int 4\n%pair = OpTypeStruct %vec4 %ivec4\n%nine = OpConstant %int 9\n%nines = OpConstantComposite %ivec4 %nine %nine %nine %nine\n%twos = OpConstantComposite %vec4 %f2 %f2 %f2 %f2\n"));
  };
  const auto frexp = [](const std::string& index, const std::string& feeds, const std::string& emit) {
    return Rule("      match: {opcode: GLSL.FrexpStruct, extract: {indices: [" + index + "]}, capture: part" + feeds + "}\n      emit: [{" + emit + ", replace_captured: part}]\n");
  };
  const std::string twice = "opcode: FMul, operands: [{capture: part}, {constant: 2}]";
  const std::string output = ", feeds: {output: 0, components: xyzw}";
  CheckSame(frexp("1", "", "constant: 9, component_type: I32"), split("%s", "%e"), split("%s", "%nines"), "the exponent is replaced");
  CheckSame(frexp("0", output, twice), split("%s", "%e"), split("%scaled", "%e"), "the result that feeds an output is replaced");
  Apply(frexp("1", output, twice), split("%s", "%e"), "the exponent doesn't feed the output", 0);
  CheckError(frexp("1", "", twice), split("%s", "%e"), "FMul");

  // In a function with several calls.
  const auto called = [](const std::string& returned) {
    return Assemble(Module(Color("%a = OpFunctionCall %vec4 %f %color\n%b = OpFunctionCall %vec4 %f %a\nOpStore %out %b\n"),
                           "%pair = OpTypeStruct %vec4 %vec4\n%f_type = OpTypeFunction %vec4 %vec4\n%twos = OpConstantComposite %vec4 %f2 %f2 %f2 %f2\n", "%vec4",
                           "%f = OpFunction %vec4 None %f_type\n%p = OpFunctionParameter %vec4\n%f_entry = OpLabel\n%parts = OpExtInst %pair %glsl ModfStruct %p\n%x = OpCompositeExtract %vec4 %parts 0\n"
                           "%y = OpCompositeExtract %vec4 %parts 1\n%yy = OpFAdd %vec4 %y %twos\n%r = OpFAdd %vec4 %x "
                               + returned + "\nOpReturnValue %r\nOpFunctionEnd\n"));
  };
  CheckSame(Rule("      match: {opcode: GLSL.ModfStruct, extract: {indices: [1]}, capture: whole}\n      emit: [{opcode: FAdd, operands: [{capture: whole}, {constant: 2}], replace_captured: whole}]\n"), called("%y"), called("%yy"), "a result in a function is replaced");

  const auto error = [&](const std::string& what, const std::string& message) { CheckError(Rule("      match: {" + what + "}\n"), module, message); };
  const std::string two = "only an opcode with two results, like IAddCarry, can have an extract";
  const std::string which = "the indices of an extract are [0] for the first result or [1] for the second";
  error("opcode: IAdd, extract: {indices: [0]}", two);
  error("opcode: saturate, extract: {indices: [0]}", two);
  error("opcode: IAdd, operands: [{capture: a, extract: {indices: [0]}}]", two);
  error("opcode: UMulExtended, extract: {indices: []}", which);
  error("opcode: UMulExtended, extract: {indices: [2]}", which);
  error("opcode: IAdd, operands: [{opcode: UMulExtended, extract: {indices: [0, 1]}}]", which);
}

/// @brief Checks that arithmetic on 8 and 16 bit values adds its capability. A
/// module that only loads, stores and converts them does not declare it.
void TestSmallNumbers() {
  struct Small {
    std::string type;
    std::string wide;
    std::string convert;
    std::string to_float;
    std::string capability;
    std::string load;  ///< The result_component_type that the recipe converts a load to.
    std::string multiply = "IMul";
    std::string less = "ULessThan";
  };
  const Small smalls[] = {
      {"OpTypeFloat 16", "%float", "FConvert", "OpCopyObject %float", "Float16", "F32", "FMul", "FOrdLessThan"},
      {"OpTypeInt 16 0", "%uint", "UConvert", "OpConvertUToF %float", "Int16", "U32"},
      {"OpTypeInt 16 1", "%int", "SConvert", "OpConvertSToF %float", "Int16", "I32", "IMul", "SLessThan"},
      {"OpTypeInt 8 0", "%uint", "UConvert", "OpConvertUToF %float", "Int8", "U32"},
      {"OpTypeInt 8 1", "%int", "SConvert", "OpConvertSToF %float", "Int8", "I32", "IMul", "SLessThan"},
  };
  for (const Small& small : smalls) {
    const std::string bits = small.type.contains(" 8") ? "8" : "16";
    const std::string storage = std::format("StorageBuffer{0}BitAccess\nOpExtension \"SPV_KHR_{0}bit_storage\"\nOpExtension \"SPV_KHR_storage_buffer_storage_class\"", bits);
    const std::string load = "%small = OpLoad %small_type %place\n";
    const std::string convert = std::format("%wide = Op{} {} %small\n", small.convert, small.wide);
    // `declares`: the module already has the capability for arithmetic.
    const auto module = [&](const std::string& body, spv_target_env version, bool declares, const std::string& constant = "") {
      const std::string globals = "%uint = OpTypeInt 32 0\n%small_type = " + small.type + "\n%small2 = OpTypeVector %small_type 2\n%block = OpTypeStruct %small_type\n%to_block = OpTypePointer StorageBuffer %block\n%to_small = OpTypePointer StorageBuffer %small_type\n%data = OpVariable %to_block StorageBuffer\n" + constant;
      const std::string text = Added("%place = OpAccessChain %to_small %data %n0\n" + body + "%number = " + small.to_float + " %wide\n%all = OpCompositeConstruct %vec4 %number %f1 %f1 %f1\nOpStore %out %all\n", globals, "OpDecorate %data DescriptorSet 0\nOpDecorate %data Binding 0\nOpDecorate %block Block\nOpMemberDecorate %block 0 Offset 0\n", version >= SPV_ENV_UNIVERSAL_1_4 ? " %data" : "");
      return Assemble(WithCapability(declares ? WithCapability(text, small.capability) : text, storage), version);
    };
    const auto check = [&](const std::string& emit, const std::string& mode, bool calculates, const std::string& wanted, const std::string& constant = "") {
      const std::string recipe = Steps(OwnRule("opcode: " + small.convert + ", capture: wide, operands: [{capture: small}]", emit, mode));
      const std::string what = small.type + ": " + emit;
      for (const spv_target_env version : kVersions) {
        CheckDoes(recipe, module(load + convert, version, false), module(wanted, version, calculates, constant), what);
        for (const bool declares : {false, true}) {
          const auto report = Run(recipe, module(load + convert, version, declares));
          Check(report && report->added_capabilities == (calculates && !declares ? std::vector{small.capability} : std::vector<std::string>{}), what + ": the capability is added exactly when it is needed and missing");
        }
      }
    };
    const auto widened = [&](const std::string& value) { return std::format("opcode: {}, result_component_type: {}, operands: [{}], replace_captured: wide", small.convert, small.load, value); };
    const std::string captured = "{capture: small}";
    const std::string type = small.type == "OpTypeFloat 16" ? "F16" : (small.type.ends_with("1") ? "I" : "U") + bits;
    const std::string twice = std::format("Op{} {} ", small.multiply == "FMul" ? "FAdd" : "IAdd", small.wide);
    const std::string one = "%one = OpConstant " + small.wide + " 1\n";
    // Loads, stores and conversions do not need the capability.
    check("opcode: Store, operands: [{capture: small}, " + Op(small.convert, "{capture: wide}", type) + "]", "after", false, load + convert + "%narrow = Op" + small.convert + " %small_type %wide\nOpStore %place %narrow\n");
    const std::string sum = std::format("opcode: {}, operands: [{{capture: wide}}, {}], replace_captured: wide", twice.substr(2, 4), Op(small.convert, Op("Load", captured), small.load));
    check(sum, "replace", false, load + Replaced(convert, "%wide", "%first") + "%again = OpLoad %small_type %place\n%second = Op" + small.convert + " " + small.wide + " %again\n%wide = " + twice + "%first %second\n");
    // A constant, a result, an operand and a vector of the small type do.
    check("opcode: Store, operands: [{capture: small}, {constant: 2}]", "after", true, load + convert + "OpStore %place %two\n", "%two = OpConstant %small_type 2\n");
    check(widened(Op(small.multiply, captured + ", " + captured)), "replace", true, load + "%product = Op" + small.multiply + " %small_type %small %small\n" + Replaced(convert, "%small", "%product"));
    check(std::format("opcode: Select, operands: [{}, {{capture: wide}}, {{constant: 1}}], replace_captured: wide", Op(small.less, captured + ", " + captured)), "replace", true, load + "%wide = OpCopyObject " + small.wide + " %one\n", one);
    const std::string pair = Op("CompositeConstruct", captured + ", " + captured);
    check(std::format("opcode: {}, operands: [{{capture: wide}}, {}], components: y, replace_captured: wide", twice.substr(2, 4), Op(small.convert, pair, small.load)), "replace", true, load + Replaced(convert, "%wide", "%first") + "%wide = " + twice + "%first %first\n");
  }
}

void TestCapabilities() {
  const auto emit = [](const std::string& entry, char result) { return Uses(Named(entry), result); };
  const std::string color = "{capture: color}";
  using Names = std::vector<std::string>;
  for (const std::string op : {"DPdx", "DPdy", "Fwidth"}) {
    Check(Apply(emit(Op(op, color), 'f'), Wide(), op).added_capabilities.empty(), op + " adds no capability");
    for (const std::string kind : {"Fine", "Coarse"}) Check(Apply(emit(Op(op + kind, color), 'f'), Wide(), op + kind).added_capabilities == Names{"DerivativeControl"}, op + kind + " adds DerivativeControl");
  }
  const std::string dot = emit(Op("UDot", U32("1") + ", " + Any("2")), 'u');
  for (const spv_target_env version : kVersions) {
    const RecipeReport report = Apply(dot, Wide(version), "UDot");
    Check(report.added_capabilities == Names{"DotProduct", "DotProductInput4x8BitPacked"}, "UDot adds DotProduct and DotProductInput4x8BitPacked");
    Check(report.added_extensions == (version == SPV_ENV_UNIVERSAL_1_0 ? Names{"SPV_KHR_integer_dot_product"} : Names{}), "UDot adds SPV_KHR_integer_dot_product before SPIR-V 1.6 only");
  }
}

/// @brief Checks group operations. What the interpreter cannot tell apart is
/// checked in the operand words.
void TestGroups() {
  const auto count = [](const std::string& group, const std::string& ballot) { return Op("GroupNonUniformBallotBitCount", ballot, "", group); };
  for (const auto& [group, sum, bits, word] : {std::tuple("reduce", 20.0, 3.0, 0U), std::tuple("inclusive_scan", 15.0, 2.0, 1U), std::tuple("exclusive_scan", 10.0, 1.0, 2U)}) {
    const std::string emit = Op("GroupNonUniformIAdd", U32("5"), "", group);
    CheckMakes(emit, 'u', {sum}, "GroupNonUniformIAdd", group);
    CheckMakes(count(group, U32("[13, 0, 0, 0]")), 'u', {bits}, "GroupNonUniformBallotBitCount", group);
    const auto program = ShaderProgram::FromBytes(Apply(Uses(Named(emit), 'u'), Wide(), group).output_bytes);
    const Instruction* made = FindLast(*program, FindInstructionInfo("GroupNonUniformIAdd")->opcode);
    Check(made->operands.size() == 3 && program->ConstantValue({made->operands[0]}) == 3.0 && made->operands[1] == word, std::string(group) + " has the Subgroup scope and its GroupOperation");
  }
  for (const char* direction : {"0", "1", "2"}) {
    const auto program = ShaderProgram::FromBytes(Apply(Uses(Named(Op("GroupNonUniformQuadSwap", "{capture: color}, " + Any(direction))), 'f'), Wide(), "a swap").output_bytes);
    const Instruction* made = FindLast(*program, FindInstructionInfo("GroupNonUniformQuadSwap")->opcode);
    Check(program->ConstantValue({made->operands[0]}) == 3.0 && program->ConstantValue({made->operands[2]}) == std::stod(direction), "a quad swap has the Subgroup scope and its direction");
  }
  // The recipes in the docs that need several instructions.
  CheckMakes(count("reduce", Op("GroupNonUniformBallot", Bool("1"))), 'u', {4}, "GroupNonUniformBallotBitCount", "WaveAllBitCount");
  CheckMakes(count("exclusive_scan", Op("BitwiseAnd", Op("GroupNonUniformBallot", Bool("1")) + ", " + U32("[14, 0, 0, 0]"))), 'u', {1}, "GroupNonUniformBallotBitCount", "WaveMultiPrefixBitCount");
  const auto either = [](const std::string& value, const std::string& direction) { return Op("LogicalOr", value + ", " + Op("GroupNonUniformQuadSwap", value + ", " + Any(direction))); };
  CheckMakes(either(either(Bool("1"), "0"), "1"), 'b', {1}, "LogicalOr", "QuadAny");

  // The index of a broadcast must be a constant before SPIR-V 1.5, that of a
  // shuffle never has to be.
  const std::string index = Op("ConvertFToU", "{capture: color, components: x}", "U32");
  for (const std::string op : {"GroupNonUniformBroadcast", "GroupNonUniformQuadBroadcast"}) {
    const std::string rule = Uses(Named(Op(op, "{capture: color}, " + index)), 'f');
    Apply(rule, Wide(SPV_ENV_UNIVERSAL_1_5), op + " with a calculated index");
    CheckError(rule, Wide(SPV_ENV_UNIVERSAL_1_4), "can't emit '" + op + "': operand 1 isn't a constant, which it has to be before SPIR-V 1.5");
  }
  Apply(Uses(Named(Op("GroupNonUniformShuffle", "{capture: color}, " + index)), 'f'), Wide(SPV_ENV_UNIVERSAL_1_3), "a shuffle with a calculated index");
  CheckError(Uses(Named(Op("GroupNonUniformQuadSwap", "{capture: color}, " + index)), 'f'), Wide(SPV_ENV_UNIVERSAL_1_6), "can't emit 'GroupNonUniformQuadSwap': operand 1 isn't a constant");
  // A component of the shader's OpConstantNull vector has no scalar constant.
  // One is added where the instruction needs a constant index.
  const std::string zeros = Module(Color("%bits = OpBitcast %uvec4 %color\n%sum = OpIAdd %uvec4 %bits %zeros\n%all = OpBitcast %vec4 %sum\nOpStore %out %all\n"), "%uint = OpTypeInt 32 0\n%uvec4 = OpTypeVector %uint 4\n%zeros = OpConstantNull %uvec4\n");
  for (const std::string op : {"GroupNonUniformQuadSwap", "GroupNonUniformBroadcast", "GroupNonUniformQuadBroadcast"}) {
    for (const spv_target_env version : {SPV_ENV_UNIVERSAL_1_3, SPV_ENV_UNIVERSAL_1_6}) {
      const std::string recipe = Steps(OwnRule("opcode: IAdd, capture: sum, operands: [{capture: bits}, {opcode: constant, capture: zeros}]", "opcode: " + op + ", operands: [{capture: bits}, {capture: zeros, components: y}], replace_captured: sum"));
      const auto program = ShaderProgram::FromBytes(Apply(recipe, Assemble(zeros, version), op + " with a part of a constant").output_bytes);
      const Instruction* made = FindLast(*program, FindInstructionInfo(op)->opcode);
      const bool is_constant = op == "GroupNonUniformQuadSwap" || version == SPV_ENV_UNIVERSAL_1_3;
      Check(program->ConstantValue(program->Trace({made->operands[2]})) == 0.0 && (program->FindDefinition(made->operands[2]) < program->FirstFunction()) == is_constant, op + " reads the index 0, as a constant where one is required");
    }
  }

  const auto fails = [](const std::string& entry, const std::string& message, char result = 'f') { CheckError(Uses(Named(entry), result), Wide(), message); };
  fails(Op("GroupNonUniformQuadSwap", F32("1") + ", " + Any("3")), "can't emit 'GroupNonUniformQuadSwap': operand 1 is 3, not 0 to 2");
  fails(Op("GroupNonUniformQuadBroadcast", F32("1") + ", " + Any("4")), "can't emit 'GroupNonUniformQuadBroadcast': operand 1 is 4, not 0 to 3");
  fails(Op("GroupNonUniformBroadcast", F32("1") + ", " + I32("1")), "can't emit 'GroupNonUniformBroadcast': operand 1 has the wrong type");
  fails(Op("GroupNonUniformBroadcast", F32("1") + ", " + Any("[1, 2]")), "can't emit 'GroupNonUniformBroadcast': operand 1 has 2 components, not one");
  fails(Op("GroupNonUniformAll", Bool("[1, 1]")), "can't emit 'GroupNonUniformAll': its operands have 2 components, not 1", 'b');
  fails(Op("GroupNonUniformUMin", I32("1"), "", "reduce"), "can't emit 'GroupNonUniformUMin': operand 0 has the wrong type", 'i');
  fails(Op("GroupNonUniformBallotBitCount", U32("1"), "", "reduce"), "can't emit 'GroupNonUniformBallotBitCount': its operands have 1 components, not 4", 'u');
  fails(Op("GroupNonUniformFAdd", F32("1")), "'GroupNonUniformFAdd' needs a group_operation");
  fails(Op("GroupNonUniformBroadcastFirst", F32("1"), "", "reduce"), "'GroupNonUniformBroadcastFirst' has no group_operation");
  fails(Op("saturate", F32("1"), "", "reduce"), "'saturate' has no group_operation");
  fails("{constant: 1, component_type: F32, group_operation: reduce}", "only an opcode can have a group_operation");
  CheckError(Rule("      match: {opcode: FAdd, group_operation: reduce}\n"), Wide(), "'FAdd' has no group_operation");
  CheckError(Rule("      match: {opcode: FAdd, operands: [{opcode: constant, group_operation: reduce}]}\n"), Wide(), "'constant' has no group_operation");
  CheckError(Rule("      match: {opcode: FAdd, operands: [{capture: a, group_operation: reduce}]}\n"), Wide(), "only an opcode can have a group_operation");
  CheckError(Rule("      match: {opcode: GroupNonUniformFAdd, operands: [{}, {}, {}]}\n"), Wide(), "'GroupNonUniformFAdd' has 2 operands that can be matched, not 3");
  for (const Case& test : Cases()) {
    if (test.op.starts_with("GroupNonUniform")) CheckError(Uses(Named(Op(test.op, Join(test.operands), "", test.group)), test.result), Wide(SPV_ENV_UNIVERSAL_1_0), "can't emit '" + test.op + "': it needs SPIR-V 1.3, the module has 1.0");
  }

  // A component-wise instruction has the flag kEach, so that a pattern can
  // follow one component through it.
  for (const Case& test : Cases()) {
    const bool whole = std::ranges::contains(std::array{"Elect", "All", "Any", "AllEqual", "Ballot", "BallotBitCount"}, test.op.substr(std::min<size_t>(test.op.size(), 15)));
    if (test.op.starts_with("GroupNonUniform")) Check(FindInstructionInfo(test.op)->Is(InstructionInfo::kEach) != whole, test.op + (whole ? " is not component-wise" : " is component-wise"));
  }

  using Names = std::vector<std::string>;
  const std::pair<std::string, std::string> capabilities[] = {{"Elect", ""}, {"All", "Vote"}, {"Any", "Vote"}, {"AllEqual", "Vote"}, {"Broadcast", "Ballot"}, {"BroadcastFirst", "Ballot"}, {"Ballot", "Ballot"}, {"BallotBitCount", "Ballot"}, {"Shuffle", "Shuffle"}, {"QuadBroadcast", "Quad"}, {"QuadSwap", "Quad"}};
  for (const Case& test : Cases()) {
    if (!test.op.starts_with("GroupNonUniform")) continue;
    const auto* const found = std::ranges::find(capabilities, test.op.substr(15), &std::pair<std::string, std::string>::first);
    const std::string wanted = "GroupNonUniform" + (found == std::end(capabilities) ? "Arithmetic" : found->second);
    const RecipeReport report = Apply(Uses(Named(Op(test.op, Join(test.operands), "", test.group)), test.result), Wide(), test.op);
    Check(report.added_capabilities == Names{wanted} && report.added_extensions.empty(), test.op + " adds only the capability " + wanted);
  }
}

/// @brief Matches in a module that has the same instruction with every group
/// operation and direction.
void TestGroupPatterns() {
  const std::string body = R"(%input = OpLoad %vec4 %in
%scaled = OpFMul %vec4 %input %two4
%all = OpGroupNonUniformFAdd %vec4 %u3 Reduce %scaled
%with = OpGroupNonUniformFAdd %vec4 %u3 InclusiveScan %scaled
%before = OpGroupNonUniformFAdd %vec4 %u3 ExclusiveScan %scaled
%across_x = OpGroupNonUniformQuadSwap %vec4 %u3 %all %u0
%across_y = OpGroupNonUniformQuadSwap %vec4 %u3 %with %u1
%diagonal = OpGroupNonUniformQuadSwap %vec4 %u3 %before %u2
%sum = OpFAdd %vec4 %across_x %across_y
%color = OpFAdd %vec4 %sum %diagonal
OpStore %out %color
)";
  std::string text = Module(body, "%uint = OpTypeInt 32 0\n%u0 = OpConstant %uint 0\n%u1 = OpConstant %uint 1\n%u2 = OpConstant %uint 2\n%u3 = OpConstant %uint 3\n%two4 = OpConstantComposite %vec4 %f2 %f2 %f2 %f2\n");
  for (const char* capability : {"GroupNonUniformArithmetic", "GroupNonUniformQuad"}) text = WithCapability(std::move(text), capability);
  const Bytes module = Assemble(text, SPV_ENV_UNIVERSAL_1_3);
  CheckValid(module, "a module with groups");
  const auto rule = [](const std::string& pattern) { return Rule("      match: " + pattern + "\n"); };
  const std::string scaled = "{opcode: FMul, operands: [{capture: color}, {constant: 2}]}";
  Apply(rule("{opcode: GroupNonUniformFAdd, operands: [" + scaled + "]}"), module, "any group operation", 3);
  Apply(rule("{opcode: GroupNonUniformQuadSwap, operands: [{}, {opcode: constant}]}"), module, "any direction", 3);
  Apply(rule("{opcode: GroupNonUniformQuadSwap, operands: [{}, {constant: 3}]}"), module, "no direction", 0);
  // When only one component of the result is used, the captured operand is that
  // component too.
  const std::string one = Replaced(text, "OpStore %out %color\n", "%x = OpCompositeExtract %float %all 0\n%half_x = OpFMul %float %x %half\n%changed = OpCompositeInsert %vec4 %half_x %color 0\nOpStore %out %changed\n");
  Apply(Rule("      match: {opcode: FMul, capture: half, operands: [{opcode: GroupNonUniformFAdd, operands: [{capture: value}]}, {constant: 0.5}]}\n      emit:\n        - {opcode: FMul, operands: [{capture: value}, {constant: 2}], replace_captured: half}\n"), Assemble(one, SPV_ENV_UNIVERSAL_1_3), "one component of a group's value");
  // Each group operation feeds a swap with a different direction. The color is
  // 2 * (4 + 3 + 2) times the input.
  const std::tuple<std::string, int, double> operations[] = {{"reduce", 0, 4.0}, {"inclusive_scan", 1, 3.0}, {"exclusive_scan", 2, 2.0}};
  for (const auto& [group, direction, share] : operations) {
    const std::string reduction = "{opcode: GroupNonUniformFAdd, group_operation: " + group + ", operands: [" + scaled + "]}";
    Apply(rule(reduction), module, group);
    for (int other = 0; other < 3; ++other) {
      Apply(rule(std::format("{{opcode: GroupNonUniformQuadSwap, operands: [{}, {{constant: {}}}]}}", reduction, other)), module, group + " in a swap", other == direction ? 1 : 0);
    }
    const RecipeReport report = Apply(Rule("      match: {opcode: GroupNonUniformFAdd, capture: made, group_operation: " + group + ", operands: [{capture: value}]}\n      emit:\n        - {opcode: FMul, operands: [{capture: value}, {constant: 0}], replace_captured: made}\n"), module, group + " is replaced");
    CheckPixels(module, report.output_bytes, group + " is replaced", [&](std::vector<double> pixel, const auto&) {
      for (size_t i = 0; i < 4; ++i) pixel[i] *= (9.0 - share) / 9.0;
      return pixel;
    });
    const auto program = ShaderProgram::FromBytes(report.output_bytes);
    Check(std::ranges::count(program->Instructions(), FindInstructionInfo("GroupNonUniformFAdd")->opcode, &Instruction::opcode) == 2, group + " is removed when nothing uses it");
  }
}

void TestErrors() {
  const Bytes module = Wide();
  const auto fails = [&](const std::string& entry, const std::string& message, char result = 'f') { CheckError(Uses(Named(entry), result), module, message); };
  fails(Op("Any", Bool("1")), "can't emit 'Any': its operands have one component, not a vector's", 'b');
  fails(Op("GLSL.Cross", F32("[1, 2]") + ", " + Any("1")), "can't emit 'GLSL.Cross': its operands have 2 components, not 3");
  fails(Op("GLSL.PackHalf2x16", F32("1")), "can't emit 'GLSL.PackHalf2x16': its operands have 1 components, not 2", 'u');
  fails(Op("GLSL.Refract", F32("[1, 2]") + ", " + F32("[1, 2]") + ", " + Any("[1, 2]")), "can't emit 'GLSL.Refract': operand 2 has 2 components, not one");
  fails(Op("BitFieldUExtract", U32("1") + ", " + U32("[1, 2]") + ", " + Any("1")), "can't emit 'BitFieldUExtract': operand 1 has 2 components, not one", 'u');
  fails(Op("BitFieldUExtract", U32("1") + ", " + F32("1") + ", " + Any("1")), "can't emit 'BitFieldUExtract': operand 1 has the wrong type", 'u');
  fails(Op("GLSL.Refract", Any("[1, 2]") + ", " + Any("[1, 2]") + ", " + I32("1")), "can't emit 'GLSL.Refract': operand 0 has the wrong type");
  fails(Op("IAddCarry", U32("[1, 2]") + ", " + Any("1")), "can't emit 'IAddCarry': it has two results, so its operands have one component", 'u');
  fails(Op("IAddCarry", I32("1") + ", " + Any("1")), "can't emit 'IAddCarry': operand 0 has the wrong type", 'u');
  fails(Op("DPdx", F64("1")), "can't emit 'DPdx': it only works with 32 bit numbers");
  fails(Op("BitCount", Typed("1", "U64")), "can't emit 'BitCount': it only works with 32 bit numbers", 'u');
  fails(Op("GLSL.Asinh", F64("1")), "can't emit 'GLSL.Asinh': it doesn't work with 64 bit numbers");
  fails(Op("SConvert", U32("1"), "I32"), "can't emit 'SConvert': its type has the same size", 'i');
  fails(Op("UConvert", U32("1"), "I16"), "can't emit 'UConvert': its type doesn't fit", 'u');
  fails(Op("UConvert", U32("1")), "'UConvert' needs a result_component_type", 'u');
  fails(Op("GLSL.PackHalf2x16", F32("[1, 2]"), "U32"), "'GLSL.PackHalf2x16' has the type of its operands", 'u');
  fails(Op("udiv", I32("1") + ", " + Any("1")), "can't emit 'udiv': operand 0 has the wrong type", 'u');
  fails(Op("udiv", U32("1")), "'udiv' has 2 operands, not 1", 'u');
  fails(Op("GroupNonUniformInverseBallot", U32("[1, 0, 0, 0]")), "'GroupNonUniformInverseBallot' can't be emitted", 'b');

  const Bytes narrow = Assemble(Module(Color("OpStore %out %color\n")));
  CheckError(Uses(Named(Op("FConvert", F32("1"), "F16")), 'd'), narrow, "can't emit 'FConvert': the module doesn't have the type");
  CheckError(Uses(Named(Op("GLSL.PackDouble2x32", U32("[1, 2]"))), 'd'), narrow, "can't emit 'GLSL.PackDouble2x32': the module doesn't have the type");

  const std::string vertex = Replaced(Replaced(Module(Color("OpStore %out %color\n")), "Fragment", "Vertex"), "OpExecutionMode %main OriginUpperLeft\n", "");
  CheckError(Uses(Named(Op("DPdx", "{capture: color}")), 'f'), Assemble(vertex), "can't emit 'DPdx': only a pixel shader has derivatives");
}

/// @brief Checks a rule on the clamped output color in modules from compilers.
void TestCompilers(const std::filesystem::path& folder) {
  const std::string rule = Rule(
      "      match: {opcode: saturate, capture: clamped, operands: [{capture: color}], feeds: {output: 0, components: x}}\n      emit:\n"
      "        - {name: packed, opcode: GLSL.PackHalf2x16, operands: [{opcode: CompositeConstruct, operands: [{capture: clamped, components: x}, {opcode: DPdxFine, operands: [{capture: clamped, components: x}]}]}]}\n"
      "        - {opcode: GLSL.UnpackHalf2x16, operands: [{capture: packed}], components: x, replace_captured: clamped}\n",
      "first");
  for (const std::string name : {"dxc_1", "glslang_1", "dxvk2_1", "dxvk3_1"}) {
    const Bytes module = Assemble(ReadText(folder / (name + ".spvasm")), name == "dxvk3_1" ? SPV_ENV_UNIVERSAL_1_6 : SPV_ENV_UNIVERSAL_1_3);
    CheckValid(module, name);
    const RecipeReport report = Apply(rule, module, name);
    Check(report.modified, name + ": the module is modified");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_arithmetic_test <folder of the test modules>\n";
    return 1;
  }
  const std::filesystem::path folder(argv[1]);
  TestCases();
  TestCoverage(folder / "../../../docs");
  TestMeaningOfD3d();
  TestPixels();
  TestPairs();
  TestExtract();
  TestSmallNumbers();
  TestCapabilities();
  TestGroups();
  TestGroupPatterns();
  TestErrors();
  TestCompilers(folder);
  if (failures == 0) std::cout << "spirv_arithmetic_test passed\n";
  return failures == 0 ? 0 : 1;
}
