#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <dxp/ExportTypes.hpp>
#include "d3d11TokenizedProgramFormat.hpp"
#include "dxp/sm5/Model_impl.hpp"
#include "dxp/sm5/Sm51.hpp"
#include "dxp/sm5/step/AddResourceStep.hpp"

namespace dxp::sm5 {
using namespace dxp::sm5::model;

/// @brief DXBC shader program type. Mirrors @c D3D10_SB_TOKENIZED_PROGRAM_TYPE.
enum class ProgramType : std::uint32_t {
  PixelShader = 0,     ///< @c D3D10_SB_PIXEL_SHADER
  VertexShader = 1,    ///< @c D3D10_SB_VERTEX_SHADER
  GeometryShader = 2,  ///< @c D3D10_SB_GEOMETRY_SHADER
  HullShader = 3,      ///< @c D3D11_SB_HULL_SHADER
  DomainShader = 4,    ///< @c D3D11_SB_DOMAIN_SHADER
  ComputeShader = 5,   ///< @c D3D11_SB_COMPUTE_SHADER
};

/// @brief One element of an input or output signature chunk (ISGN/OSGN, ISG1/OSG1, OSG5).
struct SignatureElement {
  std::string semantic_name;
  uint32_t semantic_index = 0;
  /// The element's system value (D3D_NAME). Signatures record SV_Target as Undefined.
  SignatureSemantic system_value = SignatureSemantic::Undefined;
  dxp::ComponentType comp_type = dxp::ComponentType::F32;  ///< F32, U32 or I32.
  uint32_t register_index = 0;
  uint32_t mask = 0xF;  ///< Components of the register the element occupies.
};

/// @brief What a semantic means for a signature element of one stage, and how its declaration is written.
struct SignatureSemanticInfo {
  SignatureSemantic system_value = SignatureSemantic::Undefined;  ///< The element's D3D_NAME (SV_Target: Undefined).
  dxp::ComponentType comp_type = dxp::ComponentType::F32;
  uint32_t vector_size = 4;
  /// Declared with its NameToken (dcl_input_ps_siv/sgv, dcl_input_sgv, dcl_output_siv) rather than a plain dcl.
  bool named_declaration = false;
  /// Made by the input assembler or the rasterizer, not by the previous stage (SV_VertexID, SV_PrimitiveID, ...).
  /// The compiler places these after every other element.
  bool system_generated = false;
  InterpolationMode interpolation = InterpolationMode::Undefined;  ///< Pixel shader inputs only.
};

/// @brief How an added resource is described in the shader's reflection (RDEF), as D3D_SHADER_INPUT_BIND_DESC
/// fields. Bound where the resource really lives (its space and register), which RDEF names in SM5.1.
struct ResourceReflection {
  std::string name;
  sm51::RegClass cls = sm51::RegClass::Resource;
  uint32_t input_type = 0;   ///< D3D_SHADER_INPUT_TYPE
  uint32_t return_type = 0;  ///< D3D_RESOURCE_RETURN_TYPE
  uint32_t dimension = 0;    ///< D3D_SRV_DIMENSION
  uint32_t samples = 0;      ///< Sample count (-1 for a texture that isn't multisampled), or the structure stride.
  uint32_t flags = 0;        ///< D3D_SHADER_INPUT_FLAGS, without D3D_SIF_USERPACKED (added for 5.0).
  uint32_t space = 0;
  uint32_t register_index = 0;
  uint32_t cbuffer_size = 0;                ///< Constant buffers: bytes.
  std::vector<dxp::CBufferField> fields;    ///< Constant buffers: their variables, when declared with `fields`.
};

struct ShaderProgram {
 public:
  ShaderProgram() : program_type(ProgramType::PixelShader) {}
  ShaderProgram(const ShaderProgram&) = delete;
  ShaderProgram& operator=(const ShaderProgram&) = delete;
  ShaderProgram(ShaderProgram&& /*other*/) noexcept;
  ShaderProgram& operator=(ShaderProgram&& /*other*/) noexcept;
  ~ShaderProgram() = default;

  struct DxbcContainerHeader {
    uint32_t signature;
    uint32_t hash[4];
    uint32_t one;
    uint32_t total_size_in_bytes;
    uint32_t chunk_count;
  };

