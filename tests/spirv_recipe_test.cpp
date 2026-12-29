// End-to-end test for dxp::spirv::Recipe: matching, emission, steps, added resources,
// declared functions, calls and errors.
//
// The modules come from DXC, glslang and DXVK, or are small ones written for one case.
// Each result is validated and interpreted for a few pixels to compare what it draws.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

// ── Recipes ─────────────────────────────────────────────────────────────────

const std::string kUnclampRule = R"(      match: {opcode: saturate, capture: clamped, operands: [{capture: color}], feeds: {output: 0, components: xyz}}
      emit: [{capture: color, replace_captured: clamped}]
)";
const std::string kUnclamp = Rule(kUnclampRule);

// The expected pixel of kUnclamp: RGB of the first output without clamps, the rest
// unchanged.
std::vector<double> UnclampedRgb(const std::vector<double>& old, const std::vector<double>& unclamped) {
  std::vector<double> wanted = old;
  std::copy_n(unclamped.begin(), 3, wanted.begin());
  return wanted;
}

void CheckUnclamped(const std::string& text, const std::string& what, uint32_t matches = 1, const std::string& recipe = kUnclamp) {
  const Bytes module = Assemble(text);
  CheckValid(module, what);
  const RecipeReport report = Apply(recipe, module, what, matches);
  if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, what, UnclampedRgb);
}

const std::string kWhole = Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %out %clamped
)"));

// ── The output rule ─────────────────────────────────────────────────────────

void CheckCompilers(const std::filesystem::path& folder) {
  struct Case {
    const char* file;
    uint32_t matches;
  };
  // DXVK's modules clamp each component separately, so the rule matches three times.
  // Case 2 of clamps.hlsl clamps alpha too, which does not feed the rule's components.
  for (const Case& it : {Case{"dxc_1", 1}, Case{"dxc_2", 1}, Case{"dxc_3", 1}, Case{"glslang_1", 1}, Case{"glslang_2", 1}, Case{"glslang_3", 1}, Case{"dxvk3_1", 3},
                         Case{"dxvk3_2", 3}, Case{"dxvk3_3", 3}}) {
    const std::string text = ReadText(folder / (std::string(it.file) + ".spvasm"));
    const char minor = text[text.find("Version: 1.") + 11];
    const Bytes module = Assemble(text, minor == '6' ? SPV_ENV_UNIVERSAL_1_6 : minor == '0' ? SPV_ENV_UNIVERSAL_1_0
                                                                                            : SPV_ENV_UNIVERSAL_1_3);
    const RecipeReport report = Apply(kUnclamp, module, it.file, it.matches);
    if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, it.file, UnclampedRgb);
  }
}

void CheckFlows() {
  CheckUnclamped(kWhole, "a clamp of the whole vector, alpha stays clamped");
  CheckUnclamped(Module(Color(R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%clamped = OpExtInst %vec3 %glsl NClamp %rgb %zero3 %one3
%w = OpCompositeExtract %float %color 3
%all = OpCompositeConstruct %vec4 %clamped %w
OpStore %out %all
)")),
                 "a clamp of RGB");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %out %clamped
%doubled = OpFMul %vec4 %clamped %color
OpStore %out1 %doubled
)")),
                 "a clamp with another use, which stays clamped");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%swizzled = OpVectorShuffle %vec4 %clamped %clamped 2 3 1 0
OpStore %out %swizzled
)")),
                 "a swizzled clamp");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%x = OpCompositeExtract %float %clamped 0
