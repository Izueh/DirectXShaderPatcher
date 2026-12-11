#include <any>
#include <cstddef>
#include <cstdint>
#include <dxp/sm5/step/AddResourceStep.hpp>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include "dxp/Condition_impl.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/ResultFieldTraits.hpp"
#include "dxp/sm5/Model.hpp"
#include "dxp/sm5/step/AddResourceStep_impl.hpp"
#include "dxp/StepConcept.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

#include "d3d11TokenizedProgramFormat.hpp"
#include "dxp/sm5/ExecutionContext.hpp"
#include "dxp/sm5/ShaderProgram.hpp"

namespace dxp::sm5::step {
using namespace dxp::sm5::model;

constexpr uint32_t kMaxTextureBindPoint = 127;
constexpr uint32_t kMaxCBufferBindPoint = 14;
constexpr uint32_t kMaxSamplerBindPoint = 15;
constexpr uint32_t kMaxUavBindPoint = 63;
constexpr uint32_t kMaxInputBindPoint = 31;
constexpr uint32_t kMaxOutputBindPoint = 7;

namespace {
// D3D_SRV_DIMENSION of a declaration's dimension
uint32_t SrvDimension(model::ResourceDimension dimension) {
  switch (dimension) {
    case model::ResourceDimension::Buffer:           return 1;
    case model::ResourceDimension::Texture1D:        return 2;
    case model::ResourceDimension::Texture1DArray:   return 3;
    case model::ResourceDimension::Texture2D:        return 4;
    case model::ResourceDimension::Texture2DArray:   return 5;
    case model::ResourceDimension::Texture2DMS:      return 6;
    case model::ResourceDimension::Texture2DMSArray: return 7;
    case model::ResourceDimension::Texture3D:        return 8;
    case model::ResourceDimension::TextureCube:      return 9;
    case model::ResourceDimension::TextureCubeArray: return 10;
    default:                                         return 1;
  }
}

bool Multisampled(model::ResourceDimension dimension) {
  return dimension == model::ResourceDimension::Texture2DMS || dimension == model::ResourceDimension::Texture2DMSArray;
}

// How each added declaration is described in RDEF (as FXC describes the HLSL resource it declares as): float4
// textures and typed UAVs, byte address and structured buffers, cbuffers with their fields, samplers
ResourceReflection ReflectionOf(const AddResourceStep::TextureDecl& d) {
  return {.cls = sm51::RegClass::Resource, .input_type = 2, .return_type = 5, .dimension = SrvDimension(d.dimension), .samples = Multisampled(d.dimension) ? 0U : UINT32_MAX, .flags = 12};
}
ResourceReflection ReflectionOf(const AddResourceStep::RawResourceDecl&) {
  return {.cls = sm51::RegClass::Resource, .input_type = 7, .return_type = 6, .dimension = 1};
}
ResourceReflection ReflectionOf(const AddResourceStep::StructuredResourceDecl& d) {
  return {.cls = sm51::RegClass::Resource, .input_type = 5, .return_type = 6, .dimension = 1, .samples = d.structure_stride};
}
ResourceReflection ReflectionOf(const AddResourceStep::CBufferDecl& d) {
  ResourceReflection r{.cls = sm51::RegClass::CBuffer, .input_type = 0, .cbuffer_size = d.elements * 16};
  if (d.layout) r.fields = d.layout->fields;
  return r;
}
ResourceReflection ReflectionOf(const AddResourceStep::SamplerDecl& d) {
  return {.cls = sm51::RegClass::Sampler, .input_type = 3, .flags = d.mode == AddResourceStep::SamplerMode::Comparison ? 2U : 0U};
}
ResourceReflection ReflectionOf(const AddResourceStep::UavDecl& d) {
  switch (d.kind) {
    case AddResourceStep::UavKind::Raw: return {.cls = sm51::RegClass::Uav, .input_type = 8, .return_type = 6, .dimension = 1};
    case AddResourceStep::UavKind::Structured:
      return {.cls = sm51::RegClass::Uav, .input_type = d.has_order_preserving_counter ? 11U : 6U, .return_type = 6, .dimension = 1, .samples = d.structure_stride};
    default: return {.cls = sm51::RegClass::Uav, .input_type = 4, .return_type = 5, .dimension = SrvDimension(d.dimension), .samples = UINT32_MAX, .flags = 12};
  }
}

// Describe an added declaration in the reflection, where it really lives
template <typename Decl>
void Reflect(ShaderProgram& program, const Decl& decl, uint32_t space, uint32_t real_register) {
  auto reflection = ReflectionOf(decl);
  reflection.name = decl.handle;
  reflection.space = space;
  reflection.register_index = real_register;
  program.AddResourceReflection(std::move(reflection));
}

/// The fields an input and an output declaration share, for adding either to the shader and its signature.
struct SignatureDeclView {
  const std::string& handle;
  std::optional<uint32_t> register_index;
  std::optional<bool> reverse_bind;
  const std::string& semantic_name;
  uint32_t semantic_index;
  std::optional<dxp::ComponentType> comp_type;
  std::optional<uint32_t> vector_size;
  model::InterpolationMode interpolation;
};
}  // namespace

dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::TextureDecl& decl) {
  return {.dimension = decl.dimension};
}
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::RawResourceDecl&) {
  return {.dimension = dxp::ResourceDimension::RawBuffer};
}
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::StructuredResourceDecl& decl) {
  return {.dimension = dxp::ResourceDimension::StructuredBuffer, .structure_stride = decl.structure_stride};
}
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::CBufferDecl& decl) {
  return {.cbuffer = decl.layout};
}
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::SamplerDecl&) {
  return {};
}
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::UavDecl& decl) {
  switch (decl.kind) {
    case AddResourceStep::UavKind::Raw:        return {.dimension = dxp::ResourceDimension::RawBuffer};
    case AddResourceStep::UavKind::Structured: return {.dimension = dxp::ResourceDimension::StructuredBuffer, .structure_stride = decl.structure_stride};
    default:                                   return {.dimension = decl.dimension};
  }
}