  enum class ChunkKind : std::uint8_t {
    None,
    Shader,
    RDEF,
    PSIO,
    VSIO,
    GSIO,
    DSIO,
    HSIO,
    CSIO,
    SBIO,
    STAT,
    INFO,
    Flags,
    Type,
    Unknown,
  };

  struct DxbcChunk {
    uint32_t four_cc{};
    ChunkKind kind = ChunkKind::Unknown;
    std::vector<uint8_t> data;
    uint32_t offset_in_container = 0;
  };

  ProgramType program_type = ProgramType::PixelShader;
  uint32_t major_version = 0;
  uint32_t minor_version = 0;
  uint32_t total_length_in_dwords = 0;

  std::vector<Instruction> instructions;

  std::vector<ResourceDecl> resources;
  std::vector<SamplerDecl> samplers;
  std::vector<CBufferDecl> cbuffers;
  std::vector<ThreadGroupDecl> thread_groups;
  GlobalFlags global_flags;

  uint32_t temp_count = 0;
  std::vector<uint32_t> indexable_temps;

  /// @brief Resources outside space 0 (or away from their program register), by program register.
  /// The program is always 5.0-shaped, see sm51::PlacementMap. A non-empty map means the output is SM5.1.
  sm51::PlacementMap placements;
  /// @brief The input was SM5.1 (normalized to the 5.0-shaped program on load). The output stays 5.1.
  bool input_sm51 = false;
  /// @brief Write SM5.1 even when nothing needs it (the recipe's `upgrade_to_sm51: always`).
  bool force_sm51 = false;

  /// @brief Resources added with `update_metadata`, described in RDEF when serializing.
  std::vector<ResourceReflection> added_reflection;

  /// @brief Whether Serialize writes SM5.1.
  [[nodiscard]] bool EmitsSm51() const { return force_sm51 || input_sm51 || !placements.empty(); }

  /// @brief Register numbers the program declares in a family (the program's, not the real ones).
  [[nodiscard]] std::unordered_set<uint32_t> DeclaredProgramRegisters(sm51::RegClass cls) const;
  /// @brief Picks the real register for a resource in @p space: @p requested, or the first free one
  /// (the highest one at or below @p max_bind_point when @p reverse). Space 0 isn't handled here.
  [[nodiscard]] bool AllocatePlacedRegister(sm51::RegClass cls, uint32_t space, std::optional<uint32_t> requested, bool reverse,
                                            uint32_t max_bind_point, uint32_t& out_register, std::string& error) const;
  /// @brief A free program register for a resource that lives in another space.
  [[nodiscard]] uint32_t FindFreeProgramRegister(sm51::RegClass cls) const;