%w = OpCompositeExtract %float %clamped 3
%green = OpAccessChain %out_float %out %n1
OpStore %out %color
OpStore %green %x
%alpha = OpAccessChain %out_float %out %n3
OpStore %alpha %w
)")),
                 "an output that is written in parts");
  const std::string condition = "%x = OpCompositeExtract %float %input 0\n%condition = OpFOrdGreaterThan %bool %x %half\n";
  CheckUnclamped(Module(Color(condition + R"(OpSelectionMerge %end None
OpBranchConditional %condition %then %else
%then = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpBranch %end
%else = OpLabel
%other = OpFMul %vec4 %color %color
OpBranch %end
%end = OpLabel
%merged = OpPhi %vec4 %clamped %then %other %else
OpStore %out %merged
OpStore %out1 %merged
)")),
                 "a clamp in one branch, merged by a phi");
  CheckUnclamped(Module(Color(condition + R"(OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%y = OpCompositeExtract %float %input 1
%inner_condition = OpFOrdGreaterThan %bool %y %half
OpSelectionMerge %inner_end None
OpBranchConditional %inner_condition %inner %inner_end
%inner = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpBranch %inner_end
%inner_end = OpLabel
%inner_merged = OpPhi %vec4 %input %then %clamped %inner
OpBranch %end
%end = OpLabel
%merged = OpPhi %vec4 %color %entry %inner_merged %inner_end
OpStore %out %merged
)")),
                 "a clamp in a nested branch");
  CheckUnclamped(Module("%value = OpVariable %local Function\n" + Color(condition + R"(OpStore %value %color
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %value %clamped
%green = OpAccessChain %local_float %value %n1
OpStore %green %half
OpBranch %end
%end = OpLabel
%merged = OpLoad %vec4 %value
OpStore %out %merged
OpStore %out1 %merged
)")),
                 "a clamp in one branch, merged by a variable");
  // Each of the two iterations adds the input to the clamped value of the previous one.
  // With `feeds`, only the value that reaches the output is unclamped: the next
  // iteration still gets the clamped one.
  const auto check_loop = [](const std::string& text, const std::string& what) {
    const Bytes module = Assemble(text);
    CheckValid(module, what);
    CheckPixels(module, Apply(kUnclamp, module, what).output_bytes, what, [](const std::vector<double>& old, const std::vector<double>& unclamped) {
      std::vector<double> wanted = old;
      for (size_t i = 0; i < 3; ++i) {
        const double input = unclamped[i] / 4;  // The color is input * 2, and each iteration adds the input.
        wanted[i] = std::clamp(input * 3, 0.0, 1.0) + input;
      }
      return wanted;
    });
    const std::string all = Rule("      match: {opcode: saturate, capture: clamped, operands: [{capture: color}]}\n      emit: [{capture: color, replace_captured: clamped}]\n");
    CheckPixels(module, Apply(all, module, what + ", all uses").output_bytes, what + ", all uses", [](const auto&, const auto& unclamped) { return unclamped; });
  };
  check_loop(Module(Color(R"(OpBranch %head
%head = OpLabel
%count = OpPhi %float %f0 %entry %count1 %next
%value = OpPhi %vec4 %color %entry %clamped %next
OpLoopMerge %end %next None
OpBranch %test
%test = OpLabel
%more = OpFOrdLessThan %bool %count %f2
OpBranchConditional %more %body %end
%body = OpLabel
%bigger = OpFAdd %vec4 %value %input
%clamped = OpExtInst %vec4 %glsl FClamp %bigger %zero4 %one4
OpBranch %next
%next = OpLabel
%count1 = OpFAdd %float %count %f1
OpBranch %head
%end = OpLabel
OpStore %out %value
)")),
             "a clamp in a loop, carried by a phi");
  check_loop(Module("%value = OpVariable %local Function\n%count = OpVariable %local_float Function\n" + Color(R"(OpStore %value %color
OpStore %count %f0
OpBranch %head
%head = OpLabel
OpLoopMerge %end %next None
OpBranch %test
%test = OpLabel
%n = OpLoad %float %count
%more = OpFOrdLessThan %bool %n %f2
OpBranchConditional %more %body %end
%body = OpLabel
%previous = OpLoad %vec4 %value
%bigger = OpFAdd %vec4 %previous %input
%clamped = OpExtInst %vec4 %glsl FClamp %bigger %zero4 %one4
OpStore %value %clamped
OpBranch %next
%next = OpLabel
%n1f = OpFAdd %float %n %f1
OpStore %count %n1f
OpBranch %head
%end = OpLabel
%last = OpLoad %vec4 %value
OpStore %out %last
)")),
             "a clamp in a loop, carried by a variable");
  const std::string array = Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
)");
  CheckUnclamped(Module(array + "%both = OpCompositeConstruct %targets %clamped %clamped\nOpStore %out %both\n", "", "%targets"), "the first element of an array of outputs");
  CheckUnclamped(Module(array + "%first = OpAccessChain %out_vec4 %out %n0\nOpStore %first %clamped\n%second = OpAccessChain %out_vec4 %out %n1\nOpStore %second %clamped\n", "", "%targets"),
                 "the first element of an array of outputs, stored separately");

  const auto unchanged = [](const std::string& text, const std::string& what) { Apply(kUnclamp, Assemble(text), what, 0); };
  unchanged(Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out1 %clamped\n")), "a clamp that feeds another output");
  unchanged(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%more = OpFAdd %vec4 %clamped %color
OpStore %out %more
)")),
            "a clamp before another calculation");
  unchanged(Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %color\nOpStore %out %clamped\n")), "a clamp to other bounds");
  unchanged(Module(Color("%most = OpCompositeConstruct %vec4 %f1 %f2 %f1 %f1\n%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %most\nOpStore %out %clamped\n")), "a clamp with another upper bound for one component");
  const std::string second = Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %color\nOpStore %out1 %clamped\n"));
  unchanged(Replaced(second, "OpDecorate %out1 Location 4", "OpDecorate %out Index 0\nOpDecorate %out1 Location 0\nOpDecorate %out1 Index 1"), "the second source of dual-source blending");
  const std::string alpha = Module(Color("%w = OpCompositeExtract %float %color 3\n%clamped = OpExtInst %float %glsl FClamp %w %f0 %f1\nOpStore %out %clamped\n"), "", "%float");
  unchanged(Replaced(alpha, "OpDecorate %out Location 0", "OpDecorate %out Location 0\nOpDecorate %out Component 3"), "an output that is only alpha");
  std::string vertex = kWhole;
  vertex.replace(vertex.find("Fragment"), 8, "Vertex");
  vertex.erase(vertex.find("OpExecutionMode"), vertex.find("OpDecorate") - vertex.find("OpExecutionMode"));
  unchanged(vertex, "a vertex shader");

  // Only the component that `feeds` names is unclamped.
  std::string green = kUnclamp;
  green.replace(green.find("xyz"), 3, "y");
  const Bytes whole = Assemble(kWhole);
  CheckPixels(whole, Apply(green, whole, "one component").output_bytes, "one component", [](const auto& old, const auto& unclamped) {
    std::vector<double> wanted = old;
    wanted[1] = unclamped[1];
    return wanted;
  });
}

// ── Matching ────────────────────────────────────────────────────────────────

void CheckMatching() {
  // Alpha has another definition. With `feeds`, only the named components have to
  // match.
  CheckUnclamped(Module(Color(R"(%product = OpFMul %vec4 %color %color
%mixed = OpVectorShuffle %vec4 %product %color 0 1 2 7
%clamped = OpExtInst %vec4 %glsl FClamp %mixed %zero4 %one4
OpStore %out %clamped
)")),
                 "components with different definitions", 1, Replaced(kUnclamp, "[{capture: color}], feeds", "[{opcode: FMul, capture: color}], feeds"));
  const auto count = [](const std::string& match, const std::string& body, uint32_t matches, const std::string& what, const PatchOptions& options = {}) {
    const Bytes module = Assemble(Module(Color(body)));
    CheckValid(module, what);
    Apply(Rule("      match: " + match + "\n"), module, what, matches, options);
  };
  count("{opcode: saturate, operands: [{opcode: FAdd}]}", "%a = OpExtInst %vec4 %glsl FMax %zero4 %color\n%b = OpExtInst %vec4 %glsl FMin %one4 %a\nOpStore %out %b\n", 1, "min(1, max(0, x)) is a saturate");
  count("{opcode: saturate, operands: [{opcode: FAdd}]}", "%a = OpExtInst %vec4 %glsl NMin %color %one4\n%b = OpExtInst %vec4 %glsl NMax %a %zero4\nOpStore %out %b\n", 1, "max(min(x, 1), 0) is a saturate");
  count("{opcode: saturate}", "%a = OpExtInst %vec4 %glsl FMax %color %one4\n%b = OpExtInst %vec4 %glsl FMin %a %zero4\nOpStore %out %b\n", 0, "min(max(x, 1), 0) isn't a saturate");
  count("{opcode: saturate}", "%a = OpExtInst %vec4 %glsl FMax %color %input\n%b = OpExtInst %vec4 %glsl FMin %a %one4\nOpStore %out %b\n", 0, "min(max(x, y), 1) isn't a saturate");
  const std::string sum = "%product = OpFMul %vec4 %color %input\n%sum = OpFAdd %vec4 %input %product\nOpStore %out %sum\n";
  count("{opcode: mad, operands: [{opcode: FAdd}, {opcode: Load}, {opcode: Load}]}", sum, 1, "a + b * c is a mad");
  count("{opcode: mad, operands: [{opcode: Load, capture: x}, {opcode: FAdd}, {match_capture: x}]}", sum, 1, "the factors of a mad are commutative");
  count("{opcode: mad, operands: [{opcode: Load}, {opcode: Load}]}", sum, 0, "both factors of a mad have to match");
  count("{opcode: mad, operands: [{opcode: Load}, {opcode: FAdd}]}", "%sum = OpExtInst %vec4 %glsl Fma %color %input %one4\nOpStore %out %sum\n", 1, "Fma is a mad");
  const std::string scaled = "%scaled = OpVectorTimesScalar %vec4 %color %half\nOpStore %out %scaled\n";
  count("{opcode: FMul, operands: [{constant: 0.5}, {opcode: FAdd}]}", scaled, 1, "a vector times a scalar is an FMul");
  count("{opcode: FMul, operands: [{constant: 0.5}, {constant: 0.5}]}", scaled, 0, "a constant pattern matches only the constant operand");
  count("{opcode: VectorTimesScalar, operands: [{opcode: FAdd}, {opcode: constant}]}", scaled, 1, "`opcode: constant` matches any constant");
  count("{opcode: FSub, operands: [{opcode: FAdd}, {opcode: Load}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 1, "the operands of a difference in order");
  count("{opcode: FSub, operands: [{opcode: Load}, {opcode: FAdd}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 0, "the operands of a difference aren't commutative");
  count("{opcode: FSub, operands: [{opcode: constant}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 0, "a calculated value isn't a constant");
  count("{opcode: FMul, operands: [{}, {constant: 0.1}]}", "%scaled = OpVectorTimesScalar %vec4 %color %tenth\nOpStore %out %scaled\n", 1, "a constant that a float can't represent exactly");
  count("{opcode: saturate}", "OpStore %out %color\nOpReturn\n%dead = OpLabel\n%a = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %a\n", 0, "unreachable code");
  count("{opcode: FMul, operands: [{capture: x}, {match_capture: x}]}", "%square = OpFMul %vec4 %color %color\n%product = OpFMul %vec4 %color %input\n%all = OpFAdd %vec4 %square %product\nOpStore %out %all\n", 1,
        "a square");
  // The square is scalarized: each component is extracted and multiplied by itself.
  count("{opcode: FDiv, operands: [{opcode: FMul, operands: [{capture: x}, {match_capture: x}]}, {constant: [1, 2]}]}",
        R"(%x = OpCompositeExtract %float %color 0
%y = OpCompositeExtract %float %color 1
%xx = OpFMul %float %x %x
%yy = OpFMul %float %y %y
%squares = OpCompositeConstruct %vec2 %xx %yy
%divisor = OpCompositeConstruct %vec2 %f1 %f2
%quotient = OpFDiv %vec2 %squares %divisor
%all = OpCompositeConstruct %vec4 %quotient %f0 %f0
OpStore %out %all
)",
        1, "a scalarized vector, and a constant for each component");
  const std::string dot = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%weights = OpCompositeConstruct %vec3 %half %f1 %f2
%y = OpDot %float %weights %rgb
%all = OpVectorTimesScalar %vec4 %color %y
OpStore %out %all
)";
  count("{opcode: Dot, operands: [{opcode: FAdd, capture: rgb}, {constant: [0.5, 1, 2]}]}", dot, 1, "a dot product with its weights");
  count("{opcode: Dot, operands: [{opcode: FAdd}, {constant: [0.5, 1, 1]}]}", dot, 0, "a dot product with other weights");
  count("{opcode: Dot, operands: [{opcode: FAdd}, {constant: [0.5, 1]}]}", dot, 0, "a dot product with too few weights");
  count("{opcode: FMul, operands: [{opcode: FAdd, capture: color}, {opcode: Dot, operands: [{match_capture: color}]}]}", dot, 0, "a captured vec4 isn't the vec3 of its first components");
  count("{opcode: FMul, operands: [{opcode: FAdd}, {opcode: Dot, operands: [{opcode: FAdd, capture: rgb}, {}]}]}", dot, 1, "a dot product with a vector capture as a factor");
  const std::string dots = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%rgb2 = OpVectorShuffle %vec3 %input %input 0 1 2
%y = OpDot %float %rgb %one3
%y2 = OpDot %float %rgb2 %rgb
%both = OpCompositeConstruct %vec2 %y %y2
%quotient = OpFDiv %vec2 %both %both
%all = OpCompositeConstruct %vec4 %quotient %f0 %f0
OpStore %out %all
)";
  count("{opcode: FDiv, operands: [{opcode: Dot, operands: [{}]}]}", dots, 1, "a dot product for each component");
  count("{opcode: FDiv, operands: [{opcode: Dot, operands: [{capture: x}]}]}", dots, 0, "a captured vector that differs between components");
  const std::string halves = WithCapability(Module(Color(R"(%x = OpCompositeExtract %float %color 0
%small = OpFConvert %half_type %x
%scaled = OpFMul %half_type %small %half_tenth
%large = OpFConvert %float %scaled
%all = OpCompositeConstruct %vec4 %large %large %large %large
OpStore %out %all
)"),
                                                   "%half_type = OpTypeFloat 16\n%half_tenth = OpConstant %half_type 0.1\n"),
                                            "Float16");
  const Bytes halves_module = Assemble(halves);
  CheckValid(halves_module, "16 bit floats");
  Apply(Rule("      match: {opcode: FMul, operands: [{}, {constant: 0.1}]}\n"), halves_module, "a constant in 16 bits");
  // 25 nested additions of a value to itself. FAdd is commutative, so a pattern that
  // does not match has 2^25 operand orders to try. The matcher must give up.
  std::string doubled = "%s0 = OpFAdd %vec4 %color %color\n";
  std::string pattern = "{constant: 7}";
  for (int i = 1; i <= 25; ++i) {
    doubled += std::format("%s{} = OpFAdd %vec4 %s{} %s{}\n", i, i - 1, i - 1);
    pattern = "{opcode: FAdd, operands: [" + pattern + "]}";
  }
  CheckError(Rule("      match: " + pattern + "\n"), Assemble(Module(Color(doubled + "OpStore %out %s25\n"))), "too many ways to match");

  PatchOptions options;
  options.SetEnv("factor", 0.5);
  count("{opcode: FMul, operands: [{constant: factor}]}", scaled, 1, "a constant of the env", options);
  options.SetEnv("factor", 0.25);
  count("{opcode: FMul, operands: [{constant: factor}]}", scaled, 0, "another constant of the env", options);
  count("{opcode: Load, capture: x}", "OpStore %out %color\n", 1, "a load of an input");
  count("{opcode: Store}", "OpStore %out %color\n", 1, "an instruction without a value");

  const std::string clamps = R"(%a = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%b = OpExtInst %vec4 %glsl FClamp %input %zero4 %one4
%c = OpFAdd %vec4 %a %b
OpStore %out %c
)";
  const Bytes two = Assemble(Module(Color(clamps)));
  const std::string all = "      match: {opcode: saturate, capture: clamped, operands: [{capture: color}]}\n      emit: [{capture: color, replace_captured: clamped}]\n";
  const auto clamped = [](const Bytes& module) {
    return std::ranges::count(ShaderProgram::FromBytes(module)->Instructions(), dxp::spirv::kGlsl | GLSLstd450FClamp, &dxp::spirv::Instruction::opcode);
  };
  Check(clamped(Apply(Rule(all), two, "both clamps", 2).output_bytes) == 0, "match_all should change both clamps");
  const Bytes first = Apply(Rule(all, "first"), two, "the first clamp").output_bytes;
  const Bytes last = Apply(Rule(all, "last"), two, "the last clamp").output_bytes;
  Check(clamped(first) == 1 && clamped(last) == 1 && first != last, "first and last should change a different clamp each");
}

// ── Emission ────────────────────────────────────────────────────────────────

void CheckEmission() {
  const std::string power = Module(Color(R"(%positive = OpExtInst %vec4 %glsl FAbs %color
%twos = OpCompositeConstruct %vec4 %f2 %f2 %f2 %f2
%power = OpExtInst %vec4 %glsl Pow %positive %twos
OpStore %out %power
)"));
  const auto apply = [](const std::string& text, const std::string& rule, const std::string& what, const auto& pixel, const PatchOptions& options = {}) {
    const Bytes module = Assemble(text);
    const RecipeReport report = Apply(Rule(rule), module, what, 1, options);
    if (!report.output_bytes.empty()) {
      CheckPixels(module, report.output_bytes, what, [&](std::vector<double> old, const auto&) {
        pixel(old);
        return old;
      });
    }
    return report;
  };
  const auto each = [](const auto& change) {
    return [change](std::vector<double>& pixel) { std::for_each_n(pixel.begin(), 4, [&](double& x) { x = static_cast<float>(change(x)); }); };
  };
  const std::string match = "      match: {opcode: GLSL.Pow, capture: power, operands: [{capture: x}, {constant: 2}]}\n";
  apply(power, match + "      emit: [{opcode: GLSL.Exp2, operands: [{opcode: FMul, operands: [{opcode: GLSL.Log2, operands: [{capture: x}]}, {constant: 4}]}], replace_captured: power}]\n", "x ^ 4 instead of x ^ 2",
        each([](double x) { return x * x; }));
  apply(power, match + "      emit: [{opcode: FAdd, operands: [{capture: power}, {constant: [0, 1, 2, 3]}], replace_captured: power}]\n", "an offset for each component",
        [](std::vector<double>& pixel) {
          for (int i = 0; i < 4; ++i) pixel[i] += i;
        });
  PatchOptions options;
  options.SetEnv("gain", 3.0);
  apply(power, match + "      emit: [{opcode: FMul, operands: [{constant: gain}, {capture: power}], replace_captured: power}]\n", "a factor of the env", each([](double x) { return x * 3.0; }), options);
  const auto count = [](const RecipeReport& report, uint32_t opcode) {
    return report.output_bytes.empty() ? -1 : std::ranges::count(ShaderProgram::FromBytes(report.output_bytes)->Instructions(), opcode, &dxp::spirv::Instruction::opcode);
  };
  const RecipeReport clamp = apply(power, match + "      emit: [{opcode: saturate, operands: [{capture: power}], replace_captured: power}]\n", "a new clamp", each([](double x) { return std::clamp(x, 0.0, 1.0); }));
  Check(count(clamp, dxp::spirv::kGlsl | GLSLstd450NClamp) == 1, "an emitted saturate should be an NClamp, which turns NaN into 0");
  const RecipeReport same = apply(power, match + "      emit: [{opcode: FAdd, operands: [{opcode: Bitcast, result_component_type: F32, operands: [{capture: power}]}, {constant: 1}], replace_captured: power}]\n", "a cast to the same type",
                                  each([](double x) { return x + 1.0; }));
  Check(count(same, SpvOpBitcast) == 0, "a Bitcast to the same type should not be emitted");
  apply(power, match + "      emit: [{opcode: mad, operands: [{capture: power}, {constant: 2}, {constant: 1}], replace_captured: power}]\n", "a new mad", each([](double x) { return (x * 2.0) + 1.0; }));
  apply(power, match + "      emit: [{constant: 0.5, component_type: F32, replace_captured: power}]\n", "a constant", each([](double) { return 0.5; }));
  apply(power, match + R"(      emit:
        - {name: big, opcode: FOrdGreaterThan, operands: [{capture: power}, {constant: 1}]}
        - {opcode: Select, operands: [{capture: big}, {constant: 1}, {capture: power}], replace_captured: power}
)",
        "a named comparison and a select", each([](double x) { return std::min(x, 1.0); }));
  apply(power, match + "      emit: [{opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: ConvertFToU, result_component_type: U32, operands: [{capture: power}]}], replace_captured: power}]\n", "a type that the module doesn't declare",
        each([](double x) { return std::trunc(x); }));
  apply(power, match + "      emit: [{opcode: Dot, operands: [{capture: power}, {constant: [1, 0, 1, 0]}], replace_captured: power}]\n", "a scalar result for all components", [](std::vector<double>& pixel) {
    const double sum = static_cast<float>(pixel[0] + pixel[2]);
    std::fill_n(pixel.begin(), 4, sum);
  });

  const auto compare = [](const std::string& recipe, const std::string& before, const std::string& after, const std::string& what) {
    const Bytes module = Assemble(Module(Color(before)));
    const Bytes wanted = Assemble(Module(Color(after)));
    CheckValid(module, what);
    const RecipeReport report = Apply(recipe, module, what);
    uint32_t seed = 0;
    if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, what, [&](const auto&, const auto&) { return Draw(wanted, ++seed); });
  };
  const std::string phis = R"(%x = OpCompositeExtract %float %input 0
%condition = OpFOrdGreaterThan %bool %x %half
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
OpBranch %end
%end = OpLabel
%a = OpPhi %vec4 %color %entry %input %then
%b = OpPhi %vec4 %input %entry %color %then
)";
  compare(Rule("      match: {opcode: Phi, capture: a}\n      emit: [{opcode: FAdd, operands: [{capture: a}, {constant: 1}], replace_captured: a}]\n", "first"), phis + "OpStore %out %a\nOpStore %out1 %b\n",
          phis + "%more = OpFAdd %vec4 %a %one4\nOpStore %out %more\nOpStore %out1 %b\n", "a replaced phi");
  // The factors only match in swapped order. The capture made while trying the first
  // order must be dropped.
  const std::string dots = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%rgb2 = OpVectorShuffle %vec3 %input %input 1 2 3
%rgb3 = OpVectorShuffle %vec3 %color %color 1 2 3
%y = OpDot %float %rgb %one3
%y2 = OpDot %float %rgb2 %rgb3
%product = OpFMul %float %y %y2
)";
  compare(Rule(R"(      match: {opcode: FMul, capture: product, operands: [{opcode: Dot, operands: [{capture: v}, {}]}, {opcode: Dot, operands: [{}, {constant: 1}]}]}
      emit: [{opcode: Dot, operands: [{capture: v}, {constant: 1}], replace_captured: product}]
)"),
          dots + "%all = OpCompositeConstruct %vec4 %product %product %product %product\nOpStore %out %all\n",
          dots + "%sum = OpDot %float %rgb2 %one3\n%all = OpCompositeConstruct %vec4 %sum %sum %sum %sum\nOpStore %out %all\n", "factors that only match in swapped order");
  // The first rule removes the last use of the captured value.
  const std::string squares = "%positive = OpExtInst %vec4 %glsl FAbs %color\n%square = OpFMul %vec4 %positive %positive\n%sum = OpFAdd %vec4 %square %one4\n";
  compare(Rule("      match: {opcode: FMul, capture: square, operands: [{opcode: GLSL.FAbs, capture: positive}]}\n      emit: [{constant: 0, component_type: F32, replace_captured: square}]\n") + "  - kind: apply_rule\n    name: again\n    rule:\n      match: {opcode: FAdd, capture: sum, operands: [{constant: 1}]}\n      emit: [{capture: positive, replace_captured: sum}]\n",
          squares + "OpStore %out %sum\n", squares + "OpStore %out %positive\n", "a captured value that lost its last use");

  // Replacing a captured operand of the matched instruction also changes its other
  // use.
  const std::string nested = Color(R"(%scaled = OpFMul %vec4 %color %color
%sum = OpFAdd %vec4 %scaled %one4
OpStore %out %sum
OpStore %out1 %scaled
)");
  std::string wanted = nested;
  wanted.replace(wanted.find("OpFMul"), std::string("OpFMul %vec4 %color %color").size(), "OpCopyObject %vec4 %color");
  const Bytes nested_module = Assemble(Module(nested));
  const Bytes wanted_module = Assemble(Module(wanted));
  const RecipeReport report = Apply(Rule(R"(      match: {opcode: FAdd, operands: [{opcode: FMul, capture: square, operands: [{capture: x}, {match_capture: x}]}, {constant: 1}]}
      emit: [{capture: x, replace_captured: square}]
)"),
                                    nested_module, "a nested value");
  uint32_t seed = 0;
  CheckPixels(nested_module, report.output_bytes, "a nested value", [&](const auto&, const auto&) { return Draw(wanted_module, ++seed); });
}

// ── Steps ───────────────────────────────────────────────────────────────────

const std::string kTwoRules = R"(version: 3
env: {enabled: true}
meta: {name: Two rules}
steps:
  - kind: apply_rule
    name: find
    required: false
    rule:
      match: {opcode: GLSL.FAbs, operands: [{capture: color}]}
  - kind: apply_rule
    name: change
    condition: {and: [{is: find}, {is: enabled}]}
    rule:
      match: {opcode: FMul, capture: product}
      emit: [{capture: color, replace_captured: product}]
)";