std::vector<dxp::ResourceDeclaration> Declarations(const AddResourceStep& step) {
  std::vector<dxp::ResourceDeclaration> out;
  const bool conditional = step.condition.has_value() || !step.required;
  const auto add = [&](dxp::BindingClass binding_class, const auto& decls) {
    for (const auto& decl : decls) {
      // No space written means space 0; only an env variable leaves it unknown until execution
      const std::optional<uint32_t> space = decl.space.has_value() ? decl.space
                                            : decl.space_variable.empty() ? std::optional<uint32_t>(0U)
                                                                          : std::nullopt;
      out.push_back({.step = step.name, .handle = decl.handle, .binding_class = binding_class, .register_index = decl.register_index,
                     .space = space, .type = TypeInfoOf(decl), .conditional = conditional, .meta = decl.meta});
    }
  };
  add(dxp::BindingClass::Texture, step.textures);
  add(dxp::BindingClass::RawResource, step.raw_resources);
  add(dxp::BindingClass::StructuredResource, step.structured_resources);
  add(dxp::BindingClass::CBuffer, step.cbuffers);
  add(dxp::BindingClass::Sampler, step.samplers);
  add(dxp::BindingClass::Uav, step.uavs);
  return out;
}

std::expected<dxp::AddResourceResults, std::string> Execute(const AddResourceStep& step, ExecutionContext& ctx) {
  dxp::AddResourceResults result;
  bool changed = false;

  if (step.update_metadata && !ctx.program.HasResourceReflection() &&
      (!step.textures.empty() || !step.raw_resources.empty() || !step.structured_resources.empty() || !step.cbuffers.empty() || !step.samplers.empty() || !step.uavs.empty())) {
    ctx.logger.Log(LogLevel::Warning, "add_resource: the shader has no RDEF; the reflection will describe the added resources only");
  }

  const auto fail_or_warn = [&](const std::string& message) -> bool {
    if (step.required) return false;
    ctx.logger.Log(LogLevel::Warning, message + " — skipped (required: false)");
    return true;
  };

  auto add_new_binding = [&](dxp::BindingClass kind, const std::string& handle, uint32_t bind_point,
                             dxp::ResourceTypeInfo type = {}, const std::optional<dxp::MetaValue>& meta = std::nullopt,
                             uint32_t space = 0) {
    dxp::ResourceBinding binding;
    binding.binding_class = kind;
    binding.handle = handle;
    binding.register_index = bind_point;
    binding.space = space;
    binding.type = std::move(type);
    binding.meta = meta;
    ctx.resource_bindings[handle] = std::move(binding);
  };

  // The space of a declaration: its literal, or the value of its env variable, else 0
  const auto resolve_space = [&](const auto& decl) -> std::expected<uint32_t, std::string> {
    if (decl.space.has_value()) return *decl.space;
    if (decl.space_variable.empty()) return 0U;
    const PrimitiveValue* value = ctx.FindVariable(decl.space_variable);
    if (value == nullptr) {
      return std::unexpected("space variable '" + decl.space_variable + "' is not set");
    }
    const auto number = std::visit(
        [](const auto& v) -> std::optional<int64_t> {
          using V = std::decay_t<decltype(v)>;
          if constexpr (std::is_same_v<V, bool> || std::is_same_v<V, double>) {
            return std::nullopt;
          } else if constexpr (std::is_same_v<V, uint64_t>) {
            return v > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) ? std::nullopt : std::optional<int64_t>(static_cast<int64_t>(v));
          } else {
            return static_cast<int64_t>(v);
          }
        },
        *value);
    if (!number.has_value() || *number < 0 || *number > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
      return std::unexpected("space variable '" + decl.space_variable + "' is not a register space number");
    }
    return static_cast<uint32_t>(*number);
  };
  // Program registers of resources in another space are not limited to the 5.0 ranges
  constexpr uint32_t kMaxProgramRegister = 0xFFFFFFF;

  auto resolve_and_add = [&](const auto& decls, auto add_decl, auto find_next, auto& bindings,
                             dxp::BindingClass kind, uint32_t max_bind_point, const char* kind_name,
                             uint32_t* count_ptr, sm51::RegClass reg_class) -> std::expected<void, std::string> {
    for (const auto& decl : decls) {
      // update_metadata: the resource is described in RDEF under its handle. Checked first, so a failure leaves
      // no declaration behind.
      if (step.update_metadata) {
        if (auto reflectable = ctx.program.CheckResourceReflection(decl.handle); !reflectable) {
          const std::string message = std::string("add_resource: ") + kind_name + " '" + decl.handle + "': " + reflectable.error();
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
      }
      const auto space = resolve_space(decl);
      if (!space) {
        const std::string message = std::string("add_resource: ") + kind_name + " '" + decl.handle + "': " + space.error();
        if (!fail_or_warn(message)) return std::unexpected(message);
        continue;
      }
      if (*space != 0) {
        // Another space: the program gets a free register of its own, the real one is recorded as a
        // placement and Serialize writes the shader as SM5.1.
        if (ctx.sm51_upgrade == Sm51Upgrade::Never) {
          const std::string message = std::string("add_resource: ") + kind_name + " '" + decl.handle + "' is in space " + std::to_string(*space) +
                                      " which needs SM5.1: the recipe doesn't allow it (upgrade_to_sm51 is never, its default; set it to auto)";
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
        uint32_t real_register = 0;
        std::string place_error;
        if (!ctx.program.AllocatePlacedRegister(reg_class, *space, decl.register_index, decl.reverse_bind.value_or(false), max_bind_point,
                                                real_register, place_error)) {
          const std::string message = std::string("add_resource: ") + kind_name + " '" + decl.handle + "': " + place_error;
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
        const uint32_t program_register = ctx.program.FindFreeProgramRegister(reg_class);
        auto resolved = decl;
        resolved.register_index = program_register;
        std::string decl_error;
        if (!add_decl(resolved, program_register, kMaxProgramRegister, decl_error)) {
          const std::string message = std::string("add_resource: ") + kind_name + std::string(" '") + decl.handle + "': " + decl_error;
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
        ctx.program.placements[{reg_class, program_register}] = {*space, real_register};
        if (step.update_metadata) Reflect(ctx.program, decl, *space, real_register);
        const auto handle = decl.handle.empty() ? "" : decl.handle;
        bindings[handle] = program_register;  // emit refers to the program register
        add_new_binding(kind, handle, real_register, TypeInfoOf(decl), decl.meta, *space);
        ++(*count_ptr);
        changed = true;
        continue;
      }
      uint32_t bind_point = 0;
      if (decl.register_index.has_value()) {
        bind_point = *decl.register_index;
        if (bind_point > max_bind_point) {
          const std::string message = std::string("add_resource: register_index ") + std::to_string(bind_point) + std::string(" exceeds maximum ") + std::to_string(max_bind_point) + std::string(" for '") + kind_name + "'";
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
      } else {
        // Auto-bind: default takes the lowest free slot, but game shaders
        // commonly occupy the low registers, so that can collide with the game's
        // own bindings. reverse_bind takes the HIGHEST free slot (scan down
        // from the max) instead.
        const bool reverse = decl.reverse_bind.value_or(false);
        bind_point = reverse ? find_next(ctx.program, max_bind_point, true) : find_next(ctx.program, 0U, false);
        if (bind_point > max_bind_point) {
          const std::string message = std::string("add_resource: auto-bind exhausted for '") + kind_name + std::string("' — maximum bind point ") + std::to_string(max_bind_point);
          if (!fail_or_warn(message)) return std::unexpected(message);
          continue;
        }
      }
      std::string decl_error;
      if (!add_decl(decl, bind_point, max_bind_point, decl_error)) {
        const std::string message = std::string("add_resource: ") + kind_name + std::string(" '") + decl.handle + "': " + decl_error;
        if (!fail_or_warn(message)) return std::unexpected(message);
        continue;
      }
      if (step.update_metadata) Reflect(ctx.program, decl, 0, bind_point);
      const auto handle = decl.handle.empty() ? "" : decl.handle;
      bindings[handle] = bind_point;
      add_new_binding(kind, handle, bind_point, TypeInfoOf(decl), decl.meta);
      ++(*count_ptr);
      changed = true;
    }
    return {};
  };

  if (auto r = resolve_and_add(step.textures, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddTextureDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableTexture(preferred, from_high); }, ctx.Bindings(BindingClass::Texture), dxp::BindingClass::Texture, kMaxTextureBindPoint, "texture", &result.textures_added, sm51::RegClass::Resource); !r) {
    return std::unexpected(std::move(r.error()));
  }
  if (auto r = resolve_and_add(step.raw_resources, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddRawResourceDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableTexture(preferred, from_high); }, ctx.Bindings(BindingClass::RawResource), dxp::BindingClass::RawResource, kMaxTextureBindPoint, "raw_resource", &result.raw_resources_added, sm51::RegClass::Resource); !r) {
    return std::unexpected(std::move(r.error()));
  }
  if (auto r = resolve_and_add(step.structured_resources, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddStructuredResourceDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableTexture(preferred, from_high); }, ctx.Bindings(BindingClass::StructuredResource), dxp::BindingClass::StructuredResource, kMaxTextureBindPoint, "structured_resource", &result.structured_resources_added, sm51::RegClass::Resource); !r) {
    return std::unexpected(std::move(r.error()));
  }
  if (auto r = resolve_and_add(step.cbuffers, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddCBufferDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableCBuffer(preferred, from_high); }, ctx.Bindings(BindingClass::CBuffer), dxp::BindingClass::CBuffer, kMaxCBufferBindPoint, "cbuffer", &result.cbuffers_added, sm51::RegClass::CBuffer); !r) {
    return std::unexpected(std::move(r.error()));
  }
  if (auto r = resolve_and_add(step.samplers, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddSamplerDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableSampler(preferred, from_high); }, ctx.Bindings(BindingClass::Sampler), dxp::BindingClass::Sampler, kMaxSamplerBindPoint, "sampler", &result.samplers_added, sm51::RegClass::Sampler); !r) {
    return std::unexpected(std::move(r.error()));
  }
  if (auto r = resolve_and_add(step.uavs, [&](const auto& d, uint32_t bp, uint32_t max_bp, std::string& e) { return ctx.program.AddUavDeclaration(d, bp, max_bp, e); }, [&](const auto& p, unsigned preferred, bool from_high) { return p.FindNextAvailableUAV(preferred, from_high); }, ctx.Bindings(BindingClass::Uav), dxp::BindingClass::Uav, kMaxUavBindPoint, "uav", &result.uavs_added, sm51::RegClass::Uav); !r) {
    return std::unexpected(std::move(r.error()));
  }

  // Inputs and outputs. With update_metadata each also becomes an element of the shader's signature chunk, which
  // is what a pipeline links stages by: its register is chosen among the ones neither a declaration nor the
  // signature uses (the signature lists registers the code never declares), and a value the input assembler or
  // rasterizer generates goes after every other element, where the compiler puts it.
  // (MSVC 19.50 crashes compiling this as a generic lambda over both declaration types)
  const auto add_signature_decl = [&](bool input, const SignatureDeclView& decl,
                                      const std::function<bool(uint32_t, uint32_t&, std::string&)>& declare) -> std::expected<void, std::string> {
    const char* kind_name = input ? "input" : "output";
    // A vertex shader has 32 output registers; a pixel shader 8 render targets (the limit recipes have always had)
    const uint32_t max_bind_point = input || (step.update_metadata && ctx.program.program_type == ProgramType::VertexShader) ? kMaxInputBindPoint : kMaxOutputBindPoint;
    {
      const auto fail = [&](const std::string& why) -> bool {
        const std::string message = std::string("add_resource: ") + kind_name + " '" + decl.handle + "': " + why;
        return fail_or_warn(message);
      };
      std::optional<SignatureSemanticInfo> info;
      std::unordered_set<uint32_t> occupied;
      if (step.update_metadata) {
        auto resolved = ctx.program.ResolveSignatureSemantic(input, decl.semantic_name, decl.semantic_index, decl.comp_type, decl.vector_size, decl.interpolation);
        if (!resolved) {
          if (!fail(resolved.error())) return std::unexpected("add_resource: " + std::string(kind_name) + " '" + decl.handle + "': " + resolved.error());
          return {};
        }
        info = *resolved;
        auto listed = ctx.program.SignatureRegisters(input);
        if (!listed) {
          if (!fail(listed.error())) return std::unexpected("add_resource: " + std::string(kind_name) + " '" + decl.handle + "': " + listed.error());
          return {};
        }
        occupied.insert(listed->begin(), listed->end());
      }
      for (uint32_t r = 0; r <= max_bind_point; ++r) {
        const unsigned next = input ? ctx.program.FindNextAvailableInput(r, false) : ctx.program.FindNextAvailableOutput(r, false);
        if (next != r) occupied.insert(r);  // declared by the shader
      }

      uint32_t bind_point = 0;
      bool pinned = decl.register_index.has_value();
      if (pinned) {
        bind_point = *decl.register_index;
      } else if (info && !input && ctx.program.program_type == ProgramType::PixelShader) {
        bind_point = decl.semantic_index;  // SV_Target<n> is o<n>
        pinned = true;
      }
      if (pinned) {
        if (bind_point > max_bind_point) {
          const std::string message = "add_resource: register_index " + std::to_string(bind_point) + " exceeds maximum " + std::to_string(max_bind_point) + " for '" + kind_name + "'";
          if (!fail_or_warn(message)) return std::unexpected(message);
          return {};
        }
        if (info && !input && ctx.program.program_type == ProgramType::PixelShader && bind_point != decl.semantic_index) {
          const std::string why = "SV_Target" + std::to_string(decl.semantic_index) + " must be in register " + std::to_string(decl.semantic_index);
          if (!fail(why)) return std::unexpected("add_resource: " + std::string(kind_name) + " '" + decl.handle + "': " + why);
          return {};
        }
      } else if (info && info->system_generated) {
        uint32_t last = 0;
        bool any = false;
        for (uint32_t r = 0; r <= max_bind_point; ++r) {
          if (occupied.contains(r)) {
            last = r;
            any = true;
          }
        }
        bind_point = any ? last + 1 : 0;
      } else {
        const bool reverse = decl.reverse_bind.value_or(false);
        bind_point = reverse ? max_bind_point : 0U;
        while (bind_point <= max_bind_point && occupied.contains(bind_point)) {
          if (reverse) {
            if (bind_point == 0) {
              bind_point = max_bind_point + 1;
              break;
            }
            --bind_point;
          } else {
            ++bind_point;
          }
        }
      }
      if (bind_point > max_bind_point) {
        const std::string why = "auto-bind exhausted";
        if (!fail(why)) return std::unexpected("add_resource: auto-bind exhausted for '" + std::string(kind_name) + "'");
        return {};
      }

      // The declaration takes the chosen register; on a signature error it is taken back out
      const auto original_instructions = info ? ctx.program.instructions : std::vector<Instruction>{};
      std::string decl_error;
      const bool added = declare(max_bind_point, bind_point, decl_error);
      if (!added) {
        if (!fail(decl_error)) return std::unexpected("add_resource: " + std::string(kind_name) + " '" + decl.handle + "': " + decl_error);
        return {};
      }
      if (info) {
        SignatureElement element;
        element.semantic_name = decl.semantic_name;
        element.semantic_index = decl.semantic_index;
        element.system_value = info->system_value;
        element.comp_type = info->comp_type;
        element.register_index = bind_point;
        element.mask = (1U << info->vector_size) - 1U;
        if (auto appended = ctx.program.AppendSignatureElement(input, element); !appended) {
          ctx.program.instructions = original_instructions;
          if (!fail(appended.error())) return std::unexpected("add_resource: " + std::string(kind_name) + " '" + decl.handle + "': " + appended.error());
          return {};
        }
      }
      const auto handle = decl.handle.empty() ? "" : decl.handle;
      ctx.Bindings(input ? BindingClass::Input : BindingClass::Output)[handle] = bind_point;
      add_new_binding(input ? dxp::BindingClass::Input : dxp::BindingClass::Output, handle, bind_point);
      if (input) {
        ++result.inputs_added;
      } else {
        ++result.outputs_added;
      }
      changed = true;
    }
    return {};
  };
  for (const auto& d : step.inputs) {
    const SignatureDeclView view{d.handle, d.register_index, d.reverse_bind, d.semantic_name, d.semantic_index, d.comp_type, d.vector_size, d.interpolation_mode};
    auto added = add_signature_decl(true, view, [&](uint32_t max_bind_point, uint32_t& bind_point, std::string& error) {
      auto pinned = d;
      pinned.register_index = bind_point;
      return ctx.program.AddInputDeclaration(pinned, bind_point, max_bind_point, error);
    });
    if (!added) return std::unexpected(std::move(added.error()));
  }
  for (const auto& d : step.outputs) {
    const SignatureDeclView view{d.handle, d.register_index, d.reverse_bind, d.semantic_name, d.semantic_index, d.comp_type, d.vector_size, model::InterpolationMode::Undefined};
    auto added = add_signature_decl(false, view, [&](uint32_t max_bind_point, uint32_t& bind_point, std::string& error) {
      auto pinned = d;
      pinned.register_index = bind_point;
      return ctx.program.AddOutputDeclaration(pinned, bind_point, max_bind_point, error);
    });
    if (!added) return std::unexpected(std::move(added.error()));
  }

  if (!step.temps.empty()) {
    // Reuse pool model: template temps occupy a fixed block between the
    // shader's original temps and the add_resource temps.
    const uint32_t temp_base = ctx.program.temp_count + ctx.template_pool_size;
    uint32_t offset = 0;
    for (const auto& h : step.temps) {
      std::visit(
          [&](const auto& val) {
            using T = std::decay_t<decltype(val)>;
            if constexpr (std::is_same_v<T, std::string>) {
              ctx.Bindings(BindingClass::Temp)[val] = temp_base + offset;
              ++offset;
            } else {
              ctx.Bindings(BindingClass::Temp)[val.name] = temp_base + offset;
              offset += val.count;
            }
          },
          h);
    }
    ctx.program.temp_count += offset;
    result.temps_added = offset;
    changed = true;
    // Temp budget (plan rule 7): original + template pool + added temps must
    // fit the SM5 temp register file (r0..r255). The pool is final here (all
    // declare_template steps precede add_resource steps).
    const uint32_t kMaxTempRegisters = 256;
    const uint32_t total_temps = ctx.program.temp_count + ctx.template_pool_size;
    if (total_temps > kMaxTempRegisters) {
      const std::string message = "add_resource temps exceed the SM5 temp budget: "
                                  + std::to_string(ctx.reserved_temp_base) + " original"
                                  + " + " + std::to_string(ctx.template_pool_size) + " template pool"
                                  + " + " + std::to_string(ctx.program.temp_count - ctx.reserved_temp_base) + " added"
                                  + " = " + std::to_string(total_temps) + " > " + std::to_string(kMaxTempRegisters);
      if (!fail_or_warn(message)) return std::unexpected(message);
    }
  }

  if (ctx.program.temp_count > 0 || ctx.template_pool_size > 0) {
    ctx.program.EnsureTempDeclaration(ctx.template_pool_size);
  }

  if (changed) ctx.MarkProgramMutated();
  ctx.state[step.name] = true;
  ctx.results[step.name] = std::any(result);
  return result;
}

