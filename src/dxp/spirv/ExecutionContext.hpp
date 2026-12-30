#pragma once

#include <any>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <dxp/ExportTypes.hpp>
#include <dxp/sm6/ResourceTypes.hpp>
#include "dxp/Logging.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/DeclareFunctionStep.hpp"
#include "dxp/VariableStore.hpp"

namespace dxp::spirv {

/// @brief A captured value. Its instructions stay in the module until the recipe is done,
/// even when the value was replaced, so that later steps can consume it.
struct CapturedValue {
  std::vector<Component> components;
  bool ambiguous = false;  ///< The rule matched several times with different values.
};

/// @brief A resource declared by an add_resource step: a variable the recipe added, or an
/// input or output the shader had already.
struct AddedResource {
  BindingClass binding_class = BindingClass::Unknown;
  uint32_t variable = 0;
  uint32_t storage = 0;  ///< Storage class, also needed for the types of pointers into the variable.
  uint32_t type = 0;     ///< Type id of the variable's pointee, or of the value at `path` for an input or output.
  /// @brief Indices of an input or output in its variable (e.g. a member of gl_PerVertex,
  /// the first element of SampleMask). Empty for the whole variable.
  std::vector<uint32_t> path;
  /// @brief Whether the input or output is the shader's own. An added output has to be
  /// written by the recipe, the shader's own does not.
  bool own = false;

  // Textures and UAVs.
  uint32_t scalar = 0;    ///< Component type id. Raw and structured buffers are declared as uint, so other types are bitcast.
  bool writable = false;  ///< Whether it is a UAV. A raw or structured buffer is decorated NonWritable otherwise.
  /// @brief Decorated with Coherent, except in a module with the Vulkan memory model, which
  /// does not allow the decoration. There each access needs availability and visibility
  /// operands instead.
  bool globally_coherent = false;

  dxp::CBufferLayout layout;  ///< Layout of a cbuffer. Field i is member i of its structure.
};

/// @brief An emitted LoadOutput, kept to check that the output is written before it.
struct OutputRead {
  std::string name;  ///< Handle or capture name, for the error message.
  std::vector<Component> components;
};

/// @brief Maps a traced value to the parameters and call results that pass it between
/// functions. An emit outside of the function that defines the value consumes one of
/// these instead.
using Aliases = std::map<Component, std::vector<Component>>;

using CaptureStore = std::unordered_map<std::string, CapturedValue>;

/// @brief Unified execution context for SPIR-V recipe step execution.
struct ExecutionContext : VariableStore {
  ShaderProgram program;

  uint32_t major_version = 0;  ///< SPIR-V version.
  uint32_t minor_version = 0;

  bool program_modified = false;

  CaptureStore captures;                                                        ///< Persists across steps, keyed by capture name.
  Aliases aliases;                                                              ///< Valid until the module changes.
  std::unordered_map<std::string, AddedResource> resources;                     ///< By handle.
  std::set<std::pair<uint32_t, uint32_t>> chosen_bindings;                      ///< Sets and bindings assigned by DXP. Later declarations cannot share them.
  std::vector<OutputRead> output_reads;                                         ///< Checked at the end of the recipe, as any rule can add the store that precedes a read.
  std::unordered_map<std::string, const step::DeclareFunctionStep*> functions;  ///< Functions whose declare_function step ran. Owned by the recipe.

  std::unordered_map<std::string, dxp::ResourceUsage> resource_exports;
  std::unordered_map<std::string, dxp::ImmediateValue> immediate_exports;
  std::unordered_map<std::string, dxp::ResourceBinding> resource_bindings;
  std::unordered_map<std::string, std::any> results;  ///< For dot-notation resolution.

  dxp::LogContext logger;
};

}  // namespace dxp::spirv