void CheckSteps() {
  const std::string body = "%positive = OpExtInst %vec4 %glsl FAbs %color\n%product = OpFMul %vec4 %positive %positive\nOpStore %out %product\n";
  const Bytes module = Assemble(Module(Color(body)));
  const Bytes sum = Assemble(Module(Color("OpStore %out %color\n")));
  {
    const auto recipe = Recipe::ParseFromText(kTwoRules);
    Check(recipe && recipe->GetVersion() == 3 && recipe->GetStepCount() == 2 && recipe->GetMeta().has_value(), "the version, step count and meta should be parsed");
    const auto report = recipe->Execute(module);
    Check(report && report->modified && report->steps.size() == 2 && report->output_container.format == "SPIR-V", "an emit should use a capture of an earlier step");
    if (report) {
      CheckValid(report->output_bytes, "a value of an earlier step");
      uint32_t seed = 0;
      CheckPixels(module, report->output_bytes, "a value of an earlier step", [&](const auto&, const auto&) { return Draw(sum, ++seed); });
      Check(std::ranges::count(ShaderProgram::FromBytes(report->output_bytes)->Instructions(), dxp::spirv::kGlsl | GLSLstd450FAbs, &dxp::spirv::Instruction::opcode) == 0,
            "an instruction that lost its last use should be removed");
    }
    PatchOptions options;
    options.SetEnv("enabled", false);
    const auto off = recipe->Execute(module, options);
    Check(off && !off->modified && off->output_bytes == module && off->steps.size() == 1, "a false condition on the env should skip its step");
    const auto none = recipe->Execute(sum);
    Check(none && !none->modified && !none->steps[0].success, "a rule without a match should be reported as not successful");
    const auto skipped = recipe->Execute(Assemble(Module(Color("%product = OpFMul %vec4 %color %input\nOpStore %out %product\n"))));
    Check(skipped && !skipped->modified && skipped->steps.size() == 1, "a rule without a match should be a false condition");
  }
  {
    // The captured value is defined in one branch, so it does not dominate the
    // instruction that the second rule replaces after the merge.
    const Bytes branch = Assemble(Module(Color(R"(%x = OpCompositeExtract %float %input 0
%condition = OpFOrdGreaterThan %bool %x %half
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%positive = OpExtInst %vec4 %glsl FAbs %color
%other = OpFAdd %vec4 %positive %one4
OpStore %out1 %other
OpBranch %end
%end = OpLabel
%product = OpFMul %vec4 %input %input
OpStore %out %product
)")));
    std::string other = kTwoRules;
    other.replace(other.find("GLSL.FAbs, operands: [{capture: color}]"), 39, "GLSL.FAbs, capture: color");
    CheckError(other, branch, "'color' isn't calculated on every way");
  }
  {
    const Bytes two = Assemble(Module(Color(R"(%a = OpExtInst %vec4 %glsl FAbs %color
%b = OpExtInst %vec4 %glsl FAbs %input
%product = OpFMul %vec4 %a %b
OpStore %out %product
)")));
    std::string all = kTwoRules;
    all.replace(all.find("    required: false\n"), 20, "    required: false\n    match_mode: match_all\n");
    CheckError(all, two, "'color' was captured several times");
  }
  {
    const std::string counts = R"(version: 1
steps:
  - {kind: check_shader_version, name: version, major: 1, minor: 3, required: false}
  - {kind: check_opcode_count, name: ops, opcodes: [FMul, GLSL.FAbs, FDiv]}
  - {kind: check_resource_count, name: resources}
  - kind: apply_rule
    name: rule
    condition: {and: [{is: version}, {is: ops.FMul}, {eq: {lhs: ops.FMul, rhs: ops.GLSL.FAbs}}, {is: ops.FDiv, not: true}, {is: resources.total, not: true}]}
    rule: {match: {opcode: FMul}}
)";
    const auto report = Run(counts, module);
    Check(report && report->steps.size() == 4 && !report->modified, "conditions on counted instructions and the version should hold" + (report ? "" : ": " + report.error()));
    const auto newer = Run(Replaced(counts, "minor: 3", "minor: 5"), module);
    Check(newer && newer->steps.size() == 3, "a check for another version should be a false condition");
  }
  {
    // A condition can refer to the rule's name instead of its step's.
    const auto run = [&](const std::string& match) {
      const std::string first = Replaced(Rule("      name: gamma\n      match: " + match + "\n"), "    rule:\n", "    required: false\n    rule:\n");
      return Run(first + "  - {kind: apply_rule, name: then, condition: {is: gamma}, rule: {match: {opcode: FMul}}}\n  - {kind: apply_rule, name: else, condition: {is: gamma, not: true}, rule: {match: {opcode: FMul}}}\n", module);
    };
    const auto matched = run("{opcode: FMul}");
    Check(matched && matched->steps.size() == 2 && matched->steps[1].name == "then", "the name of a rule that matches should be a true condition" + (matched ? "" : ": " + matched.error()));
    const auto missed = run("{opcode: FDiv}");
    Check(missed && missed->steps.size() == 2 && missed->steps[1].name == "else", "the name of a rule without a match should be a false condition" + (missed ? "" : ": " + missed.error()));
  }
  {
    // Each step works on the output of the steps before it.
    const Bytes clamps = Assemble(kWhole);
    const RecipeReport report = Apply(kUnclamp + "  - kind: apply_rule\n    name: again\n    rule:\n      match: {opcode: FAdd, capture: sum, operands: [{capture: a}]}\n      emit: [{opcode: FMul, operands: [{capture: sum}, {constant: 2}], replace_captured: sum}]\n", clamps, "two rules");
    CheckPixels(clamps, report.output_bytes, "two rules", [](const auto&, const auto& unclamped) {
      std::vector<double> wanted = unclamped;
      for (double& x : wanted) x *= 2.0;
      wanted[3] = std::clamp(wanted[3], 0.0, 1.0);
      return wanted;
    });
  }
}

void CheckResources(const std::filesystem::path& folder) {
  const Bytes module = Assemble(ReadText(folder / "dxc_3.spvasm"));
  const auto report = Run("version: 1\nsteps: [{kind: check_resource_count, name: count}]\n", module);
  if (!report) return Check(false, report.error());
  const auto& counts = std::get<dxp::CheckResourceCountResults>(report->steps[0].results);
  Check(counts.textures == 1 && counts.samplers == 1 && counts.cbuffers == 1 && counts.uavs == 0 && counts.total == 3, "the resources of a DXC module should be counted");

  const std::string kinds = Replaced(Module("", R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%images = OpTypeArray %image %two2
%storage_image = OpTypeImage %float 2D 0 0 0 2 Rgba8
%numbers = OpTypeRuntimeArray %float
%block = OpTypeStruct %numbers
%old_block = OpTypeStruct %numbers
%images_pointer = OpTypePointer UniformConstant %images
%storage_image_pointer = OpTypePointer UniformConstant %storage_image
%block_pointer = OpTypePointer StorageBuffer %block
%old_block_pointer = OpTypePointer Uniform %old_block
%t0 = OpVariable %images_pointer UniformConstant
%u0 = OpVariable %storage_image_pointer UniformConstant
%u1 = OpVariable %block_pointer StorageBuffer
%u2 = OpVariable %old_block_pointer Uniform
)"),
                                     "%void =", R"(OpDecorate %numbers ArrayStride 4
OpMemberDecorate %block 0 Offset 0
OpDecorate %block Block
OpMemberDecorate %old_block 0 Offset 0
OpDecorate %old_block BufferBlock
%void =)");
  const auto more = Run("version: 1\nsteps: [{kind: check_resource_count, name: count}]\n", Assemble(kinds));
  if (!more) return Check(false, more.error());
  const auto& others = std::get<dxp::CheckResourceCountResults>(more->steps[0].results);
  Check(others.textures == 1 && others.uavs == 3 && others.cbuffers == 0 && others.total == 4, "an array should count once, storage images and buffers as UAVs");
}

// ── Added resources and functions ───────────────────────────────────────────

const std::string kSettings = R"(    cbuffers:
      - handle: settings
        set: luma_set
        binding: 13
        type: Settings
        fields: [{name: gain, type: F32}, {name: tint, type: F32, width: 3}, {name: mode, type: U32, offset: 32}]
)";
const std::string kLut = R"(    textures: [{handle: lut, set: luma_set, binding: 45, kind: Texture3D}]
    samplers: [{handle: linear_clamp, set: luma_set, binding: 33}]
)";
void CheckAdditions(const std::filesystem::path& folder) {
  const std::string plain = Module(Color("OpStore %out %color\n"));
  const Bytes module = Assemble(plain);
  {
    const std::string recipe = Additions(kSettings, kSum + R"(      emit:
        - {name: scaled, opcode: FMul, operands: [{capture: sum}, {cbuffer_field: {handle: settings, field: gain}}]}
        - {name: tinted, opcode: FMul, operands: [{capture: scaled, components: zyx}, {cbuffer_field: {handle: settings, field: tint}}]}
        - {name: mode, opcode: ConvertUToF, result_component_type: F32, operands: [{cbuffer_field: {handle: settings, field: mode}}]}
        - {opcode: CompositeConstruct, operands: [{capture: tinted}, {capture: mode}], replace_captured: sum}
)");
    const std::string globals = R"(%uint = OpTypeInt 32 0
%settings = OpTypeStruct %float %vec3 %uint
%settings_pointer = OpTypePointer Uniform %settings
%u_float = OpTypePointer Uniform %float
%u_vec3 = OpTypePointer Uniform %vec3
%u_uint = OpTypePointer Uniform %uint
%buffer = OpVariable %settings_pointer Uniform
)";
    const std::string wanted = Added(R"(%gain_pointer = OpAccessChain %u_float %buffer %n0
%gain = OpLoad %float %gain_pointer
%tint_pointer = OpAccessChain %u_vec3 %buffer %n1
%tint = OpLoad %vec3 %tint_pointer
%mode_pointer = OpAccessChain %u_uint %buffer %n2
%mode = OpLoad %uint %mode_pointer
%scaled = OpVectorTimesScalar %vec4 %color %gain
%swizzled = OpVectorShuffle %vec3 %scaled %scaled 2 1 0
%tinted = OpFMul %vec3 %swizzled %tint
%number = OpConvertUToF %float %mode
%all = OpCompositeConstruct %vec4 %tinted %number
OpStore %out %all
)",
                                     globals, R"(OpDecorate %settings Block
OpMemberDecorate %settings 0 Offset 0
OpMemberDecorate %settings 1 Offset 4
OpMemberDecorate %settings 2 Offset 32
OpDecorate %buffer DescriptorSet 7
OpDecorate %buffer Binding 13
)");
    CheckSame(recipe, module, Assemble(wanted), "the fields of a cbuffer", {}, 1, 1);
    // From SPIR-V 1.4 on the validator requires the variable in the entry point's
    // interface.
    CheckSame(recipe, Assemble(plain, SPV_ENV_UNIVERSAL_1_4), Assemble(wanted), "a cbuffer in SPIR-V 1.4", {}, 1, 1);
    const auto parsed = Recipe::ParseFromText(recipe);
    const auto declared = parsed->GetDeclaredResources();
    Check(declared.size() == 1 && declared[0].handle == "settings" && declared[0].binding_class == dxp::BindingClass::CBuffer && declared[0].register_index == 13U && !declared[0].space && !declared[0].conditional && declared[0].type.cbuffer && declared[0].type.cbuffer->fields.size() == 3,
          "GetDeclaredResources should describe the cbuffer without a module");
    PatchOptions options;
    options.SetEnv("luma_set", 5);
    const auto report = parsed->Execute(module, options);
    if (!report) return Check(false, report.error());
    const auto& binding = report->new_bindings.at("settings");
    Check(binding.register_index == 13U && binding.space == 5U && binding.type.cbuffer && binding.type.cbuffer->size_in_bytes == 48 && binding.binding_class == dxp::BindingClass::CBuffer, "new_bindings should describe the added cbuffer");
    const auto program = ShaderProgram::FromBytes(report->output_bytes);
    const uint32_t variable = Named(*program, "settings");
    Check(variable != 0 && program->FindDecoration(variable, SpvDecorationDescriptorSet) == 5U && program->FindDecoration(variable, SpvDecorationBinding) == 13U && Named(*program, "Settings") != 0, "the added cbuffer should have its binding, and OpNames from its handle and type");
  }
  {
    const std::string globals = R"(%image = OpTypeImage %float 3D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%sampled = OpTypeSampledImage %image
%lut = OpVariable %image_pointer UniformConstant
%linear = OpVariable %sampler_pointer UniformConstant
%three = OpConstantComposite %vec3 %f2 %f2 %f2
)";
    const std::string decorations = "OpDecorate %lut DescriptorSet 7\nOpDecorate %lut Binding 45\nOpDecorate %linear DescriptorSet 7\nOpDecorate %linear Binding 33\n";
    const std::string sample = "%rgb = OpVectorShuffle %vec3 %color %color 0 1 2\n%l = OpLoad %image %lut\n%s = OpLoad %sampler %linear\n%both = OpSampledImage %sampled %l %s\n";
    CheckSame(Additions(kLut, kSum + "      emit: [{opcode: ImageSampleExplicitLod, operands: [{handle: lut}, {handle: linear_clamp}, {capture: sum, components: xyz}, {constant: 0.5}], replace_captured: sum}]\n"), module,
              Assemble(Added(sample + "%texel = OpImageSampleExplicitLod %vec4 %both %rgb Lod %half\nOpStore %out %texel\n", globals, decorations)), "a sample with an explicit level of detail", {}, 1, 1);
    CheckSame(Additions(kLut, kSum + "      emit: [{opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: linear_clamp}, {constant: 2}], components: w, replace_captured: sum}]\n"), module,
              Assemble(Added(sample + "%texel = OpImageSampleImplicitLod %vec4 %both %three\n%w = OpCompositeExtract %float %texel 3\n%all = OpCompositeConstruct %vec4 %w %w %w %w\nOpStore %out %all\n", globals, decorations)),
              "one component of a sample at a constant coordinate", {}, 1, 1);
  }
  {
    // Fetch a texel at the pixel's position. Two handles of the same built-in share one
    // variable.
    const std::string noise = R"(    textures: [{handle: noise, set: luma_set, binding: 40, kind: Texture2DArray, element_type: U32}]
    inputs: [{handle: position, built_in: FragCoord}, {handle: position_again, built_in: FragCoord}, {handle: front, built_in: FrontFacing}]
)";
    const std::string fetch = Additions(noise, kSum + R"(      emit:
        - {name: pixel, opcode: ConvertFToS, result_component_type: I32, operands: [{handle: position, components: xy}]}
        - {name: layer, opcode: ConvertFToS, result_component_type: I32, operands: [{handle: position_again, components: z}]}
        - {name: texel, opcode: ImageFetch, operands: [{handle: noise}, {opcode: CompositeConstruct, operands: [{capture: pixel}, {capture: layer}]}, {constant: 0}]}
        - {name: number, opcode: ConvertUToF, result_component_type: F32, operands: [{capture: texel}]}
        - {opcode: Select, operands: [{handle: front}, {capture: number}, {capture: sum}], replace_captured: sum}
)");
    const std::string read = R"(%xyzw = OpLoad %vec4 %position
