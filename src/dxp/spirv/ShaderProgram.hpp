#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv {

/// @brief Marks a missing instruction, block or member index.
inline constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();

/// @brief One scalar component of a value: the result id and the literal indices
/// that lead to it, as in OpCompositeExtract. The path is empty for a scalar and
/// for an opaque value (e.g. an image).
struct Component {
  uint32_t id = 0;
  std::vector<uint32_t> path;
  /// @brief Result ids of the OpFunctionCalls that lead to the value's function,
  /// outermost first: the same id has another value in each call. Empty in an entry
  /// point, for constants, and for a value that is meant for any call.
  std::vector<uint32_t> calls;

  auto operator<=>(const Component&) const = default;
};

/// @brief One decoded instruction. Its operands are a view into the program's pool.
struct Instruction {
  uint32_t opcode = 0;                 ///< SpvOp, or kGlsl + the number of a GLSL.std.450 function.
  uint32_t type = 0;                   ///< Result type id, 0 if it has none.
  uint32_t id = 0;                     ///< Result id, 0 if it has none.
  std::span<const uint32_t> operands;  ///< The words after type and id (for a GLSL function, after its number).
  uint32_t owner = 0;                  ///< The rewrite that inserted it, until Commit(). See ShaderProgram::Insert.
};

/// @brief Shape of a scalar or of a vector with 2 to 4 components.
struct Shape {
  uint32_t scalar = 0;  ///< Type id of the scalar or of the vector's components.
  uint32_t count = 1;
};

/// @brief A value with one or more sources elsewhere in the program. Which source it
/// has can depend on the control flow.
struct Merge {
  enum class Kind : std::uint8_t {
    Phi,        ///< OpPhi. `instructions` are the labels of its parent blocks.
    Variable,   ///< OpLoad. `instructions` are the stores that reach it.
    Return,     ///< OpFunctionCall. `instructions` are the callee's OpReturnValues.
    Parameter,  ///< OpFunctionParameter, or a load through one. `instructions` is the call that passes it.
  };
  Kind kind = Kind::Phi;
  std::vector<Component> sources;      ///< Not traced further.
  std::vector<uint32_t> instructions;  ///< One per source, see Kind.
};

/// @brief An OpStore to a variable or to a part of it.
struct VariableStoreInfo {
  uint32_t instruction = 0;
  std::vector<uint32_t> path;  ///< Indices from the variable to the stored part.
};

/// @brief The part of a variable that a value is loaded from or that a pointer points to.
struct VariablePart {
  uint32_t variable = 0;
  std::vector<uint32_t> path;    ///< Indices of the access chain, up to the first non-constant one.
  bool exact = true;             ///< False when the access chain has a non-constant index.
  uint32_t type = 0;             ///< Pointee type id.
  std::vector<uint32_t> inside;  ///< Indices of the component within the loaded value.
  bool loaded = false;           ///< True for a loaded value, false for a pointer.
};

/// @brief The descriptor a value is read from and, for a buffer, the offset in it.
struct ResourceRead {
  uint32_t variable = 0;
  uint32_t set = 0;
  uint32_t binding = 0;
  std::optional<uint32_t> offset;  ///< In bytes. Unset for an image or a sampler, and when it is not constant.
};

/// @brief An instruction waiting for Commit() to insert it.
struct Insertion {
  /// @brief Orders insertions at the same index as the module layout requires.
  enum class Section : std::uint8_t {
    Capability,
    Extension,
    Other,
    Function,
  };
  uint32_t before = 0;  ///< Index of the instruction to insert it before.
  Instruction instruction;
  Section section = Section::Other;
};

/// @brief Whether the opcode is a block terminator.
bool IsTerminator(uint32_t opcode);

