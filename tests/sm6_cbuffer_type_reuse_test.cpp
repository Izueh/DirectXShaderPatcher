// Cbuffer struct reuse test for dxp::sm6::Recipe and ShaderProgram.
//
// All patches on a thread share one LLVMContext, so a struct type outlives the
// patch that created it. A cbuffer with the same name but another layout must
// get its own struct, and repeating a patch must give the same bytes.
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "dxc/DXIL/DxilCBuffer.h"
#include "dxc/DXIL/DxilTypeSystem.h"
#include "dxp/sm6/Recipe.hpp"
#include "dxp/sm6/ShaderProgram.hpp"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/Support/raw_ostream.h"
#include "tests/helper/TestHelper.hpp"

namespace {

struct Case {
  std::string cbuffer_yaml;
  std::string expected_layout;        // DescribeCBuffer's result
  std::vector<uint8_t> first_output;  // Later patches must match it
};

// Describe the size, member types, names and offsets of the cbuffer in space 50.
std::string DescribeCBuffer(const dxp::sm6::ShaderProgram& program) {
  for (const auto& cbuffer : program.GetDxilModule()->GetCBuffers()) {
    if (cbuffer->GetSpaceID() != 50) continue;
    auto* type = llvm::dyn_cast<llvm::StructType>(cbuffer->GetHLSLType()->getPointerElementType());
    if (type == nullptr) return "not a struct";
    const auto* annotation = program.GetDxilModule()->GetTypeSystem().GetStructAnnotation(type);
    if (annotation == nullptr) return "no annotation";
    std::string text;
    llvm::raw_string_ostream stream(text);
    stream << "size=" << cbuffer->GetSize();
    for (unsigned i = 0; i < type->getNumElements(); ++i) {
      const auto& field = annotation->GetFieldAnnotation(i);
      stream << " " << *type->getElementType(i) << " " << field.GetFieldName() << "@" << field.GetCBufferOffset();
    }
    return stream.str();
  }
  return "no cbuffer in space 50";
}

bool CheckLayout(const std::string& layout, const std::string& expected, const std::string& what) {
  if (layout != expected) {
    std::cerr << "FAILED: " << what << "\n  got  " << layout << "\n  want " << expected << "\n";
    return false;
  }
  std::cout << "ok: " << what << "\n";
  return true;
}

// Add a cbuffer without fields and check it before serialization, because the
// validator rejects its array type.
bool AddAndCheck(const std::vector<uint8_t>& shader, unsigned size, const std::string& expected, const std::string& what) {
  dxp::sm6::ShaderProgram program;
  dxp::sm6::CBufferDesc desc;
  desc.name = "settings";
  desc.size_in_bytes = size;
  desc.binding.space = 50;
  auto added = dxp::sm6::ShaderProgram::FromBytes(shader, program);
  if (added) added = program.AddCBuffer(desc);
  return CheckLayout(added ? DescribeCBuffer(program) : added.error(), expected, what);
}

bool PatchAndCheck(const std::vector<uint8_t>& shader, Case& test, const std::string& what) {
  const std::string yaml = "version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    cbuffers:\n      - " + test.cbuffer_yaml + R"YAML(
  - kind: apply_rule
    name: touch
    rewrite_mode: before
    rule:
      match: [{opcode: ret}]
      emit:
        - opcode: add
          result_component_type: I32
          name: touched
          operands:
            - { index: 0, kind: constant, constant_int_values: [1] }
            - { index: 1, kind: constant, constant_int_values: [1] }
)YAML";
  auto recipe = dxp::sm6::Recipe::ParseFromText(yaml, what);
  if (!recipe) {
    std::cerr << "FAILED: " << what << ": " << recipe.error() << "\n";
    return false;
  }
  auto report = recipe->Execute(shader);
  if (!report) {
    std::cerr << "FAILED: " << what << ": " << report.error() << "\n";
    return false;
  }
  // Load the output into a fresh context, so structs left by earlier patches
  // can't affect the check.
  llvm::LLVMContext context;
  dxp::sm6::ShaderProgram program;
  auto loaded = dxp::sm6::ShaderProgram::FromBytes(report->output_bytes, program, context);
  if (!CheckLayout(loaded ? DescribeCBuffer(program) : loaded.error(), test.expected_layout, what)) return false;
  if (test.first_output.empty()) test.first_output = report->output_bytes;
  if (report->output_bytes != test.first_output) {
    std::cerr << "FAILED: " << what << ": the bytes differ from the first patch\n";
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv_) {
  const std::span<char*> args(argv_, static_cast<size_t>(argc));
  std::vector<uint8_t> shader;
  if (argc != 2 || !ReadFile(args[1], shader)) {
    std::cerr << "Usage: sm6_cbuffer_type_reuse_test <input.cso>\n";
    return 1;
  }
  const ScopedCoInitialize coinit;
  const dxp::sm6::DxcRuntime runtime;

  Case gain_scale{"{ handle: settings, space: 50, fields: [{ name: gain, type: F32 }, { name: scale, type: F32, width: 3 }] }",
                  "size=16 float gain@0 <3 x float> scale@4"};
  Case strength_frame{"{ handle: settings, space: 50, fields: [{ name: strength, type: F32 }, { name: frame_index, type: U32 }] }",
                      "size=16 float strength@0 i32 frame_index@4 i32 <padding>@8 i32 <padding>@12"};

  bool passed = true;
  passed &= AddAndCheck(shader, 16, "size=16 [4 x i32] Data@0", "no fields, 16 bytes");
  passed &= AddAndCheck(shader, 32, "size=32 [8 x i32] Data@0", "no fields, 32 bytes after 16");
  passed &= PatchAndCheck(shader, gain_scale, "gain and scale");
  passed &= PatchAndCheck(shader, gain_scale, "gain and scale again");
  passed &= PatchAndCheck(shader, strength_frame, "strength and frame_index after gain and scale");
  passed &= PatchAndCheck(shader, gain_scale, "gain and scale after strength and frame_index");
  passed &= PatchAndCheck(shader, strength_frame, "strength and frame_index again");
  return passed ? 0 : 1;
}