%xyz = OpVectorShuffle %vec3 %xyzw %xyzw 0 1 2
%at = OpConvertFToS %int3 %xyz
%i = OpLoad %image %noise
%texel = OpImageFetch %uint4 %i %at Lod %n0
%number = OpConvertUToF %vec4 %texel
%facing = OpLoad %bool %front
%faces = OpCompositeConstruct %bool4 %facing %facing %facing %facing
%all = OpSelect %vec4 %faces %number %color
OpStore %out %all
)";
    const std::string globals = R"(%uint = OpTypeInt 32 0
%uint4 = OpTypeVector %uint 4
%int3 = OpTypeVector %int 3
%bool4 = OpTypeVector %bool 4
%in_bool = OpTypePointer Input %bool
%image = OpTypeImage %uint 2D 0 1 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%noise = OpVariable %image_pointer UniformConstant
%position = OpVariable %in_pointer Input
%front = OpVariable %in_bool Input
)";
    const std::string decorations = "OpDecorate %noise DescriptorSet 7\nOpDecorate %noise Binding 40\nOpDecorate %position BuiltIn FragCoord\nOpDecorate %front BuiltIn FrontFacing\n";
    const Bytes wanted = Assemble(Added(read, globals, decorations, " %position %front"));
    CheckSame(fetch, module, wanted, "a texel at the pixel's position", {}, 1, 1);
    // The validator rejects a second input with the same built-in.
    const std::string has_position = Added("%unused = OpLoad %vec4 %position\nOpStore %out %color\nOpStore %out1 %unused\n", "%position = OpVariable %in_pointer Input\n", "OpDecorate %position BuiltIn FragCoord\n", " %position");
    CheckSame(fetch, Assemble(has_position), Assemble(Added(read + "OpStore %out1 %xyzw\n", globals, decorations, " %position %front")), "a built-in input that the shader already declares", {}, 1, 1);
  }
  {
    const std::string functions = R"(  - kind: declare_function
    name: half_of
    params: [value]
    emit: [{name: scaled, opcode: FMul, operands: [{capture: value}, {constant: 0.5}]}]
    return: {capture: scaled}
  - kind: declare_function
    name: mix
    params: [a, b, factor]
    emit:
      - {name: rest, opcode: FSub, operands: [{constant: 1}, {capture: factor}]}
      - {name: first, opcode: FMul, operands: [{capture: a}, {capture: rest}]}
    return: {opcode: FAdd, operands: [{capture: first}, {opcode: FMul, operands: [{function: half_of, operands: [{capture: b}]}, {capture: factor}]}]}
)";
    // A call can be used like any other value, and the function's name `first` does not
    // hide the rule's.
    const std::string rule = kSum + R"(      emit:
        - {name: first, opcode: FMul, operands: [{capture: sum}, {capture: sum}]}
        - {name: mixed, function: mix, operands: [{capture: sum}, {capture: first}, {opcode: GLSL.FAbs, operands: [{capture: sum, components: x}]}]}
        - {opcode: FAdd, operands: [{capture: mixed}, {function: mix, operands: [{constant: [1, 2, 3, 4]}, {capture: first}, {constant: 0.25, component_type: F32}]}], replace_captured: sum}
)";
    CheckSame(Additions(kSettings, rule, functions), module, Assemble(Module(Color(R"(%first = OpFMul %vec4 %color %color
%x = OpCompositeExtract %float %color 0
%factor = OpExtInst %float %glsl FAbs %x
%rest = OpFSub %float %f1 %factor
%a = OpVectorTimesScalar %vec4 %color %rest
%b = OpVectorTimesScalar %vec4 %first %half
%c = OpVectorTimesScalar %vec4 %b %factor
%mixed = OpFAdd %vec4 %a %c
%d = OpVectorTimesScalar %vec4 %first %eighth
%sum = OpFAdd %vec4 %d %numbers
%all = OpFAdd %vec4 %mixed %sum
OpStore %out %all
)"),
                                                                             "%eighth = OpConstant %float 0.125\n%f3 = OpConstant %float 3\n%a1 = OpConstant %float 0.75\n%a2 = OpConstant %float 1.5\n%a3 = OpConstant %float 2.25\n%numbers = OpConstantComposite %vec4 %a1 %a2 %a3 %f3\n")),
              "functions", {}, 1, 3);
  }
  {
    // An untyped constant argument gets its type where the parameter is used, and a
    // swizzle selects its components like those of any other value.
    const auto passes = [&](const std::string& constant, const std::string& components, const std::string& type = "") {
      const std::string function = "  - kind: declare_function\n    name: scale\n    params: [value, by]\n    return: {opcode: FMul, operands: [{capture: value}, {capture: by" + (components.empty() ? "" : ", components: " + components) + "}]}\n";
      return Additions(kSettings, kSum + "      emit: [{function: scale, operands: [{capture: sum}, {constant: " + constant + type + "}], replace_captured: sum}]\n", function);
    };
    const auto wanted = [](const std::string& numbers) { return Assemble(Module(Color("%scaled = OpFMul %vec4 %color %by\nOpStore %out %scaled\n"), "%f3 = OpConstant %float 3\n%by = OpConstantComposite %vec4 " + numbers + "\n")); };
    for (const std::string type : {"", ", component_type: F32"}) {
      CheckSame(passes("[0.5, 2, 3, 1]", "xxxx", type), module, wanted("%half %half %half %half"), "a scalar swizzle of a constant argument" + type, {}, 1, 2);
      CheckSame(passes("[0.5, 2, 3, 1]", "wzyx", type), module, wanted("%f1 %f3 %f2 %half"), "a reordering swizzle of a constant argument" + type, {}, 1, 2);
      CheckSame(passes("[0.5, 2, 3, 1]", "", type), module, wanted("%half %f2 %f3 %f1"), "a constant argument without a swizzle" + type, {}, 1, 2);
      CheckSame(passes("3", "x", type), module, wanted("%f3 %f3 %f3 %f3"), "a scalar constant argument" + type, {}, 1, 2);
      CheckSame(passes("3", "xxxx", type), module, wanted("%f3 %f3 %f3 %f3"), "a scalar constant argument that is splatted" + type, {}, 1, 2);
      CheckError(passes("[0.5, 2]", "xyzz", type), module, "apply_rule 'rule': in 'scale': a value of 2 components has no 'z'");
      CheckError(passes("3", "y", type), module, "apply_rule 'rule': in 'scale': a value of 1 components has no 'y'");
    }
    // Pass a constant with a component from the env through two functions.
    const std::string twice = Replaced(passes("[luma_set, 0.5]", "x"), "  - kind: apply_rule", "  - {kind: declare_function, name: outer, params: [v, k], return: {function: scale, operands: [{capture: v}, {capture: k, components: yx}]}}\n  - kind: apply_rule");
    CheckSame(Replaced(twice, "{function: scale, operands: [{capture: sum}", "{function: outer, operands: [{capture: sum}"), module, wanted("%half %half %half %half"), "a constant argument that goes through two functions", {}, 1, 3);
  }
  {
    const auto material = [&](const char* name) { return Assemble(ReadText(folder / name), SPV_ENV_UNIVERSAL_1_3); };
    const std::string recipe = ReadText(folder.parent_path().parent_path() / "recipes" / "spirv_material_hdr.recipe.yml");
    CheckSame(recipe, material("material.spvasm"), material("material_hdr.spvasm"), "a material in HDR", {}, 1, 2);
    const auto report = Run(recipe, material("material.spvasm"));
    Check(report && report->steps.size() == 5 && Matches(*report, 3) == 1 && Matches(*report, 4) == 1, "all rules of the material recipe should match");
  }
  {
    // The binding is already in use, or the added resource does not fit.
    const std::string taken = Added("OpStore %out %color\n", R"(%image = OpTypeImage %float 3D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%old = OpVariable %image_pointer UniformConstant
)",
                                    "OpDecorate %old DescriptorSet 7\nOpDecorate %old Binding 45\n");
    const std::string rule = kSum + "      emit: [{opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: linear_clamp}, {capture: sum, components: xyz}], replace_captured: sum}]\n";
    Check(Run(Additions(kLut, rule), Assemble(taken)).has_value(), "a texture should be added at a binding that a texture of the same type uses");
    const std::string sampler = Additions("    samplers: [{handle: s, set: 7, binding: 45}]\n", kSum);
    CheckError(sampler, Assemble(taken), "'s': set 7 binding 45 is another kind of resource already");
    CheckError(Additions("    samplers: [{handle: s, set: 7, binding: 45}]\n    textures: [{handle: t, set: 7, binding: 45}]\n", kSum), module, "set 7 binding 45 is another kind");
    const std::string optional = Replaced(sampler, "    name: add\n", "    name: add\n    required: false\n");
    const auto skipped = Run(optional, Assemble(taken));
    Check(skipped && !skipped->modified && skipped->new_bindings.empty(), "a step that isn't required should be skipped when it can't add its resource");
    CheckError(Additions("    inputs: [{handle: i, built_in: VertexIndex}]\n", kSum), module, "isn't an input of this shader stage");
    std::string never = Replaced(Additions(kLut, rule), "    name: add\n", "    name: add\n    condition: {is: luma_set, not: true}\n");
    CheckError(never, module, "'lut' wasn't added");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "luma_set: -1"), module, "'luma_set' isn't a set or a binding");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "luma_set: 1.5"), module, "'luma_set' isn't a set or a binding");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "other: 7"), module, "'luma_set' isn't set");
  }
  const auto adds = [&](const std::string& added, std::string_view message) { CheckError(Additions(added, kSum), module, message); };
  {
    // Integer textures cannot be filtered, and only a pixel shader has the derivatives
    // for an implicit level of detail.
    const std::string sample = kSum + "      emit: [{opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: linear_clamp}, {capture: sum, components: xyz}], replace_captured: sum}]\n";
    CheckError(Additions(Replaced(kLut, "kind: Texture3D", "kind: Texture3D, element_type: U32"), sample), module, "a texture of integers can't be sampled");
    const Bytes vertex = Assemble(Replaced(Replaced(plain, "OpEntryPoint Fragment", "OpEntryPoint Vertex"), "OpExecutionMode %main OriginUpperLeft\n", ""));
    CheckError(Additions(kLut, sample), vertex, "only a pixel shader has an implicit level of detail");
    const auto indexed = Run(Additions("    inputs: [{handle: vertex, built_in: VertexIndex}]\n", kSum + "      emit: [{opcode: FMul, operands: [{capture: sum}, {opcode: ConvertSToF, result_component_type: F32, operands: [{handle: vertex}]}], replace_captured: sum}]\n"), vertex);
    Check(indexed && indexed->modified, "an input of a vertex shader");
    if (indexed) CheckValid(indexed->output_bytes, "an input of a vertex shader");
  }
  adds("", "it adds nothing");
  adds("    textures: [{binding: 1}]\n", "needs a handle");
  adds("    textures: [{handle: t, binding: 1}]\n    samplers: [{handle: t, binding: 2}]\n", "the handle 't' is taken");
  adds("    textures: [{handle: t, binding: 1, element_type: F16}]\n", "element_type must be F32, U32 or I32");
  adds("    cbuffers: [{handle: c, binding: 1, size: 16}]\n", "needs fields");
  adds("    inputs: [{handle: i, built_in: PointCoord}]\n", "'PointCoord' can't be added");
  const auto emits = [&](const std::string& emit, std::string_view message) {
    CheckError(Additions(kSettings + kLut + "    inputs: [{handle: position, built_in: FragCoord}]\n", kSum + "      emit: [{" + emit + ", replace_captured: sum}]\n"), module, message);
  };
  emits("handle: other", "the resource 'other' isn't added before");
  emits("cbuffer_field: {handle: settings, field: other}", "'settings' has no field 'other'");
  emits("cbuffer_field: {handle: lut, field: gain}", "'lut' isn't a cbuffer");
  emits("handle: settings", "'settings' has no value of its own");
  emits("handle: lut", "'lut' has no value of its own");
  emits("cbuffer_field: {field: gain}", "cbuffer_field needs a handle and a field");
  emits("capture: sum, components: rgb", "components are 1 to 4 of xyzw");
  emits("constant: 1, component_type: F32, components: x", "a constant has no components");
  emits("handle: position, result_component_type: F32", "only an opcode can have a result_component_type");
  emits("handle: position, component_type: F32", "only a constant can have a component_type");
  emits("cbuffer_field: {handle: other, field: gain}", "'other' isn't a cbuffer that is added before");
  emits("function: other", "the function 'other' isn't declared before");
  emits("opcode: FAdd, operands: [{cbuffer_field: {handle: settings, field: gain}, components: y}, {constant: 1}]", "a value of 1 components has no 'y'");
  emits("opcode: ImageSampleImplicitLod, operands: [{capture: sum}, {handle: linear_clamp}, {capture: sum}]", "'sum' isn't a texture");
  emits("opcode: ImageSampleImplicitLod, operands: [{constant: 1}, {handle: linear_clamp}, {capture: sum}]", "operand 0 isn't a resource");
  emits("opcode: ImageSampleImplicitLod, operands: [{handle: linear_clamp}, {handle: linear_clamp}, {capture: sum}]", "'linear_clamp' isn't a texture");
  emits("opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: lut}, {capture: sum, components: xyz}]", "'lut' isn't a sampler");
  emits("opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: linear_clamp}, {capture: sum}]", "operand 2 has 4 components, not 3");
  emits("opcode: ImageFetch, operands: [{handle: lut}, {capture: sum, components: xyz}, {constant: 0}]", "operand 1 has the wrong type");
  emits("opcode: CompositeConstruct, operands: [{capture: sum}, {constant: 1}]", "more than 4 components");
  emits("opcode: CompositeConstruct, operands: [{constant: 1}, {constant: 1}]", "all of its operands are constants");
  emits("opcode: CompositeConstruct, operands: [{capture: sum}]", "2 to 4 operands");
  emits("opcode: CompositeConstruct, operands: [{capture: sum, components: x}, {cbuffer_field: {handle: settings, field: mode}}]", "different types");
  const auto declares = [&](const std::string& function, std::string_view message, const std::string& emit = "{function: f, operands: [{capture: sum}], replace_captured: sum}") {
    CheckError(Additions(kSettings, kSum + "      emit: [" + emit + "]\n", "  - kind: declare_function\n    name: f\n" + function), module, message);
  };
  declares("    params: [a, a]\n    return: {capture: a}\n", "the parameter 'a' has no name or a taken one");
  declares("    params: [a]\n    return: {capture: sum}\n", "return: 'sum' isn't captured or emitted before");
  declares("    params: [a]\n    emit: [{capture: a}]\n    return: {capture: a}\n", "the emit '' has no name");
  declares("    params: [a]\n    emit: [{name: b, capture: a, replace_captured: a}]\n    return: {capture: a}\n", "a function can't replace anything");
  declares("    params: [a]\n    return: {function: f, operands: [{capture: a}]}\n", "the function 'f' isn't declared before");
  declares("    params: [a]\n    return: {cbuffer_field: {handle: settings, field: other}}\n", "'settings' has no field 'other'");
  declares("    params: [a, b]\n    return: {capture: a}\n", "'f' has 2 parameters, not 1");
  declares("    params: [a]\n    return: {opcode: IAdd, operands: [{capture: a}, {constant: 1}]}\n", "in 'f': can't emit 'IAdd'");
}