/// @brief A SPIR-V module, indexed for queries on values and control flow, and
/// edited in place.
///
/// Instructions are addressed by their index in Instructions(). Edits are collected
/// and applied by Commit(), which changes these indices. Until then, queries on
/// definitions and control flow answer for the module as it was before the edits;
/// only the type and capability queries already include the additions.
///
/// FromBytes() rejects modules that are truncated or have invalid ids, blocks or
/// branches, so that queries never index outside of the module. It does not replace
/// spirv-val.
class ShaderProgram {
 public:
  ShaderProgram() = default;
  // Instruction::operands point into pool_, so a copy would refer to the original's.
  ShaderProgram(const ShaderProgram&) = delete;
  ShaderProgram& operator=(const ShaderProgram&) = delete;
  ShaderProgram(ShaderProgram&&) = default;
  ShaderProgram& operator=(ShaderProgram&&) = default;
  ~ShaderProgram() = default;

  /// @brief Parses and indexes a SPIR-V binary (little-endian words).
  static std::expected<ShaderProgram, std::string> FromBytes(std::span<const uint8_t> bytes);
  [[nodiscard]] std::vector<uint8_t> Serialize() const;

  [[nodiscard]] uint32_t MajorVersion() const { return (header_[1] >> 16) & 0xFF; }
  [[nodiscard]] uint32_t MinorVersion() const { return (header_[1] >> 8) & 0xFF; }
  [[nodiscard]] std::span<const Instruction> Instructions() const { return instructions_; }

  /// @brief Index of the first OpFunction. Everything before it is global: types,
  /// constants, variables and annotations.
  [[nodiscard]] uint32_t FirstFunction() const { return first_function_; }

  /// @brief Whether the module declares the capability, explicitly or through one that
  /// implies it.
  [[nodiscard]] bool HasCapability(uint32_t capability) const;
  [[nodiscard]] bool HasExtension(std::string_view extension) const { return extensions_.contains(extension); }

  // ── Values ────────────────────────────────────────────────────────────────