std::expected<void, std::string> Validate(const AddResourceStep& step, dxp::ValidationContext& ctx) {
  if (step.name.empty()) {
    return std::unexpected("add_resource step requires a name");
  }

  // Signature semantics: needed to update the signature chunks, meaningless without
  const auto validate_signature = [&](const auto& decls, const char* kind_name) -> std::expected<void, std::string> {
    for (const auto& d : decls) {
      const bool described = !d.semantic_name.empty() || d.semantic_index != 0 || d.comp_type.has_value() || d.vector_size.has_value();
      if (step.update_metadata && d.semantic_name.empty()) {
        return std::unexpected(std::string("add_resource: ") + kind_name + " '" + d.handle + "' needs a semantic_name with update_metadata");
      }
      if (!step.update_metadata && described) {
        return std::unexpected(std::string("add_resource: ") + kind_name + " '" + d.handle + "' has signature fields; set update_metadata: true on the step to write them");
      }
      if (d.vector_size && (*d.vector_size < 1 || *d.vector_size > 4)) {
        return std::unexpected(std::string("add_resource: ") + kind_name + " '" + d.handle + "' vector_size must be 1..4");
      }
      if (d.comp_type && *d.comp_type != dxp::ComponentType::F32 && *d.comp_type != dxp::ComponentType::U32 && *d.comp_type != dxp::ComponentType::I32) {
        return std::unexpected(std::string("add_resource: ") + kind_name + " '" + d.handle + "' comp_type must be F32, U32 or I32");
      }
    }
    return {};
  };
  if (auto r = validate_signature(step.inputs, "input"); !r) return r;
  if (auto r = validate_signature(step.outputs, "output"); !r) return r;

  for (const auto& d : step.uavs) {
    if (d.register_index.has_value()) {
      if (d.kind == AddResourceStep::UavKind::Raw) {
        return std::unexpected("add_resource: raw UAV does not support stride");
      }
    }
  }

  for (const auto& t : step.temps) {
    std::string error;
    std::visit(
        [&](const auto& val) {
          using T = std::decay_t<decltype(val)>;
          if constexpr (std::is_same_v<T, std::string>) {
            if (val.empty()) {
              error = "add_resource: temp handle must not be empty";
            } else if (ctx.template_param_names.contains(val)) {
              error = "add_resource: temp handle '" + val + "' collides with a declared template param";
            } else {
              ctx.handles.insert(val);
            }
          } else {
            if (val.name.empty()) {
              error = "add_resource: temp array name must not be empty";
            } else if (val.count == 0) {
              error = "add_resource: temp array count must be >= 1";
            } else if (ctx.template_param_names.contains(val.name)) {
              error = "add_resource: temp array name '" + val.name + "' collides with a declared template param";
            } else {
              ctx.handles.insert(val.name);
            }
          }
        },
        t);
    if (!error.empty()) return std::unexpected(std::move(error));
  }

  if (!ctx.names.insert(step.name).second) {
    return std::unexpected("duplicate SM5 name '" + step.name + "' reused by step");
  }

  auto declareHandles = [&ctx](const auto& decls) {
    for (const auto& d : decls) {
      if (!d.handle.empty()) ctx.handles.insert(d.handle);
    }
  };

  declareHandles(step.textures);
  declareHandles(step.raw_resources);
  declareHandles(step.structured_resources);
  declareHandles(step.cbuffers);
  declareHandles(step.samplers);
  declareHandles(step.uavs);
  declareHandles(step.inputs);
  declareHandles(step.outputs);

  if (auto r = ValidateCondition<typename std::decay_t<decltype(step)>::Results>(step.condition, ctx); !r) {
    return std::unexpected(r.error());
  }
  return {};
}