// Matches resource operands by set, binding and byte offset, and checks what the
// report exports about captured resources and constants.
void CheckReads() {
  const std::string text = Replaced(Module(Color(R"(%l = OpLoad %image %texture
%s = OpLoad %sampler %linear
%both = OpSampledImage %sampled %l %s
%uv = OpVectorShuffle %vec2 %input %input 0 1
%a = OpImageSampleImplicitLod %vec4 %both %uv
%all = OpLoad %combined %texture2
%b = OpImageSampleImplicitLod %vec4 %all %uv
%row_pointer = OpAccessChain %u_vec4 %buffer %n1 %n2
%row = OpLoad %vec4 %row_pointer
%x_pointer = OpAccessChain %u_float %buffer %n2 %n1 %n3
%x = OpLoad %float %x_pointer
%c = OpFMul %vec4 %a %row
%d = OpVectorTimesScalar %vec4 %b %x
%sum = OpFAdd %vec4 %c %d
%more = OpFAdd %vec4 %sum %one4
OpStore %out %more
%squared = OpFAdd %float %x %half
%all4 = OpCompositeConstruct %vec4 %squared %squared %squared %squared
OpStore %out1 %all4
)"),
                                           R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%sampled = OpTypeSampledImage %image
%image2 = OpTypeImage %float 2D 2 0 0 1 Unknown
%combined = OpTypeSampledImage %image2
%combined_pointer = OpTypePointer UniformConstant %combined
%three = OpConstant %int 3
%rows = OpTypeArray %vec4 %three
%matrix = OpTypeMatrix %vec4 4
%block = OpTypeStruct %float %rows %matrix
%block_pointer = OpTypePointer Uniform %block
%u_vec4 = OpTypePointer Uniform %vec4
%u_float = OpTypePointer Uniform %float
%texture = OpVariable %image_pointer UniformConstant
%texture2 = OpVariable %combined_pointer UniformConstant
%linear = OpVariable %sampler_pointer UniformConstant
%buffer = OpVariable %block_pointer Uniform
)"),
                                    "%void =", R"(OpDecorate %block Block
OpDecorate %rows ArrayStride 16
OpMemberDecorate %block 0 Offset 0
OpMemberDecorate %block 1 Offset 16
OpMemberDecorate %block 2 Offset 64
OpMemberDecorate %block 2 ColMajor
OpMemberDecorate %block 2 MatrixStride 16
OpDecorate %texture DescriptorSet 1
OpDecorate %texture Binding 3
OpDecorate %texture2 DescriptorSet 0
OpDecorate %texture2 Binding 5
OpDecorate %linear DescriptorSet 1
OpDecorate %linear Binding 4
OpDecorate %buffer DescriptorSet 2
OpDecorate %buffer Binding 6
%void =)");
  const Bytes module = Assemble(text);
  CheckValid(module, "a module with resources");
  const auto find = [&](const std::string& match, uint32_t matches, const std::string& what) { return Apply(Rule("      match: " + match + "\n"), module, what, matches); };
  find("{opcode: ImageSampleImplicitLod, operands: [{resource: {set: 1, binding: 3}}]}", 1, "a texture");
  find("{opcode: ImageSampleImplicitLod, operands: [{resource: {set: 0, binding: 5}}]}", 1, "a combined texture");
  find("{opcode: ImageSampleImplicitLod, operands: [{resource: {set: 0, binding: 3}}]}", 0, "a texture in another set");
  find("{opcode: ImageSampleImplicitLod, operands: [{resource: {set: 1, binding: 4}}]}", 0, "the sampler's binding isn't the texture's");
  find("{opcode: FMul, operands: [{resource: {set: 2, binding: 6}}]}", 2, "values of a buffer");
  find("{opcode: FMul, operands: [{resource: {set: 2, binding: 6, offset: [48, 52, 56, 60]}}]}", 1, "an element of an array by its offsets");
  find("{opcode: FMul, operands: [{resource: {set: 2, binding: 6, offset: [48, 52, 56, 64]}}]}", 0, "offsets that are not contiguous like the element");
  find("{opcode: FMul, operands: [{resource: {set: 2, binding: 6, offset: 92}}]}", 1, "a component of a matrix, used as a scalar factor");
  find("{opcode: FMul, operands: [{resource: {set: 2, binding: 6, offset: [92, 92, 92]}}]}", 0, "offsets for another number of components");
  {
    // In a row major matrix the next column is 4 bytes further, the next row 16.
    const Bytes rows = Assemble(Replaced(text, "ColMajor", "RowMajor"));
    CheckValid(rows, "a row major matrix");
    Apply(Rule("      match: {opcode: FMul, operands: [{resource: {set: 2, binding: 6, offset: 116}}]}\n"), rows, "a component of a row major matrix");
  }
  find("{opcode: FAdd, operands: [{resource: {set: 2, binding: 6, offset: 92}}]}", 1, "a component of a matrix in a scalar sum");
  find("{opcode: FAdd, operands: [{resource: {set: 2, binding: 6, offset: [92, 92]}}]}", 0, "more offsets than components");
  const RecipeReport textures = find("{opcode: ImageSampleImplicitLod, capture: texel, operands: [{resource: {set: 1, binding: 3}, capture: texture}]}", 1, "a captured texture");
  const auto exported = textures.resource_usage.find("texture");
  Check(exported != textures.resource_usage.end() && exported->second.binding_class == dxp::BindingClass::Texture && exported->second.register_index == 3U && exported->second.space == 1U && !textures.resource_usage.contains("texel"), "the report should have the binding of a captured texture");
  const RecipeReport rows = find("{opcode: FMul, capture: product, operands: [{resource: {set: 2, binding: 6, offset: 92}, capture: factor}]}", 1, "a captured value of a buffer");
  Check(rows.resource_usage.contains("factor") && rows.resource_usage.at("factor").binding_class == dxp::BindingClass::CBuffer && rows.resource_usage.at("factor").space == 2U && !rows.resource_usage.contains("product"), "the report should have the binding of a captured cbuffer value");
  const RecipeReport constants = find("{opcode: FAdd, operands: [{opcode: FAdd}, {opcode: constant, capture: offset}]}", 1, "a captured constant");
  const auto immediate = constants.immediate_values.find("offset");
  Check(immediate != constants.immediate_values.end() && immediate->second.type == dxp::ComponentType::F32 && immediate->second.raw_values == std::vector<uint64_t>(4, 0x3F800000U), "the report should have the type and bits of a captured constant");
  const auto error = [&](const std::string& operand, std::string_view message) { CheckError(Rule("      match: {opcode: FMul, operands: [" + operand + "]}\n"), module, message); };
  error("{resource: {set: 2, binding: 6}, constant: 1}", "a pattern with a resource has no opcode");
  error("{resource: {set: 2, binding: 6}, opcode: FMul}", "a pattern with a resource has no opcode");
  error("{resource: {set: 2, binding: 6, offset: missing}}", "'missing' isn't set");
  error("{resource: {set: 2, binding: 6, offset: [1, 2, 3, 4, 5]}}", "1 to 4 components");
}