  /// @brief Index of the instruction that defines the id, or kNone.
  [[nodiscard]] uint32_t FindDefinition(uint32_t id) const { return id < definitions_.size() ? definitions_[id] : kNone; }
  /// @brief Type id of a value, 0 if it has none.
  [[nodiscard]] uint32_t TypeOf(uint32_t id) const;
  /// @brief Shape of a type, or nullopt if it is neither a scalar nor a vector.
  [[nodiscard]] std::optional<Shape> ShapeOf(uint32_t type) const;
  /// @brief Component type of a scalar type: I1, I8..I64, U8..U64, F16..F64, or
  /// Invalid for any other type.
  [[nodiscard]] ComponentType ScalarType(uint32_t type) const;
  /// @brief Type id that the indices of `path` lead to within `type`, 0 if there is none.
  [[nodiscard]] uint32_t TypeAt(uint32_t type, std::span<const uint32_t> path) const;
  /// @brief Maps component `index` of a component-wise result to the operand component
  /// it is calculated from. A scalar operand applies to every component.
  [[nodiscard]] Component ComponentOf(uint32_t id, uint32_t index) const;
  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id) const;
  /// @brief Components of one member of a structure value. Empty when the member is
  /// neither a scalar nor a vector.
  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id, uint32_t member) const;
  /// @brief Value of a constant, or nullopt for anything else, including a
  /// specialization constant: its value is only known at pipeline creation.
  [[nodiscard]] std::optional<double> ConstantValue(const Component& component) const;
  /// @brief Follows a component to the instruction that calculates it: through copies,
  /// composite construction, extraction, insertion and shuffles, and through a
  /// variable when a single store reaches the load. Crosses functions: from a call to
  /// the value of the callee's only OpReturnValue, and from a parameter to the
  /// argument of the innermost call in `calls`.
  /// @param passed Receives the component before each step into another function.
  [[nodiscard]] Component Trace(Component component, std::vector<Component>* passed = nullptr) const;
  /// @brief Same as Trace, but without crossing functions.
  [[nodiscard]] Component TraceInFunction(Component component) const;
  /// @brief Sources of a component that TraceInFunction stopped at. Returns nullopt
  /// when it has no other source, or when one of them is unknown.
  [[nodiscard]] std::optional<Merge> FindMerge(const Component& component) const;
  /// @brief The variable that a traced value is loaded from or points to, or nullopt
  /// for other values. An OpSampledImage resolves to the variable of its image.
  [[nodiscard]] std::optional<VariablePart> FindVariable(const Component& component) const;
  /// @brief The descriptor that a traced image, sampler or buffer value is loaded from
  /// or that a pointer points to, or nullopt for other values.
  [[nodiscard]] std::optional<ResourceRead> FindResource(const Component& component) const;
  /// @brief Type of a descriptor variable without its pointer and arrays, or nullptr
  /// when it is unknown.
  [[nodiscard]] const Instruction* FindDescriptorType(const Instruction& variable) const;
  /// @brief The first OpName of an id, or an empty string.
  [[nodiscard]] std::string FindName(uint32_t id) const;
  /// @brief First operand of a decoration (0 when it takes none), or nullopt when the
  /// id is not decorated with it.
  /// @param member Looks up OpMemberDecorate for this member instead of OpDecorate.
  [[nodiscard]] std::optional<uint32_t> FindDecoration(uint32_t id, uint32_t decoration, uint32_t member = kNone) const;
  /// @brief Whether all entry points of the module are pixel shaders.
  [[nodiscard]] bool IsPixelShader() const;
  /// @brief Reachable stores to a variable, without those through a non-constant index.
  [[nodiscard]] std::vector<VariableStoreInfo> StoresTo(uint32_t variable) const;
  /// @brief Whether a component of a variable is written on every path to the
  /// instruction. Returns true when the writes cannot be tracked, so that a valid
  /// shader is not rejected.
  [[nodiscard]] bool IsWritten(const VariablePart& number, uint32_t instruction) const;
  /// @brief Same as IsWritten, for every return of every entry point. Paths that end in
  /// a kill or a demote do not count: their outputs are discarded.
  [[nodiscard]] bool IsWrittenAtEnd(const VariablePart& number) const;

  // ── Control flow ──────────────────────────────────────────────────────────

  /// @brief Whether the instruction is in a block reachable from its function's first block.
  [[nodiscard]] bool IsReachable(uint32_t instruction) const;
  /// @brief Whether an instruction inserted at `instruction` can use the id: the id is
  /// global, a parameter of the same function, or its definition dominates that point.
  [[nodiscard]] bool IsAvailable(uint32_t id, uint32_t instruction) const;
  /// @brief The last insertion point in the instruction's block: its terminator, or the
  /// merge instruction that must directly precede it.
  [[nodiscard]] uint32_t BlockEnd(uint32_t instruction) const;
  /// @brief Insertion point for an OpVariable of the instruction's function: the start of
  /// its first block.
  [[nodiscard]] uint32_t VariablesBegin(uint32_t instruction) const;
  /// @brief The first insertion point that the result of an instruction or a parameter
  /// dominates. Skips the phis and variables at the start of a block, because they must
  /// stay in front of everything else.
  [[nodiscard]] uint32_t PlaceAfter(uint32_t instruction) const;
  /// @brief All call paths from an entry point to the instruction's function, each as in
  /// Component::calls. An entry point has a single empty path. Returns no path when
  /// the function is never called or has too many paths.
  [[nodiscard]] std::vector<std::vector<uint32_t>> CallsTo(uint32_t instruction) const;

  // ── Changes ───────────────────────────────────────────────────────────────

  /// @brief Declares a capability. Returns false when the module already has it.
  bool AddCapability(uint32_t capability);
  /// @brief Declares the capability for arithmetic on an 8 or 16-bit type (Int8, Int16,
  /// Float16). A module can declare such a type with only a storage capability, which
  /// allows nothing but loads, stores and conversions. Insert() and InsertAs() call this
  /// for the result type of any other instruction.
  void AddCapabilityOf(uint32_t type);
  /// @brief Declares an extension. Returns false when the module already has it. The
  /// caller checks the version: an extension can be part of core SPIR-V in later ones.
  bool AddExtension(std::string_view extension);
  /// @brief What AddCapability() and AddExtension() have declared since loading.
  [[nodiscard]] const std::vector<uint32_t>& AddedCapabilities() const { return added_capabilities_; }
  [[nodiscard]] const std::vector<std::string>& AddedExtensions() const { return added_extensions_; }
  /// @brief Finds or declares a type. Types other than aggregates and pointers must be
  /// unique in a module, so an existing one is reused, as are the constants below.
  uint32_t AddType(uint32_t opcode, std::vector<uint32_t> operands);
  uint32_t AddVectorType(uint32_t scalar, uint32_t count);
  /// @brief Finds or declares a scalar constant. Returns 0 when the type is not a scalar.
  uint32_t AddConstant(uint32_t scalar, double value);
  uint32_t AddConstantVector(uint32_t type, std::vector<uint32_t> components);
  /// @brief Always declares a new type or variable, even if the module has an identical
  /// one, because the existing one can have other decorations.
  uint32_t AddGlobal(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands);
  /// @brief Adds an OpName, or an OpMemberName with `member`. Add all names before the
  /// first decoration: the module layout puts names first, and both can share an
  /// insertion point, where the order of the calls decides.
  void AddName(uint32_t id, std::string_view name, uint32_t member = kNone);
  void AddDecoration(uint32_t id, uint32_t decoration, std::vector<uint32_t> operands, uint32_t member = kNone);
  /// @brief Adds a variable in the Private storage class, which all functions can access.
  uint32_t AddPrivateVariable(uint32_t type);
  /// @brief Adds a variable to the interface of every entry point, whatever its stage.
  void AddToInterface(uint32_t variable);
  uint32_t NewId() { return bound_++; }
  /// @brief Inserts an instruction before another one, after earlier insertions at the
  /// same point. An instruction without a result (e.g. a store) is never removed as
  /// unused, and neither are its operands.
  /// @param owner Identifies the rewrite. A Replace() with the same nonzero owner does not
  ///        change this instruction's operands, so a rewrite can use the value it replaces.
  /// @return The new result id, or 0 without a type.
  uint32_t Insert(uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner = 0);
  /// @brief Same as Insert, for an id from NewId() (0 for an instruction without a result).
  void InsertAs(uint32_t id, uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner = 0);
  /// @brief Discards the pixel if the bool `condition` is true. OpKill is a terminator, so
  /// it goes into a new function that is called here, which avoids splitting the block.
  /// A module with the DemoteToHelperInvocation capability gets
  /// OpDemoteToHelperInvocation instead, as DXC emits for `discard`: later derivatives
  /// stay defined.
  void InsertKill(uint32_t before, uint32_t condition, uint32_t owner = 0);
  /// @brief The insertions that wait for the next Commit().
  [[nodiscard]] std::span<const Insertion> Insertions() const { return insertions_; }
  /// @brief Builds a scalar or vector from components, with instructions inserted at
  /// `before`. Returns the id of an existing value instead when it consists of exactly
  /// these components.
  uint32_t Compose(uint32_t before, std::span<const Component> components, uint32_t scalar, uint32_t owner = 0);
  /// @brief Replaces every use of `id` with `with`, which is defined right before
  /// `instruction`. Fails when a use can execute before that point, or when the id is
  /// already replaced.
  std::expected<void, std::string> Replace(uint32_t id, uint32_t with, uint32_t instruction, uint32_t owner);
  /// @brief Changes one operand of an instruction of the module, without waiting for
  /// Commit().
  void SetOperand(uint32_t instruction, uint32_t operand, uint32_t id);
  /// @brief Removes an instruction without a result. It must not be a terminator or a
  /// merge instruction, which the block needs.
  void Remove(uint32_t instruction);
  /// @brief Applies the collected edits and indexes the module again. Removes pure
  /// instructions whose last use is gone.
  /// @param kept Ids that stay even when unused. A later Commit() without them removes them.
  std::expected<void, std::string> Commit(const std::unordered_set<uint32_t>& kept = {});

 private:
  static constexpr uint32_t kMany = kNone - 1;  ///< See Variable::writer.

  struct Block {
    uint32_t function = 0;
    uint32_t begin = 0;  ///< Its OpLabel.
    uint32_t end = 0;    ///< Its terminator.
    std::vector<uint32_t> predecessors;
    std::vector<uint32_t> successors;
    std::vector<uint32_t> calls;  ///< Its OpFunctionCalls.
    uint32_t demote = kNone;      ///< Its first OpDemoteToHelperInvocation.
    uint32_t dominator = kNone;   ///< Immediate dominator, the first block's is itself.
    uint32_t order = kNone;       ///< Position in reverse postorder, kNone when unreachable.
  };

  struct Function {
    uint32_t first_block = 0;
    uint32_t end_block = 0;
    bool entry_point = false;
    std::vector<uint32_t> parameters;  ///< Ids.
    std::vector<uint32_t> returns;     ///< Its reachable OpReturnValues.
    std::vector<uint32_t> callers;     ///< The reachable OpFunctionCalls to it.
  };

  /// @brief The variable a pointer points into, and the indices of its access chain.
  struct Place {
    uint32_t variable = 0;
    std::vector<uint32_t> path;
    bool exact = true;  ///< False when the path ends at a non-constant index.
  };

  /// @brief An instruction that writes a variable: an OpStore, or one whose written value
  /// is not tracked (e.g. a call that gets the pointer).
  struct Write {
    uint32_t instruction = 0;
    bool store = false;
    Place place;
  };

  struct Variable {
    uint32_t storage = 0;
    bool initialized = false;
    bool parameter = false;                         ///< A pointer parameter, which stands for the caller's variable.
    bool escaped = false;                           ///< Has uses that are not tracked, so its value is unknown.
    uint32_t writer = kNone;                        ///< The only function that writes it, or kMany.
    std::map<uint32_t, std::vector<Write>> writes;  ///< By block, in program order.
  };

  /// @brief The stores that reach a load: each is the last one on some path to it.
  struct Reaching {
    std::vector<Component> values;  ///< The stored values, one per store.
    std::vector<uint32_t> stores;
    bool undefined = false;    ///< Some path has no store: the variable is undefined there.
    bool from_caller = false;  ///< Some path has no store: the value from the caller reaches the load.
    bool unknown = false;      ///< Something that is not tracked can write the variable.
  };

  /// @brief A pending Replace(), by the replaced id.
  struct Replacement {
    uint32_t with = 0;
    uint32_t instruction = 0;  ///< `with` is defined right before it.
    uint32_t owner = 0;
  };

  void InsertInto(Insertion::Section section, uint32_t before, Instruction instruction, std::vector<uint32_t> operands);
  /// @brief Rebuilds everything that is derived from instructions_, and rejects a
  /// malformed module.
  std::expected<void, std::string> Index();
  std::expected<void, std::string> IndexBlocks();
  void IndexDominators(const Function& function);
  void IndexVariables();
  /// @brief Finds the stores that reach a read of `variable` at `instruction`.
  /// @param wanted Path of the part that is read.
  [[nodiscard]] Reaching FindReachingStores(uint32_t instruction, uint32_t variable, std::span<const uint32_t> wanted) const;
  [[nodiscard]] Reaching FindReachingStores(uint32_t load, std::span<const uint32_t> path) const;
  /// @brief Walks backwards from instructions of one function. Returns false when a path
  /// reaches the start of the function without a write or a demote, or when the budget
  /// of visited blocks is used up.
  /// @param written Results of IsWrittenBy so far, by function.
  /// @param depth Current call depth.
  bool IsWrittenBefore(std::span<const uint32_t> instructions, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const;
  /// @brief Whether the function has written the component whenever it returns.
  bool IsWrittenBy(uint32_t function, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const;
  /// @brief Moves a component from a call to the value the callee returns, or from a
  /// parameter, or a load through one, to the caller's argument. Returns false when it
  /// is none of these, or when there is no single source.
  bool FollowCall(Component& component) const;
  /// @brief Returns the argument that the innermost call in `calls` passes for the
  /// parameter, and removes that call. Returns 0 and keeps it when there is none.
  uint32_t TakeArgument(uint32_t parameter, std::vector<uint32_t>& calls) const;
  /// @brief The function with this id or this parameter id, or nullptr.
  [[nodiscard]] const Function* FindFunction(uint32_t id) const;
  [[nodiscard]] const Instruction* FindType(uint32_t type) const;
  /// @brief Whether `first` can execute before `second`: it is reachable, and `second` does
  /// not dominate it.
  [[nodiscard]] bool ComesBefore(uint32_t first, uint32_t second) const;
  /// @brief Moves operands into the pool, which keeps the returned view valid.
  std::span<const uint32_t> Keep(std::vector<uint32_t> operands) { return pool_.emplace_back(std::move(operands)); }
  /// @brief Finds or declares a type or constant, see AddType().
  uint32_t Declare(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands);

  std::vector<uint32_t> header_;
  std::deque<std::vector<uint32_t>> pool_;  ///< Owns the operands of the instructions.
  std::vector<Instruction> instructions_;
  uint32_t bound_ = 0;
  uint32_t library_ = 0;               ///< Id of the first GLSL.std.450 import, 0 if there is none.
  uint32_t kill_ = 0;                  ///< Function id for InsertKill(), 0 until it is needed.
  uint32_t capabilities_end_ = kNone;  ///< Insertion point for capabilities.
  uint32_t extensions_end_ = kNone;    ///< Insertion point for extensions.
  uint32_t memory_model_ = kNone;
  uint32_t first_function_ = kNone;
  uint32_t names_end_ = kNone;        ///< Insertion point for names.
  uint32_t decorations_end_ = kNone;  ///< Insertion point for decorations.

  std::unordered_set<uint32_t> capabilities_;  ///< Including the implied ones.
  std::set<std::string, std::less<>> extensions_;
  std::vector<uint32_t> added_capabilities_;
  std::vector<std::string> added_extensions_;

  std::vector<uint32_t> definitions_;  ///< Defining instruction, by id.
  std::vector<uint32_t> block_of_;     ///< Block, by instruction.
  std::vector<Block> blocks_;
  std::vector<Function> functions_;
  std::unordered_map<uint32_t, uint32_t> function_of_;  ///< By function id and by parameter id.
  std::unordered_map<uint32_t, Variable> variables_;
  std::unordered_map<uint32_t, Place> pointers_;             ///< By the id of the pointer.
  std::unordered_map<uint32_t, uint32_t> names_;             ///< Index of the first OpName, by id.
  std::map<std::array<uint32_t, 3>, uint32_t> decorations_;  ///< First operand, by {id, member, decoration}.
  std::map<std::vector<uint32_t>, uint32_t> declared_;       ///< Reusable types and constants, by opcode, type and operands.
  mutable uint64_t blocks_visited_ = 0;                      ///< Budget for the backward walks, limited by kMaxBlocksVisited.

  std::vector<Insertion> insertions_;
  std::unordered_set<uint32_t> taken_out_;                           ///< Instructions that Remove() took out.
  std::unordered_map<uint32_t, uint32_t> inserted_types_;            ///< Result type, by id.
  std::unordered_map<uint32_t, Instruction> inserted_declarations_;  ///< Types and constants from Declare(), by id.
  std::unordered_map<uint32_t, Replacement> replacements_;
  std::unordered_set<uint32_t> maybe_unused_;  ///< Ids that lost a use, candidates for removal.
};

}  // namespace dxp::spirv