namespace {

/// Copies a YAML `space` (a number or an env variable name) onto a declaration.
template <typename Decl>
void ApplySpace(Decl& decl, const std::optional<std::variant<std::string, uint32_t>>& space) {
  if (!space.has_value()) return;
  if (const auto* number = std::get_if<uint32_t>(&*space)) {
    decl.space = *number;
  } else {
    decl.space_variable = std::get<std::string>(*space);
  }
}

}  // namespace

auto AddResourceData::Compile() const -> std::expected<AddResourceStep, std::string> {
  auto cond = condition.Compile();
  AddResourceStep step{};
  step.name = name;
  step.condition = cond;
  step.required = required;
  step.update_metadata = update_metadata;

  step.textures.reserve(textures.size());
  for (const auto& d : textures) {
    AddResourceStep::TextureDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    if (d.dimension.has_value()) decl.dimension = *d.dimension;
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    step.textures.push_back(std::move(decl));
  }
  step.raw_resources.reserve(raw_resources.size());
  for (const auto& d : raw_resources) {
    AddResourceStep::RawResourceDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    step.raw_resources.push_back(std::move(decl));
  }
  step.structured_resources.reserve(structured_resources.size());
  for (const auto& d : structured_resources) {
    if (d.stride == 0) {
      return std::unexpected("structured resource '" + d.handle + "' stride must be non-zero");
    }
    AddResourceStep::StructuredResourceDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    decl.structure_stride = d.stride;
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    step.structured_resources.push_back(std::move(decl));
  }
  step.cbuffers.reserve(cbuffers.size());
  for (const auto& d : cbuffers) {
    AddResourceStep::CBufferDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    if (d.elements.has_value()) decl.elements = *d.elements;
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    if (!d.fields.empty()) {
      // Fields are recipe-side layout only: DXBC addresses cb#[row].component, so the
      // layout sizes the declaration and resolves `{ name, field }` emit operands.
      auto layout = dxp::detail::BuildCBufferLayout(d.handle, {}, d.elements.value_or(0) * 16, d.fields);
      if (!layout) return std::unexpected("add_resource '" + name + "': " + layout.error());
      decl.elements = layout->size_in_bytes / 16;
      decl.layout = std::move(*layout);
    }
    step.cbuffers.push_back(std::move(decl));
  }
  step.samplers.reserve(samplers.size());
  for (const auto& d : samplers) {
    AddResourceStep::SamplerDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    if (d.mode.has_value()) decl.mode = *d.mode;
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    step.samplers.push_back(std::move(decl));
  }
  step.uavs.reserve(uavs.size());
  for (const auto& d : uavs) {
    AddResourceStep::UavDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    ApplySpace(decl, d.space);
    if (d.kind.has_value()) decl.kind = *d.kind;
    if (d.dimension.has_value()) decl.dimension = *d.dimension;
    decl.structure_stride = d.stride;
    if (d.globally_coherent.has_value()) decl.globally_coherent = *d.globally_coherent;
    if (d.has_counter.has_value()) decl.has_order_preserving_counter = *d.has_counter;
    decl.meta = dxp::detail::ToOptionalMetaValue(d.meta);
    step.uavs.push_back(std::move(decl));
  }
  step.inputs.reserve(inputs.size());
  for (const auto& d : inputs) {
    AddResourceStep::InputDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    if (d.interpolation.has_value()) {
      decl.interpolation_mode = *d.interpolation;
    }
    decl.semantic_name = d.semantic_name;
    decl.semantic_index = d.semantic_index;
    decl.comp_type = d.comp_type;
    decl.vector_size = d.vector_size;
    step.inputs.push_back(std::move(decl));
  }
  step.outputs.reserve(outputs.size());
  for (const auto& d : outputs) {
    AddResourceStep::OutputDecl decl{};
    decl.handle = d.handle;
    decl.register_index = d.register_index;
    decl.reverse_bind = d.reverse_bind;
    decl.semantic_name = d.semantic_name;
    decl.semantic_index = d.semantic_index;
    decl.comp_type = d.comp_type;
    decl.vector_size = d.vector_size;
    step.outputs.push_back(std::move(decl));
  }
  step.temps.reserve(temps.size());
  for (const auto& t : temps) {
    std::visit(
        [&](const auto& val) {
          AddResourceStep::TempHandle h;
          if constexpr (std::is_same_v<std::decay_t<decltype(val)>, std::string>) {
            h = val;
          } else {
            h = AddResourceStep::TempArrayDecl{val.name, val.count};
          }
          step.temps.push_back(std::move(h));
        },
        t);
  }
  return step;
}