// ── Calls ───────────────────────────────────────────────────────────────────

void CheckCalls(const std::filesystem::path& folder) {
  const auto module = [&](const std::string& name) { return Assemble(ReadText(folder / (name + ".spvasm")), SPV_ENV_UNIVERSAL_1_3); };
  // In case 4 the clamp is in one of the two returns of a function that is called for
  // each of the three components.
  for (const auto& [name, matches] : {std::pair("calls_1", 3U), std::pair("calls_2", 1U), std::pair("calls_3", 1U), std::pair("calls_4", 3U)}) {
    CheckSame(kUnclamp, module(name), module(std::string(name) + "_expected"), name, {}, matches);
    // From SPIR-V 1.4 on the interface of the entry point must list the private
    // variables that carry a value across a call.
    Apply(kUnclamp, Assemble(ReadText(folder / (std::string(name) + ".spvasm")), SPV_ENV_UNIVERSAL_1_4), std::string(name) + " in SPIR-V 1.4", matches);
  }
  Apply(kUnclamp, module("calls_6"), "a function that writes to its parameter", 0);
  {
    const Bytes dxvk = module("dxvk2_1");
    const RecipeReport report = Apply(kUnclamp, dxvk, "DXVK 2");
    if (!report.output_bytes.empty()) CheckPixels(dxvk, report.output_bytes, "DXVK 2", UnclampedRgb);
  }
  {
    const RecipeReport report = Apply(kUnclamp, module("calls_1"), "a helper", 3);
    const auto program = ShaderProgram::FromBytes(report.output_bytes);
    Check(std::ranges::none_of(program->Instructions(), [](const auto& it) { return it.opcode == SpvOpVariable && it.operands[0] == SpvStorageClassPrivate; }), "the result of a helper should be replaced at its call sites, without a private variable");
  }
  {
    // Parameters that are passed by value. Only %same has more than one call site.
    const std::string functions = R"(%scale_type = OpTypeFunction %vec4 %vec4 %float %float
%pick_type = OpTypeFunction %vec4 %vec4 %bool
%write_type = OpTypeFunction %void %float %vec4
%same_type = OpTypeFunction %float %float
%scale = OpFunction %vec4 None %scale_type
%scale_x = OpFunctionParameter %vec4
%scale_a = OpFunctionParameter %float
%scale_b = OpFunctionParameter %float
%scale_entry = OpLabel
%scaled = OpVectorTimesScalar %vec4 %scale_x %scale_b
%scale_sum = OpCompositeConstruct %vec4 %scale_a %scale_a %scale_a %scale_a
%scale_result = OpFAdd %vec4 %scaled %scale_sum
OpReturnValue %scale_result
OpFunctionEnd
%pick = OpFunction %vec4 None %pick_type
%pick_x = OpFunctionParameter %vec4
%pick_first = OpFunctionParameter %bool
%pick_entry = OpLabel
OpSelectionMerge %pick_end None
OpBranchConditional %pick_first %pick_then %pick_end
%pick_then = OpLabel
%pick_abs = OpExtInst %vec4 %glsl FAbs %pick_x
OpReturnValue %pick_abs
%pick_end = OpLabel
%pick_square = OpFMul %vec4 %pick_x %pick_x
OpReturnValue %pick_square
OpFunctionEnd
%same = OpFunction %float None %same_type
%same_x = OpFunctionParameter %float
%same_entry = OpLabel
OpReturnValue %same_x
OpFunctionEnd
%minus_one = OpFunction %float None %same_type
%minus_one_x = OpFunctionParameter %float
%minus_one_entry = OpLabel
%minus_one_result = OpFSub %float %minus_one_x %f1
OpReturnValue %minus_one_result
OpFunctionEnd
%write = OpFunction %void None %write_type
%write_alpha = OpFunctionParameter %float
%write_x = OpFunctionParameter %vec4
%write_entry = OpLabel
%write_variable = OpVariable %local Function
OpStore %write_variable %write_x
%write_loaded = OpLoad %vec4 %write_variable
%write_all = OpCompositeInsert %vec4 %write_alpha %write_loaded 3
OpStore %out %write_all
OpReturn
OpFunctionEnd
)";
    const auto calls = [&](const std::string& body) { return Assemble(Module(Color("%x = OpCompositeExtract %float %input 0\n%big = OpFOrdGreaterThan %bool %x %half\n%tone = OpExtInst %vec4 %glsl FAbs %color\n" + body), "", "%vec4", functions)); };
    const std::string write = "%done = OpFunctionCall %void %write %x %last\n";
    const Bytes clamped = calls("%last = OpExtInst %vec4 %glsl FClamp %tone %zero4 %one4\n" + write);
    CheckSame(kUnclamp, clamped, calls("%last = OpCopyObject %vec4 %tone\n" + write), "a clamp that is passed by value");
    const std::string scale = "%y = OpFAdd %float %x %x\n%last = OpFunctionCall %vec4 %scale %tone %x %y\n" + write;
    // The matched product is in the callee, its operands are defined in the caller.
    CheckSame(Rule("      match: {opcode: FMul, capture: product, operands: [{opcode: GLSL.FAbs, capture: a}, {opcode: FAdd, capture: b}]}\n      emit: [{opcode: FSub, operands: [{capture: a}, {capture: b}], replace_captured: product}]\n"), calls(scale),
              calls("%y = OpFAdd %float %x %x\n%ys = OpCompositeConstruct %vec4 %y %y %y %y\n%xs = OpCompositeConstruct %vec4 %x %x %x %x\n%difference = OpFSub %vec4 %tone %ys\n%last = OpFAdd %vec4 %difference %xs\n" + write), "arguments of a call that are used in the callee");
    const auto find = [&](const std::string& match, const std::string& body, uint32_t matches, const std::string& what) { Apply(Rule("      match: " + match + "\n"), calls(body), what, matches); };
    const std::string pick = "%picked = OpFunctionCall %vec4 %pick %color %big\n%last = OpFSub %vec4 %picked %one4\n" + write;
    find("{opcode: FSub, operands: [{opcode: GLSL.FAbs}]}", pick, 0, "the first of two values that a function returns");
    find("{opcode: FSub, operands: [{opcode: FMul}]}", pick, 0, "the second of two values that a function returns");
    const std::string same = "%one = OpFunctionCall %float %same %f1\n%again = OpFunctionCall %float %same %x\n%two = OpFAdd %float %one %f1\n%three = OpFSub %float %again %x\n%four = OpFMul %float %two %three\n%last = OpCompositeConstruct %vec4 %four %four %four %four\n" + write;
    find("{opcode: FAdd, operands: [{opcode: constant, capture: one}, {match_capture: one}]}", same, 1, "a constant that goes through a call");
    find("{opcode: FSub, operands: [{opcode: constant, capture: one}, {match_capture: one}]}", "%zero = OpFunctionCall %float %minus_one %f1\n%last = OpCompositeConstruct %vec4 %zero %zero %zero %zero\n" + write, 1, "a constant argument and the same constant in the callee");
    find("{opcode: FSub, operands: [{capture: x}, {match_capture: x}]}", same, 1, "a value that goes through a call");
    find("{opcode: FSub, operands: [{constant: 1}]}", same, 0, "a constant argument of another call");
  }
  const Bytes textures = module("calls_5");
  CheckSame(Rule("      match: {opcode: ImageSampleImplicitLod, capture: light, operands: [{resource: {set: 0, binding: 14}}]}\n      emit: [{opcode: GLSL.NMax, operands: [{capture: light}, {constant: 0}], replace_captured: light}]\n"), textures, module("calls_5_expected"), "a texture that is passed to a function");

  // The second output is Gamma(x), Gamma(y), Saturate(Gamma(z)) and Saturate(w).
  const auto change = [&](const std::string& rule, const std::string& what, const auto& pixel) {
    const RecipeReport report = Apply(Rule(rule), textures, what);
    if (report.output_bytes.empty()) return;
    CheckPixels(textures, report.output_bytes, what, [&](std::vector<double> old, const std::vector<double>& unclamped) {
      pixel(std::span(old).subspan(4), std::span(unclamped).subspan(4));
      return old;
    });
  };
  const std::string clamped_power = "      match: {opcode: saturate, capture: clamped, operands: [{opcode: GLSL.Pow, capture: power, operands: [{opcode: GLSL.FAbs, capture: positive, operands: [{capture: x}]}]}]}\n";
  change(clamped_power + "      emit: [{capture: power, replace_captured: clamped}]\n", "a clamp of the result of one call", [](auto old, auto unclamped) { old[2] = unclamped[2]; });
  change(clamped_power + "      emit: [{opcode: FMul, operands: [{capture: power}, {constant: 2}], replace_captured: power}]\n", "the result of one call", [](auto old, auto unclamped) { old[2] = std::min(unclamped[2] * 2.0, 1.0); });
  change(clamped_power + "      emit: [{opcode: GLSL.FAbs, operands: [{capture: x}], replace_captured: clamped}]\n", "the argument of one call", [](auto old, auto unclamped) { old[2] = std::pow(unclamped[2], 1.0 / 2.2); });
  change("      match: {opcode: GLSL.Pow, capture: power, operands: [{opcode: GLSL.FAbs, capture: positive}]}\n      emit: [{opcode: FMul, operands: [{capture: power}, {constant: 2}], replace_captured: power}]\n", "an instruction in a function, for all of its calls", [](auto old, auto unclamped) {
    old[0] *= 2.0;
    old[1] *= 2.0;
    old[2] = std::min(unclamped[2] * 2.0, 1.0);
  });
  CheckError(Rule(clamped_power + "      emit: [{constant: 1, component_type: F32, replace_captured: positive}]\n"), textures, "can't replace 'positive': it is calculated in a function that has other calls too");
  CheckError(Rule(clamped_power + "      emit: [{capture: positive, replace_captured: clamped}]\n"), textures, "'positive' isn't calculated on every way");
}