  /// @brief Adds an input signature declaration.
  bool AddInputDeclaration(const step::AddResourceStep::InputDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds an output signature declaration.
  bool AddOutputDeclaration(const step::AddResourceStep::OutputDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a texture resource declaration.
  bool AddTextureDeclaration(const step::AddResourceStep::TextureDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a raw resource declaration.
  bool AddRawResourceDeclaration(const step::AddResourceStep::RawResourceDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a structured resource declaration.
  bool AddStructuredResourceDeclaration(const step::AddResourceStep::StructuredResourceDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a constant buffer declaration.
  bool AddCBufferDeclaration(const step::AddResourceStep::CBufferDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a sampler declaration.
  bool AddSamplerDeclaration(const step::AddResourceStep::SamplerDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);
  /// @brief Adds a UAV declaration.
  bool AddUavDeclaration(const step::AddResourceStep::UavDecl& decl, uint32_t& out_register_index, uint32_t max_bind_point, std::string& error);

  /// @brief Finds the next available bind point for textures.
  [[nodiscard]] unsigned FindNextAvailableTexture(unsigned preferred = 0, bool from_high = false) const;
  /// @brief Finds the next available bind point for samplers.
  [[nodiscard]] unsigned FindNextAvailableSampler(unsigned preferred = 0, bool from_high = false) const;
  /// @brief Finds the next available bind point for constant buffers.
  [[nodiscard]] unsigned FindNextAvailableCBuffer(unsigned preferred = 0, bool from_high = false) const;
  /// @brief Finds the next available bind point for UAVs.
  [[nodiscard]] unsigned FindNextAvailableUAV(unsigned preferred = 0, bool from_high = false) const;
  /// @brief Finds the next available bind point for input signature registers.
  [[nodiscard]] unsigned FindNextAvailableInput(unsigned preferred = 0, bool from_high = false) const;
  /// @brief Finds the next available bind point for output signature registers.
  [[nodiscard]] unsigned FindNextAvailableOutput(unsigned preferred = 0, bool from_high = false) const;

  /// @brief Ensures a DCL_TEMPS declaration covering temp_count + template_pool_size
  /// exists (updates an existing one, or inserts one after the last declaration).
  /// The template pool registers live above the declared temp run (reuse pool
  /// model) and must be covered by dcl_temps when template temps are used.
  void EnsureTempDeclaration(uint32_t template_pool_size = 0);

  /// @brief Allocates a bind point, optionally auto-assigning to the next available slot.
  static bool AllocateBindPoint(const std::unordered_set<uint32_t>& occupied, bool auto_bind, uint32_t requested, bool reverse,
                                uint32_t& resolved_register_index, std::string& error);
  /// @brief Records a named binding and checks for duplicates.
  static bool RecordNamedBinding(std::unordered_map<std::string, uint32_t>& bindings, const std::string& handle,
                                 uint32_t register_index, const char* kind, std::string& error);
  /// @brief Finds the index after the last declaration of the given opcode.
  uint32_t FindInsertAfterLastDeclaration(Opcode opcode);
  /// @brief Builds a DCL_TEMPS instruction for the given temp count.
  static Instruction BuildTempDeclaration(uint32_t temp_count);
  /// @brief Builds a DCL_CONSTANT_BUFFER declaration.
  static Instruction BuildConstantBufferDeclaration(const step::AddResourceStep::CBufferDecl& decl);
  /// @brief Builds a DCL_RESOURCE (texture) declaration.
  static Instruction BuildTextureDeclaration(const step::AddResourceStep::TextureDecl& decl);
  /// @brief Builds a DCL_INPUT_PS declaration.
  static Instruction BuildInputDeclaration(const step::AddResourceStep::InputDecl& decl);
  /// @brief Builds a DCL_OUTPUT declaration.
  static Instruction BuildOutputDeclaration(const step::AddResourceStep::OutputDecl& decl);
  /// @brief Builds a DCL_SAMPLER declaration.
  static Instruction BuildSamplerDeclaration(const step::AddResourceStep::SamplerDecl& decl);
  /// @brief Builds a DCL_RESOURCE_RAW declaration.
  static Instruction BuildRawResourceDeclaration(const step::AddResourceStep::RawResourceDecl& decl);
  /// @brief Builds a DCL_RESOURCE_STRUCTURED declaration.
  static Instruction BuildStructuredResourceDeclaration(const step::AddResourceStep::StructuredResourceDecl& decl);
  /// @brief Builds a DCL_UNORDERED_ACCESS_VIEW declaration.
  static Instruction BuildUavDeclaration(const step::AddResourceStep::UavDecl& decl);
  /// @brief Creates a component mode token for single-component selection.
  static uint32_t MakeSelectComponentMode(uint32_t component);
  /// @brief Creates a constant buffer declaration operand.
  static Operand MakeConstantBufferDeclarationOperand(uint32_t register_index, uint32_t element_count);
  /// @brief Creates a sampler operand.
  static Operand MakeSamplerOperand(uint32_t register_index);
  /// @brief Creates a resource operand.
  static Operand MakeResourceOperand(uint32_t register_index);
  /// @brief Creates an input operand.
  static Operand MakeInputOperand(uint32_t register_index);
  /// @brief Creates an output operand.
  static Operand MakeOutputOperand(uint32_t register_index);
  /// @brief Creates a UAV operand.
  static Operand MakeUavOperand(uint32_t register_index);
  /// @brief Encodes raw tokens and sets the instruction length.
  static Instruction FinalizeInstruction(Instruction instruction);
  /// @brief Load from raw DXBC container bytes, returning the parsed program or
  /// a specific error message (no global streams are touched).
  static std::expected<ShaderProgram, std::string> FromBytes(std::span<const uint8_t> bytes);

  /// @brief Serialize back to DXBC bytecode (rebuilds shader chunk, recomputes hash).
  /// @return Serialized bytes, or a specific error message.
  std::expected<std::vector<uint8_t>, std::string> Serialize();

  /// @brief Whether a resource called @p name can be described in the reflection: the RDEF chunk (if any) is one DXP
  /// can extend and no resource there or added before has that name.
  [[nodiscard]] std::expected<void, std::string> CheckResourceReflection(const std::string& name) const;
  /// @brief Describe an added resource in the reflection. Written by Serialize, in the layout of the output (5.0 or
  /// 5.1); a shader without an RDEF chunk gets one describing the added resources.
  void AddResourceReflection(ResourceReflection reflection) { added_reflection.push_back(std::move(reflection)); }
  /// @brief Whether the shader came with resource reflection (an RDEF chunk).
  [[nodiscard]] bool HasResourceReflection() const;

  /// @brief Check a semantic a recipe adds as an input (or output) of this shader stage and fill in what it implies.
  /// Vertex and pixel shaders only. System values take their fixed type and width, and a pixel shader
  /// SV_Position input is noperspective; a type, width or interpolation that contradicts them is an error.
  [[nodiscard]] std::expected<SignatureSemanticInfo, std::string> ResolveSignatureSemantic(
      bool input, const std::string& semantic_name, uint32_t semantic_index, std::optional<dxp::ComponentType> comp_type,
      std::optional<uint32_t> vector_size, InterpolationMode interpolation) const;
  /// @brief Registers the input (or output) signature chunks list, sorted. Empty without such a chunk.
  [[nodiscard]] std::expected<std::vector<uint32_t>, std::string> SignatureRegisters(bool input) const;
  /// @brief Whether the shader carries an input (or output) signature chunk.
  [[nodiscard]] bool HasSignature(bool input) const;
  /// @brief Add an element to every input (or output) signature chunk, keeping each chunk's format and its elements
  /// ordered by register, and count its declaration in STAT. A pipeline links a stage by these chunks, not by the
  /// dcl_input/dcl_output instructions. Leaves the chunks untouched on error (malformed table, missing chunk, a
  /// semantic already present or a register already used).
  std::expected<void, std::string> AppendSignatureElement(bool input, const SignatureElement& element);

  /// @brief Build a container report.
  dxp::PatchContainerReport BuildReport();

  /// @brief Count opcodes in the parsed instruction list. Returns named counts for all opcodes.
  [[nodiscard]] std::unordered_map<std::string, int32_t> GetOpcodeCounts() const;

  /// @brief Return ordered list of opcodes from the parsed instruction list.
  [[nodiscard]] std::vector<Opcode> GetInstructionOpcodes() const;

 private:
  /// @brief The RDEF and SFI0 chunks Serialize writes: RDEF in the output's layout with the added resources (or left
  /// out, as before, when a 5.0 RDEF can't be carried to 5.1 and nothing was added to it), SFI0 with the features
  /// the final code requires. @p range_ids are the SM5.1 range ids UpgradeTokens gave the declarations.
  struct ContainerMetadata {
    bool drop_rdef = false;
    std::optional<std::vector<uint8_t>> rdef;  ///< Replacement (or new) RDEF, when it changes.
    std::optional<std::vector<uint8_t>> sfi0;  ///< Replacement (or new) SFI0, when it changes.
  };
  [[nodiscard]] std::expected<ContainerMetadata, std::string> BuildContainerMetadata(bool emit_sm51, const sm51::RangeIdMap& range_ids) const;
  DxbcContainerHeader header = {};
  std::vector<DxbcChunk> chunks;

  [[nodiscard]] const DxbcChunk* FindChunk(ChunkKind kind) const;
  DxbcChunk* FindChunk(ChunkKind kind);
  [[nodiscard]] const DxbcChunk* FindChunkByFourCC(uint32_t four_cc) const;
  DxbcChunk* FindChunkByFourCC(uint32_t four_cc);
  [[nodiscard]] const DxbcChunk* GetShaderChunk() const;
  DxbcChunk* GetShaderChunk();

  [[nodiscard]] std::vector<uint8_t> SerializeBitcode() const;

  static bool ParseProgram(std::span<const uint8_t> data, ShaderProgram& program);
};

}  // namespace dxp::sm5
