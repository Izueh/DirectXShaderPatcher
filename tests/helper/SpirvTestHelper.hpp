#pragma once

#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "spirv-tools/libspirv.hpp"
#include "src/dxp/spirv/ShaderProgram.hpp"

// Shared helpers of the SPIR-V tests. SPIRV-Tools is the independent reference: it
// assembles the test modules and validates every patched result.
namespace spirv_test {

inline int failures = 0;

inline void Check(bool passed, std::string_view what) {
  if (passed) return;
  std::cerr << "FAILED: " << what << "\n";
  ++failures;
}

inline spvtools::MessageConsumer CollectInto(std::string& messages) {
  return [&messages](spv_message_level_t, const char*, const spv_position_t& position, const char* message) {
    messages += std::to_string(position.index) + ": " + message + "\n";
  };
}

inline std::vector<uint8_t> ToBytes(std::span<const uint32_t> words) {
  std::vector<uint8_t> bytes(words.size_bytes());
  if (!bytes.empty()) std::memcpy(bytes.data(), words.data(), bytes.size());
  return bytes;
}

inline std::vector<uint32_t> ToWords(std::span<const uint8_t> bytes) {
  std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
  if (!words.empty()) std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));
  return words;
}

/// @brief Assembles SPIR-V text. The default is SPIR-V 1.3, where the interface of
/// an entry point lists only its inputs and outputs.
inline std::vector<uint8_t> Assemble(const std::string& text, spv_target_env version = SPV_ENV_VULKAN_1_1) {
  std::vector<uint32_t> words;
  std::string messages;
  spvtools::SpirvTools tools(version);
  tools.SetMessageConsumer(CollectInto(messages));
  if (!tools.Assemble(text, &words)) {
    std::cerr << text << "\n"
              << messages;
    Check(false, "the test module should assemble");
  }
  return ToBytes(words);
}

/// @brief The oldest SPIR-V version, which some games ship, and one from 1.4 on, where
/// the interface of an entry point lists all global variables it uses.
inline constexpr spv_target_env kVersions[] = {SPV_ENV_UNIVERSAL_1_0, SPV_ENV_UNIVERSAL_1_6};

/// @brief Whether the module is valid for Vulkan.
inline bool IsValid(std::span<const uint8_t> bytes) {
  const std::vector<uint32_t> words = ToWords(bytes);
  spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_4);
  tools.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t&, const char*) {});
  return tools.Validate(words.data(), words.size());
}

/// @brief Fails the test when the module is not valid for Vulkan, and prints its
/// disassembly with the validator's messages.
inline void CheckValid(std::span<const uint8_t> bytes, std::string_view what) {
  const std::vector<uint32_t> words = ToWords(bytes);
  std::string messages;
  spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_4);
  tools.SetMessageConsumer(CollectInto(messages));
  if (tools.Validate(words.data(), words.size())) return;
  std::string text;
  static_cast<void>(tools.Disassemble(words, &text));
  std::cerr << text << messages;
  Check(false, std::string(what) + ": the module should be valid for Vulkan");
}

/// @brief Returns the id with this OpName, or 0 when there is none.
inline uint32_t Named(const dxp::spirv::ShaderProgram& program, std::string_view name) {
  for (const dxp::spirv::Instruction& instruction : program.Instructions()) {
    if (instruction.opcode != 5) continue;
    const auto text = std::as_bytes(instruction.operands.subspan(1));
    if (name == std::string_view(reinterpret_cast<const char*>(text.data()), text.size()).substr(0, name.size()) && text.size() > name.size() && text[name.size()] == std::byte{0}) {
      return instruction.operands[0];
    }
  }
  return 0;
}

}  // namespace spirv_test
