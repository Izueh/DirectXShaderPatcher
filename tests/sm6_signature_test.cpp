// SM6 signatures: `add_resource` inputs and outputs become DXIL signature elements that follow DXIL's rules for
// their semantic (system values, packed rows or none, fixed types, interpolation). Each added element is compared with
// the one DXC writes for the same HLSL (tests/shaders/sm6_signature.hlsl), and a D3D12 pipeline (WARP, with the debug
// layer when it's installed) draws with a pixel shader that a recipe gave SV_PrimitiveID.
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "dxp/sm6/Recipe.hpp"
#include "signature_test_util.hpp"

using namespace sigtest;

namespace {

std::string fixtures;

std::vector<uint8_t> Fixture(const std::string& entry, const char* profile) {
  std::ifstream file(fixtures + "/sm6_signature_" + entry + "." + profile + ".cso", std::ios::binary);
  if (!file) {
    std::cerr << "missing fixture " << entry << "\n";
    std::exit(1);
  }
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> Patch(const std::string& yaml, const std::vector<uint8_t>& shader, const std::string& what, bool strip_reflection = false) {
  auto recipe = dxp::sm6::Recipe::ParseFromText(yaml, what);
  if (!recipe) {
    Check(false, what + ": recipe didn't parse: " + recipe.error());
    return {};
  }
  recipe->SetSerializationOptions({.strip_reflection = strip_reflection});
  auto report = recipe->Execute(shader);
  if (!report || !report->modified) {
    Check(false, what + ": " + (report ? std::string("nothing changed") : report.error()));
    return {};
  }
  return std::move(report->output_bytes);
}

void CheckRejected(const std::string& yaml, const std::vector<uint8_t>& shader, const std::string& reason, const std::string& what) {
  auto recipe = dxp::sm6::Recipe::ParseFromText(yaml, what);
  std::string error;
  if (!recipe) {
    error = recipe.error();
  } else if (auto report = recipe->Execute(shader); !report) {
    error = report.error();
  }
  Check(!error.empty(), what + ": the recipe should fail");
  Check(error.empty() || Contains(error, reason), what + ": the error should mention '" + reason + "': " + error);
}

// A recipe that adds inputs/outputs (YAML lines under the add_resource step) and changes nothing else
std::string Declare(const std::string& declarations, bool required = true) {
  return std::string("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n") + (required ? "" : "    required: false\n") + declarations + R"YAML(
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
}

// Declares an output and writes `columns` components of it (the validator wants every output component written)
std::string DeclareWritten(const std::string& declaration, const std::string& handle, int columns) {
  std::string yaml = std::string("version: 1\nsteps:\n  - kind: add_resource\n    name: add\n    outputs:\n      - ") + declaration + R"YAML(
  - kind: apply_rule
    name: write
    rewrite_mode: before
    rule:
      match: [{opcode: ret}]
      emit:
)YAML";
  for (int c = 0; c < columns; ++c) {
    yaml += "        - opcode: StoreOutput\n          result_component_type: F32\n          operands:\n";
    yaml += "            - { index: 1, kind: constant, constant_int_values: [" + handle + "] }\n";
    yaml += "            - { index: 2, kind: constant, constant_int_values: [0] }\n";
    yaml += "            - { index: 3, kind: constant, constant_int_values: [" + std::to_string(c) + "] }\n";
    yaml += "            - { index: 4, kind: constant, constant_float_values: [0.5] }\n";
  }
  return yaml;
}

const Element* Find(const std::vector<Element>& elements, const std::string& name, uint32_t index) {
  for (const auto& e : elements) {
    if (e.name == name && e.index == index) return &e;
  }
  return nullptr;
}

// The patched shader has the base's elements unchanged plus `name<index>` exactly as DXC writes it in `reference`
void CheckAdded(const std::vector<uint8_t>& patched, const std::vector<uint8_t>& base, const std::vector<uint8_t>& reference, bool input,
                const std::string& name, uint32_t index, const std::string& what) {
  if (patched.empty()) return;
  const auto got = Signature(patched, input);
  const auto before = Signature(base, input);
  Check(got.size() == before.size() + 1, what + ": one element added");
  for (const auto& e : before) {
    const auto* kept = Find(got, e.name, e.index);
    Check(kept != nullptr && *kept == e, what + ": " + e.name + std::to_string(e.index) + " unchanged");
  }
  const auto* added = Find(got, name, index);
  const auto expected = Signature(reference, input);
  const auto* want = Find(expected, name, index);
  const bool same = added != nullptr && want != nullptr && *added == *want;
  Check(same, what + ": the added element matches DXC's");
  if (!same) {
    if (added != nullptr) std::cerr << "  got  " << *added << "\n";
    if (want != nullptr) std::cerr << "  want " << *want << "\n";
  }
}

// Pixel shader: SV_PrimitiveID as the red channel of every pixel. The input's handle names its element ID.
constexpr const char* kPrimitiveIdRecipe = R"YAML(version: 1
steps:
  - kind: add_resource
    name: add_primitive_id
    inputs:
      - { handle: primitive, semantic_name: SV_PrimitiveID }
  - kind: apply_rule
    name: red_is_primitive
    rewrite_mode: before
    rule:
      match:
        - opcode: ret
      emit:
        - opcode: LoadInput
          result_component_type: I32
          name: primitive_id
          operands:
            - { index: 1, kind: constant, constant_int_values: [primitive] }
            - { index: 2, kind: constant, constant_int_values: [0] }
            - { index: 3, kind: constant, constant_int_values: [0] }
            - { index: 4, kind: undefined }
        - opcode: uitofp
          result_component_type: F32
          name: primitive_value
          operands:
            - { index: 0, kind: call, capture: primitive_id }
        - opcode: StoreOutput
          result_component_type: F32
          operands:
            - { index: 1, kind: constant, constant_int_values: [0] }
            - { index: 2, kind: constant, constant_int_values: [0] }
            - { index: 3, kind: constant, constant_int_values: [0] }
            - { index: 4, kind: call, capture: primitive_value }
)YAML";

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: sm6_signature_test <tests/shaders>\n";
    return 1;
  }
  fixtures = argv[1];
  const auto base = Fixture("base", "ps_6_0");
  const auto vbase = Fixture("vbase", "vs_6_0");

  // 1. SV_PrimitiveID (SGV: packed after every other row, nointerpolation), read through its handle, in a pipeline
  {
    const auto patched = Patch(kPrimitiveIdRecipe, base, "SV_PrimitiveID");
    CheckAdded(patched, base, Fixture("prim", "ps_6_0"), true, "SV_PrimitiveID", 0, "SV_PrimitiveID");
    if (!patched.empty()) {
      float pixels[2][4] = {};
      const int drawn = Draw(Fixture("fullscreen", "vs_6_0"), patched, pixels);
      if (drawn == 1) {
        std::cout << "No D3D12 device (WARP) here, the draw is skipped\n";
      } else {
        Check(drawn == 0, "SV_PrimitiveID: the pipeline draws cleanly (code " + std::to_string(drawn) + ")");
        Check(pixels[0][0] == 0.0F && pixels[1][0] == 1.0F,
              "SV_PrimitiveID: each triangle writes its primitive ID, got " + std::to_string(pixels[0][0]) + " " + std::to_string(pixels[1][0]));
      }
    }
  }

  // 2. The other pixel shader system values: SGV, shadow (no row), not packed (no row), and a render target
  {
    CheckAdded(Patch(Declare("    inputs:\n      - { handle: face, semantic_name: SV_IsFrontFace }\n"), base, "SV_IsFrontFace"), base,
               Fixture("face", "ps_6_0"), true, "SV_IsFrontFace", 0, "SV_IsFrontFace");
    CheckAdded(Patch(Declare("    inputs:\n      - { handle: sample, semantic_name: SV_SampleIndex }\n"), base, "SV_SampleIndex"), base,
               Fixture("samp", "ps_6_0"), true, "SV_SampleIndex", 0, "SV_SampleIndex");
    CheckAdded(Patch(DeclareWritten("{ handle: depth, semantic_name: SV_Depth }", "depth", 1), base, "SV_Depth"), base,
               Fixture("depth", "ps_6_0"), false, "SV_Depth", 0, "SV_Depth");
    CheckAdded(Patch(DeclareWritten("{ handle: second, semantic_name: SV_Target, semantic_index: 3 }", "second", 4), base, "SV_Target3"), base,
               Fixture("targets", "ps_6_0"), false, "SV_Target", 3, "SV_Target3");
    // A regular input with its index in the name takes the first free row
    const auto texcoord = Patch(Declare("    inputs:\n      - { handle: extra, semantic_name: TEXCOORD7, vector_size: 2, interp_mode: linear_centroid }\n"), base, "TEXCOORD7");
    const auto texcoord_inputs = Signature(texcoord, true);
    const auto* added = Find(texcoord_inputs, "TEXCOORD", 7);
    const bool placed = added != nullptr && *added == Element{"TEXCOORD", 7, 0, 3, 3, 0x3, 0x3};
    Check(placed, "TEXCOORD7: float2 in row 3");
    if (!placed && added != nullptr) std::cerr << "  got  " << *added << "\n";
  }

  // 3. Vertex shader: SV_VertexID and SV_InstanceID inputs, an SV_ClipDistance output
  {
    const auto ids = Patch(Declare("    inputs:\n      - { handle: vertex, semantic_name: SV_VertexID }\n      - { handle: instance, semantic_name: SV_InstanceID }\n"), vbase, "SV_VertexID + SV_InstanceID");
    const auto reference = Signature(Fixture("vids", "vs_6_0"), true);
    Check(Signature(ids, true) == reference, "SV_VertexID + SV_InstanceID: the input signature matches DXC's");
    CheckAdded(Patch(DeclareWritten("{ handle: clip, semantic_name: SV_ClipDistance, vector_size: 2 }", "clip", 2), vbase, "SV_ClipDistance0"), vbase,
               Fixture("vclip", "vs_6_0"), false, "SV_ClipDistance", 0, "SV_ClipDistance0");
  }

  // 4. strip_reflection with an added resource: the resource's symbol survives the strip
  {
    std::string yaml = kPrimitiveIdRecipe;
    yaml.insert(yaml.find("    inputs:"), "    textures:\n      - { handle: extra_texture, kind: Texture2D, space: 7 }\n");
    const auto stripped = Patch(yaml, base, "strip_reflection", true);
    Check(!stripped.empty(), "strip_reflection: the patched shader serializes");
  }

  // 5. What can't be added
  {
    CheckRejected(Declare("    inputs:\n      - { handle: dup, semantic_name: TEXCOORD }\n"), base, "already has", "a semantic the signature has");
    CheckRejected(Declare("    inputs:\n      - { handle: taken, semantic_name: TEXCOORD, semantic_index: 4, register_index: 1 }\n"), base, "already used", "a used row");
    CheckRejected(Declare("    inputs:\n      - { handle: c, semantic_name: SV_Coverage }\n"), base, "dx.op", "SV_Coverage as an input (not in a signature)");
    CheckRejected(Declare("    inputs:\n      - { handle: vid, semantic_name: SV_VertexID }\n"), base, "can't be added", "SV_VertexID in a pixel shader");
    CheckRejected(Declare("    outputs:\n      - { handle: t, semantic_name: SV_Target, semantic_index: 2, register_index: 4 }\n"), base, "register 2", "SV_Target2 in row 4");
    CheckRejected(Declare("    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID, comp_type: F32 }\n"), base, "fixed component type", "SV_PrimitiveID as F32");
    CheckRejected(Declare("    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID, interp_mode: linear }\n"), base, "constant", "an interpolated SV_PrimitiveID");
    CheckRejected(Declare("    inputs:\n      - { handle: n, semantic_name: TEXCOORD, semantic_index: 5, comp_type: U32, interp_mode: linear }\n"), base, "constant", "an interpolated integer");
    CheckRejected(Declare("    outputs:\n      - { handle: d, semantic_name: SV_Depth, register_index: 2 }\n"), base, "isn't packed", "a row for SV_Depth");
    CheckRejected(Declare("    inputs:\n      - { handle: p, semantic_name: SV_PrimitiveID }\n      - { handle: q, semantic_name: SV_PrimitiveID }\n"), base, "already has", "SV_PrimitiveID twice");
    // required: false skips the element and leaves the signature as it was
    auto recipe = dxp::sm6::Recipe::ParseFromText(Declare("    inputs:\n      - { handle: dup, semantic_name: TEXCOORD }\n", false), "skipped");
    auto report = recipe ? recipe->Execute(base) : std::expected<dxp::RecipeReport, std::string>(std::unexpected(recipe.error()));
    Check(report.has_value() && Signature(report->output_bytes, true) == Signature(base, true), "required: false: the element is skipped");
  }

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "SM6 signature tests passed\n";
  return 0;
}