// ── Errors ──────────────────────────────────────────────────────────────────

void CheckErrors() {
  const Bytes module = Assemble(kWhole);
  const auto error = [&](const std::string& rule, std::string_view message) { CheckError(Rule(rule), module, message); };
  error("      match: {opcode: Clamp}\n", "unknown opcode 'Clamp'");
  error("      match: {opcode: CompositeExtract}\n", "values are followed through it");
  error("      match: {capture: x}\n", "match needs an opcode");
  error("      match: {opcode: constant}\n", "can't match just a constant");
  error("      match: {opcode: Store, capture: x}\n", "'Store' has no value");
  error("      match: {opcode: FAdd, operands: [{}, {}, {}]}\n", "'FAdd' has 2 operands");
  error("      match: {opcode: FAdd, operands: [{operands: [{}]}]}\n", "needs an opcode");
  error("      match: {opcode: FAdd, operands: [{opcode: FMul, constant: 1}]}\n", "either a constant or the opcode");
  error("      match: {opcode: FAdd, operands: [{constant: [1, 2, 3, 4, 5]}]}\n", "1 to 4 components");
  error("      match: {opcode: FAdd, operands: [{capture: x}, {capture: x}]}\n", "'x' is captured twice");
  error("      match: {opcode: FAdd, operands: [{match_capture: x}, {capture: x}]}\n", "match_capture 'x' isn't captured before");
  error("      match: {opcode: FAdd, operands: [{constant: missing}]}\n", "'missing' isn't set");
  error("      match: {opcode: saturate, feeds: {components: rgb}}\n", "components are some of xyzw");
  error("      match: {opcode: saturate, color: x}\n", "parse: ");
  const std::string match = "      match: {opcode: saturate, capture: clamped, operands: [{capture: color}]}\n      emit: ";
  error(match + "[{capture: color}]\n", "emit replaces nothing");
  error(match + "[{capture: other, replace_captured: clamped}]\n", "'other' isn't captured or emitted before");
  error(match + "[{capture: color, replace_captured: other}]\n", "replace_captured 'other'");
  error(match + "[{capture: color, opcode: FNegate, replace_captured: clamped}]\n", "one of opcode, function, capture, constant, handle and cbuffer_field");
  error(match + "[{opcode: ImageSparseGather, replace_captured: clamped}]\n", "can't be emitted");
  error(match + "[{opcode: FAdd, operands: [{capture: color}], replace_captured: clamped}]\n", "'FAdd' has 2 operands, not 1");
  error(match + "[{opcode: ConvertFToU, operands: [{capture: color}], replace_captured: clamped}]\n", "needs a result_component_type");
  error(match + "[{opcode: FNegate, result_component_type: F32, operands: [{capture: color}], replace_captured: clamped}]\n", "has the type of its operands");
  error(match + "[{constant: 1, replace_captured: clamped}]\n", "needs a component_type");
  error(match + "[{name: color, capture: color, replace_captured: clamped}]\n", "'color' of an emit is taken");
  error(match + "[{opcode: FAdd, operands: [{constant: 1}, {constant: 1}], replace_captured: clamped}]\n", "all of its operands are constants");
  error(match + "[{opcode: IAdd, operands: [{capture: color}, {constant: 1}], replace_captured: clamped}]\n", "wrong type");
  error(match + "[{opcode: IsNan, operands: [{capture: color}], replace_captured: clamped}]\n", "another type");
  error(match + "[{opcode: FAdd, operands: [{capture: color}, {constant: [1, 2]}], replace_captured: clamped}]\n", "2 and 4 components");
  error(match + "[{constant: [1, 2], component_type: F32, replace_captured: clamped}]\n", "it has 4 components, the new value 2");
  error(match + "[{opcode: ConvertUToF, result_component_type: F16, operands: [{opcode: ConvertFToU, result_component_type: U32, operands: [{capture: color}]}], replace_captured: clamped}]\n", "doesn't have the type");
  error(match + "[{opcode: ConvertFToU, result_component_type: F32, operands: [{capture: color}], replace_captured: clamped}]\n", "its type doesn't fit");
  error(match + "[{opcode: Select, operands: [{opcode: IsNan, operands: [{capture: color}]}, {capture: color}, {opcode: ConvertFToU, result_component_type: U32, operands: [{capture: color}]}], replace_captured: clamped}]\n", "different types");
  error(match + "[{opcode: Dot, operands: [{opcode: Dot, operands: [{capture: color}, {constant: 1}]}, {constant: 1}], replace_captured: clamped}]\n", "one component, not a vector's");
  error(match + "[{opcode: Bitcast, result_component_type: F16, operands: [{capture: color}], replace_captured: clamped}]\n", "another size");
  error("      match: {opcode: saturate, operands: [{capture: color}], feeds: {output: 0}}\n      emit: [{capture: color, replace_captured: color}]\n", "with feeds only");
  CheckError(kUnclamp + kUnclamp.substr(kUnclamp.find("  - kind")), module, "is taken by another step");
  CheckError("version: 1\nsteps: [{kind: check_opcode_count, name: x, opcodes: [mov]}]\n", module, "unknown opcode 'mov'");
  CheckError("version: 1\nsteps: [{kind: check_shader_version, name: x, major: 1}]\n", module, "major and minor are required");
  CheckError(kUnclamp, {'D', 'X', 'B', 'C'}, "not a SPIR-V module");

  const Bytes doubles = Assemble(WithCapability(Module(Color(R"(%x = OpCompositeExtract %float %color 0
%exact = OpFConvert %double %x
%square = OpFMul %double %exact %exact
%back = OpFConvert %float %square
%all = OpCompositeConstruct %vec4 %back %back %back %back
OpStore %out %all
)"),
                                                       "%double = OpTypeFloat 64\n"),
                                                "Float64"));
  CheckError(Rule("      match: {opcode: FMul, capture: square}\n      emit: [{opcode: GLSL.Exp2, operands: [{capture: square}], replace_captured: square}]\n"), doubles, "64 bit numbers");

  // The captured value is assembled from parts of two results, so there is no single
  // result to replace.
  const Bytes parts = Assemble(Module(Color(R"(%a = OpFMul %vec4 %color %color
%b = OpFMul %vec4 %input %input
%mixed = OpVectorShuffle %vec4 %a %b 0 1 6 7
%sum = OpFAdd %vec4 %mixed %one4
OpStore %out %sum
)")));
  CheckError(Rule("      match: {opcode: FAdd, operands: [{opcode: FMul, capture: product}, {constant: 1}]}\n      emit: [{constant: 1, component_type: F32, replace_captured: product}]\n"), parts, "made of parts of other values");
}

// ── Instructions without a result ───────────────────────────────────────────

void CheckEffects() {
  const std::string effect = Rule(kSum + "      emit: [{opcode: Nop}]\n");
  const std::string body = Color("OpStore %out %color\n");
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(Module(body), version);
    CheckValid(module, "a module for an effect");
    const RecipeReport report = Apply(effect, module, "an effect without a replacement");
    const auto program = ShaderProgram::FromBytes(report.output_bytes);
    const auto count = [](const auto& it) { return std::ranges::count(it->Instructions(), 0U, &dxp::spirv::Instruction::opcode); };
    Check(program && count(program) == 1, "an emitted effect should be in the module once");
    Check(report.modified && Draw(module, 1) == Draw(report.output_bytes, 1), "an effect should not change the pixels");
    Check(report.added_capabilities.empty() && report.added_extensions.empty(), "an effect should not add capabilities or extensions");

    // Effects next to a replacement, and in declared functions with and without a
    // result.
    const std::string functions =
        "  - {kind: declare_function, name: act, params: [], emit: [{opcode: Nop}, {opcode: Nop}]}\n"
        "  - {kind: declare_function, name: half, params: [x], emit: [{function: act}], return: {opcode: FMul, operands: [{capture: x}, {constant: 0.5}]}}\n";
    const std::string rule = "  - kind: apply_rule\n    name: rule\n    rule:\n" + kSum;
    const auto run = [&](const std::string& emit, ptrdiff_t effects, const std::string& what) {
      const auto result = Run("version: 1\nsteps:\n" + functions + rule + "      emit: " + emit, module);
      Check(result.has_value(), what + ": " + (result ? "" : result.error()));
      if (!result) return module;
      CheckValid(result->output_bytes, what);
      const auto changed = ShaderProgram::FromBytes(result->output_bytes);
      Check(changed && count(changed) == effects, what + ": all of its effects should be in the module");
      return result->output_bytes;
    };
    run("[{function: act}]\n", 2, "a function without a result");
    run("[{function: half, operands: [{capture: sum}]}]\n", 2, "a function with an effect and an unused result");
    run("[{opcode: FNegate, operands: [{function: half, operands: [{capture: sum}]}]}]\n", 2, "an effect in an operand");
    const Bytes both = run("[{opcode: Nop}, {name: x, function: half, operands: [{capture: sum}]}, {opcode: Nop}, {opcode: FNegate, operands: [{capture: x}], replace_captured: sum}]\n", 4, "effects next to a replacement");
    CheckPixels(module, both, "effects next to a replacement", [](std::vector<double> old, const auto&) {
      for (size_t i = 0; i < 4; ++i) old[i] *= -0.5;
      return old;
    });
  }

  const Bytes module = Assemble(Module(body));
  const auto error = [&](const std::string& emit, const std::string& message) { CheckError(Rule(kSum + "      emit: [" + emit + "]\n"), module, message); };
  error("{opcode: FNegate, operands: [{capture: sum}]}", "emit replaces nothing: one needs replace_captured");
  error("{name: x, opcode: Nop}", "'Nop' has no result, so it can't have a name or replace a value");
  error("{opcode: Nop, replace_captured: sum}", "'Nop' has no result, so it can't have a name or replace a value");
  error("{opcode: FNegate, operands: [{opcode: Nop}], replace_captured: sum}", "'Nop' has no result, so it can't be an operand");
  error("{opcode: Nop, components: x}", "'Nop' has no result, so it has no components to pick");
  error("{opcode: Nop, result_component_type: F32}", "'Nop' has no result, so it has no type");
  error("{opcode: Nop, operands: [{capture: sum}]}", "'Nop' has 0 operands, not 1");
  const auto declares = [&](const std::string& function, const std::string& emit, const std::string& message) {
    CheckError("version: 1\nsteps:\n  - {kind: declare_function, name: f, params: [], " + function + "}\n  - kind: apply_rule\n    name: rule\n    rule:\n" + kSum + "      emit: [" + emit + "]\n", module, message);
  };
  declares("emit: [{opcode: Nop}]", "{function: f, replace_captured: sum}", "'f' has no result, so it can't have a name or replace a value");
  declares("emit: [{opcode: Nop}]", "{opcode: FNegate, operands: [{function: f}], replace_captured: sum}", "'f' has no result, so it can't be an operand");
  declares("emit: [{name: x, opcode: Nop}]", "{function: f}", "'Nop' has no result, so it can't have a name or replace a value");
  declares("emit: [{opcode: Nop}], return: {opcode: Nop}", "{function: f}", "return: 'Nop' has no result");
  declares("emit: [{opcode: Nop}], return: {components: x}", "{function: f}", "return: an emitted value needs one of opcode, function, capture, constant, handle and cbuffer_field");
  declares("emit: [{name: x, constant: 1, component_type: F32}]", "{function: f, replace_captured: sum}", "return: an emitted value needs one of opcode, function, capture, constant, handle and cbuffer_field");
  declares("emit: [{name: x, constant: 1, component_type: F32}], return: {capture: x}", "{function: f}", "emit replaces nothing: one needs replace_captured");
}

// ── Other modules ───────────────────────────────────────────────────────────

const std::string kScale = Rule(R"(      match: {opcode: FMul, capture: product}
      emit: [{opcode: mad, operands: [{capture: product}, {constant: 0.5}, {constant: 1}], replace_captured: product}]
)");

// Invalid modules with values and variables of the wrong type. The recipe must not
// index past their components.
void CheckTypes() {
  const Bytes narrow = Assemble(Module(Color(
      "%small = OpVectorShuffle %vec2 %color %color 0 1\n%zero2 = OpVectorShuffle %vec2 %zero4 %zero4 0 1\n%one2 = OpVectorShuffle %vec2 %one4 %one4 0 1\n"
      "%clamped = OpExtInst %vec2 %glsl FClamp %small %zero2 %one2\nOpStore %out %clamped\n")));
  Check(!IsValid(narrow), "a module that stores a vec2 to a vec4 output should be invalid");
  const auto report = Run(Replaced(kUnclamp, "components: xyz", "components: xy"), narrow);
  Check(report && !report->modified && Matches(*report) == 0, "a stored value of another type than the output should not be traced" + (report ? "" : ": " + report.error()));

  // %coordinates is declared with a struct type instead of a pointer. The operand that
  // holds the pointee in OpTypePointer is a fitting vec4 member here, so the opcode
  // must be checked too.
  const Bytes built_in = Assemble(Replaced(Replaced(Module(Color("OpStore %out %color\n"), "%block = OpTypeStruct %float %vec4\n%coordinates = OpVariable %block Input\n"),
                                                    "%void =", "OpDecorate %coordinates BuiltIn FragCoord\n%void ="),
                                           "%out1\n", "%out1 %coordinates\n"));
  CheckError(Additions("    inputs: [{handle: position, built_in: FragCoord}]\n", kSum), built_in, "the shader has 'FragCoord' with an unknown type");
}

// Runs recipes on corrupted modules. They may be patched or rejected, but execution
// must terminate and every error must have a message.
void CheckBroken(const std::string& text, const std::vector<std::string>& recipes) {
  const std::vector<uint32_t> words = ToWords(Assemble(text));
  std::vector<Recipe> parsed;
  for (const std::string& recipe : recipes) parsed.push_back(*Recipe::ParseFromText(recipe));
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      for (const Recipe& recipe : parsed) {
        const auto report = recipe.Execute(ToBytes(changed));
        if (!report) Check(!report.error().empty(), "an error should have a message");
      }
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_recipe_test <folder of the test modules>\n";
    return 1;
  }
  CheckCompilers(argv[1]);
  CheckFlows();
  CheckMatching();
  CheckEmission();
  CheckSteps();
  CheckResources(argv[1]);
  CheckAdditions(argv[1]);
  CheckReads();
  CheckCalls(argv[1]);
  CheckErrors();
  CheckEffects();
  CheckTypes();
  const std::filesystem::path folder = argv[1];
  CheckBroken(kWhole, {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "dxvk3_3.spvasm"), {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "calls_4.spvasm"), {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "material.spvasm"), {ReadText(folder.parent_path().parent_path() / "recipes" / "spirv_material_hdr.recipe.yml")});
  if (failures == 0) std::cout << "spirv_recipe_test passed\n";
  return failures == 0 ? 0 : 1;
}