std::string DescribeOutcome(const AddResourceStep&, const dxp::AddResourceResults& results,
                            const ExecutionContext& /*ctx*/) {
  std::vector<std::string> parts;
  const auto add_part = [&parts](uint32_t count, std::string_view name) {
    if (count > 0) parts.push_back(std::format("{} {}{}", count, name, count == 1 ? "" : "s"));
  };
  add_part(results.textures_added, "texture");
  add_part(results.raw_resources_added, "raw resource");
  add_part(results.structured_resources_added, "structured resource");
  add_part(results.cbuffers_added, "cbuffer");
  add_part(results.samplers_added, "sampler");
  add_part(results.uavs_added, "uav");
  add_part(results.inputs_added, "input");
  add_part(results.outputs_added, "output");
  add_part(results.temps_added, "temp");
  if (parts.empty()) {
    return "added nothing";
  }
  std::string message = "added ";
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) message += (i + 1 == parts.size()) ? " and " : ", ";
    message += parts[i];
  }
  return message;
}

static_assert(RecipeStep<AddResourceStep>);
static_assert(ExecutableStep<AddResourceStep, ExecutionContext>);

std::expected<void, std::string> ResolveCBufferReferences(AddResourceStep& step, dxp::detail::CBufferLayouts& layouts) {
  for (const auto& cbuffer : step.cbuffers) {
    if (cbuffer.layout) {
      layouts[cbuffer.handle] = *cbuffer.layout;
    } else {
      layouts.erase(cbuffer.handle);  // a redeclaration without fields hides the earlier layout
    }
  }
  return {};
}

}  // namespace dxp::sm5::step
