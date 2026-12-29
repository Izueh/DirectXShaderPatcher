// Docs test for SPIR-V recipes.
//
// Every YAML example in the docs must parse and run on a shader without an error.
// An example that shows only a part of a recipe is first completed to a whole one.

#include <filesystem>
#include <iostream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "tests/helper/SpirvRecipeHelper.hpp"

using spirv_test::Bytes;
using spirv_test::Check;
using spirv_test::ReadText;

namespace {

struct Example {
  std::string place;
  std::string yaml;
};

std::vector<Example> ExamplesOf(const std::filesystem::path& page) {
  std::vector<Example> examples;
  std::istringstream text(ReadText(page));
  std::string line;
  bool inside = false;
  for (size_t number = 1; std::getline(text, line); ++number) {
    if (line.ends_with('\r')) line.pop_back();
    if (!inside && line == "```yaml") {
      inside = true;
      examples.push_back({page.filename().string() + ":" + std::to_string(number), ""});
    } else if (inside && line == "```") {
      inside = false;
    } else if (inside) {
      examples.back().yaml += line + "\n";
    }
  }
  return examples;
}

std::string Indent(const std::string& text, size_t spaces) { return std::regex_replace(text, std::regex("(^|\n)(?=[^\n])"), "$1" + std::string(spaces, ' ')); }

/// @brief Collects the names that follow `key` in the YAML text.
std::set<std::string> NamesOf(const std::string& yaml, const std::string& key) {
  const std::regex name("\\b" + key + ": ([a-z_]+)");
  std::set<std::string> names;
  for (auto found = std::sregex_iterator(yaml.begin(), yaml.end(), name); found != std::sregex_iterator(); ++found) names.insert((*found)[1]);
  return names;
}

/// @brief Builds a match that provides the captures a standalone `emit` refers to.
std::string MatchFor(const std::string& emit) {
  const std::set<std::string> made = NamesOf(emit, "name");
  const std::set<std::string> replaced = NamesOf(emit, "replace_captured");
  std::string operands;
  for (const std::string& name : NamesOf(emit, "capture")) {
    if (!made.contains(name)) operands += (operands.empty() ? "{capture: " : ", {capture: ") + name + "}";
  }
  return "match: {opcode: GLSL.FMix" + (replaced.empty() ? "" : ", capture: " + *replaced.begin()) + ", operands: [" + operands + "]}\n";
}

/// @brief Completes an example to a whole recipe. Returns an empty string when the
/// example is not for SPIR-V recipes.
std::string RecipeFrom(const std::string& yaml) {
  const std::string start = "version: 1\nenv: {added_set: 7}\nsteps:\n";
  const std::string resources = "  - kind: add_resource\n    name: resources\n    textures: [{handle: lut}]\n    samplers: [{handle: linear_clamp}]\n";
  const std::string rule = "  - kind: apply_rule\n    name: example\n    rule:\n";
  if (yaml.starts_with("version:")) return yaml;
  if (yaml.starts_with("meta:")) return yaml + start + "  - {kind: check_opcode_count, name: count, opcodes: [FMul]}\n";
  if (yaml.starts_with("- kind:")) return start + Indent(yaml, 2);
  if (yaml.starts_with("rule:")) return start + "  - kind: apply_rule\n    name: example\n" + Indent(yaml, 4);
  if (yaml.starts_with("match:")) return start + rule + Indent(yaml, 6);
  if (yaml.starts_with("emit:")) return start + resources + rule + Indent(MatchFor(yaml) + yaml, 6);
  // `vector_width` marks an SM6 example: SPIR-V recipes declare a format instead.
  if ((yaml.starts_with("textures:") || yaml.starts_with("uavs:") || yaml.starts_with("inputs:") || yaml.starts_with("cbuffers:")) && !yaml.contains("vector_width")) return start + "  - kind: add_resource\n    name: example\n" + Indent(yaml, 4);
  return {};
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: spirv_docs_test <docs>\n";
    return 1;
  }
  const std::filesystem::path docs = argv[1];
  // A clamp of the whole color, so that the rules with `feeds` match and emit.
  const Bytes module = spirv_test::Assemble(spirv_test::Module(spirv_test::Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %clamped\n")));
  const auto check = [&](const std::string& page, size_t others) {
    const std::vector<Example> examples = ExamplesOf(docs / page);
    Check(examples.size() > others, page + " should have SPIR-V examples");
    for (const Example& example : examples) {
      const std::string yaml = RecipeFrom(example.yaml);
      if (yaml.empty()) {
        Check(others-- > 0, example.place + ": the example should be a known part of a SPIR-V recipe");
        continue;
      }
      const auto report = spirv_test::Run(yaml, module);
      Check(report.has_value(), example.place + ": " + (report ? "" : report.error()));
    }
    Check(others == 0, page + " should have the expected number of SM5 and SM6 examples");
  };
  check("spirv_recipe_schema.md", 0);
  check("spirv_resources.md", 0);
  check("resource_declarations.md", 3);
  return spirv_test::failures == 0 ? 0 : 1;
}
