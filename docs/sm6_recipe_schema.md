# SM6 YAML Recipe Schema

JSON Schema companion: [sm6_recipe_schema.json](sm6_recipe_schema.json)

> The JSON schema is **generated** from the glaze meta that defines the parser
> surface (`tools/gen_schema.cpp`, run via the `schema_sync` ctest) and is the
> **authoritative field reference** (every key, enum value, and step shape).
> This page deliberately does **not** re-enumerate every field — it covers
> semantics, constraints, and worked examples. For any key-level question,
> read the generated JSON.
> When the YAML surface changes, regenerate with `gen_schema` and update this
> page to match.

SM6 recipes are specific to `dxp::sm6` / DXIL (LLVM
IR) patching.

## Recipe Structure

Every SM6 recipe is a YAML document with the following top-level keys:

| key | required | meaning |
|---|---|---|
| `version` | optional, defaults to `1` | application-defined recipe revision, an unsigned 32-bit integer |
| `env` | optional | variable definitions accessible via conditions |
| `meta` | optional | opaque host metadata, any YAML value; reported by `Recipe::GetMeta()` and never interpreted by DXP (see [resource_declarations.md](resource_declarations.md#recipe-level-meta)) |
| `steps` | required | non-empty array of step objects, executed in order |

Each step has a unique `name` and a `kind` that determines its behaviour.

`Recipe::GetVersion()` returns the parsed `version` from either `ParseFromText`
or `ParseFromFile`. Include it in shader cache keys and bump it when a recipe
changes to invalidate cached shaders from previous revisions. It does not select
a schema or shader model. Recipes built in C++ also default to `1`; pass a
revision to the constructor, such as `dxp::sm6::Recipe recipe(2)`, to set it.

## Step Kinds

| kind | Purpose |
|---|---|
| `add_resource` | Declares textures, UAVs, cbuffers, samplers, and input/output signatures |
| `declare_function` | Defines a real internal DXIL function callable by subsequent emit entries |
| `apply_rule` | Matches DXIL instructions and rewrites them (or probes without mutating) |
| `check_shader_version` | Filters unless the program shader model matches `major`/`minor` (mismatch is a non-error no-match) |
| `check_opcode_count` | Counts DXIL/LLVM opcodes in the entry function and publishes results |
| `check_resource_count` | Counts resource declarations and publishes results |

## `declare_function`

This replaces the unfinished SM6 `declare_template` step. SM5 templates remain
available.

Declarations build one internal LLVM/DXIL function with a single block. Ordered
`params` have unique names and scalar `type` values. `return_type` defaults to
`void`; scalar functions require a `return` operand of that type. An empty body
can return a parameter or a constant. Types use the existing component names
(`I1`, signed/unsigned integers, `F16`, `F32`, `F64`), subject to the shader's DXIL
profile restrictions. No shader-model upgrade is performed.

```yaml
version: 1
steps:
  - kind: declare_function
    name: scale_value
    params: [{name: value, type: F32}]
    return_type: F32
    emit:
      - opcode: fmul
        name: scaled
        result_component_type: F32
        operands:
          - {index: 0, capture: value}
          - {index: 1, kind: constant, constant_float_values: [2.0]}
    return: {capture: scaled}
  - kind: apply_rule
    name: replace_fraction
    rule:
      match:
        - opcode: Frc
          capture: old
          operands: [{index: 1, capture: input}]
      emit:
        - function: scale_value
          replace_captured: old
          operands: [{index: 0, capture: input}]
```

Both steps use the same emit language, including casts, aggregate extraction,
constants and environment variables. Function bodies see only parameters and
earlier named body results. Shader captures must be passed as arguments;
`replace_captured` is valid only in rewrite emits. Previously declared resources
are available through `kind: resource`, with handles created and cached inside
each helper.

`function:` names an earlier declaration and is mutually exclusive with other
emit modes and `result_component_type`. Argument indices start at zero, with no
DXIL intrinsic opcode argument. The declaration determines argument and return
types. Scalar results support `name` and `replace_captured`; void calls support
neither. Calls inside helpers may call earlier helpers. Forward references,
recursion, overloads, indirect calls, aggregate signatures, branches, loops, and
`out`/`inout` parameters are not supported.

Conditions can skip declarations; gate their callers on the declaration's step
state, for example `condition: {is: scale_value}`. Calling a skipped declaration
is an execution error. Successful declarations publish `functions_added` and
`instruction_count` (including resource-handle instructions and the final return).

The public C++ API uses the same recipe steps and emit objects:

```cpp
#include <dxp/sm6/Recipe.hpp>

using namespace dxp::sm6::step;
DeclareFunctionStep identity;
identity.name = "identity";
identity.signature.params = {{"value", FunctionType{dxp::ComponentType::F32}}};
identity.signature.return_type = FunctionType{dxp::ComponentType::F32};
identity.return_value = EmitOperand{.capture = "value"};

EmitPattern call;
call.function_name = "identity";
call.operands = {EmitOperand{.operand_index = 0, .capture = "input"}};
call.replace_captured = "old";
// Add identity before the ApplyRuleStep containing this call.
dxp::sm6::Recipe recipe;
recipe.AddStep(identity);
```

`FunctionType{}` represents void. `FunctionSignature`, `FunctionParameter`,
`DeclareFunctionStep`, and `DeclareFunctionResults` contain no LLVM types.
Rule and emit types are defined in `step/common/Rule.hpp` and remain available
through `ApplyRuleStep.hpp` for existing callers.

Declaration-only and no-match recipes return byte-identical input. When a rewrite
applies, serialization removes injected helpers unreachable from shader entry
roots (including hull patch-constant functions), and preserves reachable helpers
and their direct calls. LLVM, DXIL-container and hash validation still run. No
inlining pass or speculative purity attributes are added; driver compilers can
subsequently inline the functions, as allowed by the
[DXIL function specification](https://github.com/microsoft/DirectXShaderCompiler/blob/main/docs/DXIL.rst#functions).

## Common Step Fields

Every step accepts:

- `name` (required) — must be unique across the recipe.
- `condition` (optional) — conditional guard; see [Conditions](#conditions).
- `required` (optional, default `true`) — stop-fast mechanism, **not** an error
  mechanism:
  - `apply_rule` with zero matches, or `check_shader_version` with a version
    mismatch, publishes `state[step] = false` (dependent steps gated on the
    step name skip) and logs an Info no-match outcome. When `required` is
    `true` the recipe run stops early — the remaining steps do not execute and
    the output is an unmodified pass-through, but `Execute` still succeeds.
  - `add_resource` failures (e.g. bind-point overflow) are hard errors that
    abort the run when `required` is `true`; when `false` the failing
    declaration is skipped with a Warning and execution continues.

## Conditions

Exactly one of the following keys per condition object (plus optional `not`):

| key | meaning |
|---|---|
| `is` | Truthy check on a named variable/state/result |
| `eq` / `ne` / `gt` / `gte` / `lt` / `lte` | Comparison — `lhs` vs `rhs`, both typed literals or variable references |
| `and` | All children must be true |
| `or` | At least one child must be true |
| `not` | Inverts the containing condition (default `false`) |

Comparison operands are typed: string values are treated as variable references
(resolved via dot notation or the variable store), everything else as a literal,
so both `eq: {lhs: count_ops.Frc, rhs: 3}` and `eq: {lhs: 3, rhs: count_ops.Frc}`
are valid. Numbers of different types compare by value. A bool can only be
compared with another bool; comparing it with a number is always `false`, even
with `ne`. Missing values resolve to `false`.

```yaml
steps:
  - kind: check_opcode_count
    name: count_ops
    llvm_opcodes: [Frc, Trunc]
  - kind: apply_rule
    name: gate_on_frc
    condition:
      gt:
        lhs: count_ops.Frc
        rhs: 0
    rule:
      name: my_rule
      match:
        - opcode: Frc
```

## `add_resource`

| array key | element type | notable fields |
|---|---|---|
| `textures` | texture desc | `kind`, `element_type`, `vector_width`, `space`, `is_read_write` |
| `uavs` | texture desc | same as textures (`is_read_write: true`) |
| `cbuffers` | cbuffer desc | `size`, `type`, `fields[]` |
| `samplers` | sampler desc | — |
| `inputs` | input signature decl | `semantic_name`, `semantic_index`, `comp_type`, `vector_size`, `register_index`, `interp_mode` |
| `outputs` | output signature decl | `semantic_name`, `semantic_index`, `comp_type`, `vector_size`, `register_index` |

Common declaration fields:

- `handle` — unique identifier; referenced by `apply_rule` emit operands.
- `kind` — `ResourceKind` key. All texture and buffer SRV/UAV kinds are
  supported: `Texture1D`, `Texture2D`, `Texture2DMS`, `Texture3D`, `TextureCube`,
  `Texture1DArray`, `Texture2DArray`, `Texture2DMSArray`, `TextureCubeArray`,
  `TypedBuffer`, `RawBuffer`, `StructuredBuffer` (plus `CBuffer` and `Sampler`
  in their own lists).
- `element_type` — `ComponentType` key (`F32`, `U32`, …).
- `vector_width` — element vector width (default 4).
- `space` — register space (default 0).
- `register_index` — explicit bind point, or omitted for auto-assign.
- `meta` — optional opaque metadata for hosts, reported verbatim and never
  interpreted (see [resource_declarations.md](resource_declarations.md)).

Input and output (signature element) fields:

- `semantic_name` — `TEXCOORD`, `SV_PrimitiveID`, `SV_Target`, … A trailing
  number is the semantic index, or give `semantic_index`.
- `comp_type` — `F32` (default), `U32` or `I32`; `vector_size` — 1..4 (default 4).
- `register_index` — the signature row; by default the first free one.
- `interp_mode` — pixel shader inputs: default `linear`, `constant` for integers.

DXIL describes inputs and outputs in one place, the module's signatures, from
which the container's ISG1/OSG1/PSV0 are written, so adding one is adding a
signature element; the ViewID state (PSV0's input-to-output dependencies) is
recomputed on every write, as DXC does. Vertex and pixel shaders only. Each
semantic follows DXIL's rules for that stage: system values get their fixed type
and width, `SV_Position` in a pixel shader is noperspective, integers and
system-generated values are `constant`; values the input assembler or rasterizer
generates (`SV_VertexID`, `SV_InstanceID`, `SV_PrimitiveID`, `SV_IsFrontFace`)
take the row after every other, `SV_Target<n>` row `n`; `SV_SampleIndex`,
`SV_Depth*`, `SV_Coverage` and `SV_StencilRef` have no row (DXIL doesn't pack
them). Values that aren't in a DXIL signature (`SV_Coverage` as an input,
`SV_ViewID`, …) are refused: read them with their `dx.op` intrinsic. The DXIL
validator requires every component of an added output to be written.

The handle names the element ID that `LoadInput` / `StoreOutput` take, as a
variable for `constant_int_values`:

```yaml
- kind: add_resource
  name: add
  inputs:
    - { handle: primitive, semantic_name: SV_PrimitiveID }
- kind: apply_rule
  name: read_it
  rewrite_mode: before
  rule:
    match: [{ opcode: ret }]
    emit:
      - opcode: LoadInput
        result_component_type: I32
        name: primitive_id
        operands:
          - { index: 1, kind: constant, constant_int_values: [primitive] }
          - { index: 2, kind: constant, constant_int_values: [0] }
          - { index: 3, kind: constant, constant_int_values: [0] }
          - { index: 4, kind: undefined }
```

Cbuffer desc fields:

- `name` / `handle` — unique identifier.
- `size_in_bytes` / `size` — buffer size.
- `type` — schema type name.
- `fields` — list of `{ name, type, width, offset, default, meta }`. Types are
  `F32`, `U32` or `I32`; omitted offsets are auto-packed and an omitted size is
  derived. See [resource_declarations.md](resource_declarations.md) for packing
  rules and reading fields by name.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: add_resource
    name: add_resources
    textures:
      - handle: fast_noise
        kind: Texture2DArray
        space: 50
        element_type: F32
        vector_width: 2
    cbuffers:
      - handle: frame_constants
        space: 0
        size: 16
        type: ISFastFrameConstants
        fields:
          - name: FrameIndex
            type: U32
            width: 1
            offset: 0
```

</details>

## `apply_rule`

| field | meaning |
|---|---|
| `name` | required, unique |
| `required` | optional, default `true` — stop-fast on no-match; the step is reported failed (success=false) and remaining steps do not run |
| `match_mode` | optional: `first`, `last`, `match_all` (default `first`) |
| `rewrite_mode` | optional: `none`, `replace`, `before`, `after`, `replace_range` (default `replace`). `replace` swaps the **entire matched sequence** with the emit block. Replacement is wired explicitly: at least one emit must set `replace_captured` (or write to an output via `StoreOutput`/`TextureStore`/...) — matched values without a wired replacement are an error if still used; `replace_range` replaces a custom sub-range via `range_start_offset`/`range_end_offset` (default end `-1` = whole window); `before`/`after` insert the emit relative to `insert_index` without erasing |
| `insert_index` | insertion position (used with `before`/`after`; defaults to `0` for `before`, last match for `after`) |
| `range_start_offset` / `range_end_offset` | rewrite range (used with `rewrite_mode: replace_range`), relative to the first matched instruction |
| `rule` | required — the rule object |
| `condition` | optional guard |

`rule` fields:

| field | meaning |
|---|---|
| `name` | required |
| `match` | required, non-empty list of instruction match patterns — see **sequence matching** below |
| `emit` | optional list of emit instruction patterns |
| `prune` | optional, default `true` — prune dead instructions after the step |

### Sequence matching

When `match` contains **more than one** pattern, the rule matches a **consecutive
sequence** of instructions (same semantics as sm5): pattern 1 at position *i*,
pattern 2 at *i+1*, etc. Sequences are **block-local** — a sequence cannot span a
basic-block boundary (a terminator ends the block). Overlapping sequences are
all reported; `match_mode` selects among them. Captures are shared across the
whole sequence, so a later pattern can constrain a value captured by an earlier
one via `match_capture:`.

Capture semantics (match patterns): `capture:` stores the matched instruction
or operand under the given name; `match_capture:` constrains the match — the
matched value must equal a previously captured one (a prior step's global store,
or a same-match capture). Emit operands/instructions replay captures with
`capture:`; `match_capture` is match-only.

To match several *independent* instruction kinds, use separate rule steps —
`match` is a sequence, not an OR-list.

### Terminators and control flow

Matching a terminator (`ret`, `br`, …) is allowed with `rewrite_mode: before`
(e.g. "insert before `ret`"). `replace`/`replace_range`/`after` on a terminator
is refused with a clear error — a block cannot gain or lose a terminator.

### Replacement semantics (SSA)

`replace`/`replace_range` erase the matched instructions and require explicit
replacement wiring: at least one emit must set `replace_captured` (the named
capture's uses are rewired to the emitted value), unless the emit block writes
to an output (`StoreOutput`, `TextureStore`, `BufferStore`, ...). A matched
value that remains used without a wired replacement is a validation error. `replace_captured` may reference
any capture from the rule's match **or a prior step's** (see cross-step captures).

### Dominance

SSA requires every consumed value to dominate the point of use. Emits are validated
against this at apply time: a capture consumed by an emit must be defined before the
emit's insertion point (in the same block, or in a block that dominates it). Likewise,
`replace_captured` rewiring requires the emitted value to dominate every use it takes
over in `before`/`after` modes (in `replace` mode the emit sits at the matched value's
own position, so this holds by construction). Recipes that violate this fail with an
error naming the capture and the blocks involved.

### Cross-step captures

Each applied match merges its captures into a global capture store. Later steps
resolve `capture`/`replace_captured` names from the current match first, then
from the store — so a value captured in step 1 can be emitted or replaced in
step 2. Capture names shared with a prior step act as a match constraint (the
matched value must equal the stored one).

### Pruning

After all matches of a rule step are applied, dead instructions are pruned once
(never mid-iteration), for every rewrite mode. Instructions referenced by the
cross-step capture store are never pruned. `prune: false` disables this step's
pruning.

### Match instruction pattern

Fields: `opcode` (DXIL opcode name, e.g. `Frc`), `capture` (stores the matched
instruction), `operands` (list of operand patterns).

### Match operand pattern

Full field list (`index`/`kind`/`capture`/`instruction`/`constant_int_values`/
`constant_float_values`/`component_type`/`resource_class`/`resource_kind`/
`resource_name`/`resource_name_like`/`register_index`/`space`/`export_as`) is
in the generated JSON. Key semantics:

- `kind` selects the operand family: `call`, `constant`, or `resource`.
- `component_type` (optional) restricts constant matching to a specific
  `ComponentType` (e.g. `I32`); with no constant values it matches any constant
  of that type.
- `resource_*` fields describe resource handles; `register_index`/`space` match
  the binding.
- `export_as` publishes matched resource/immediate data into the patch report.
  Numeric scalar/vector constants export their shader bits, including broadcast
  elements, data vectors and aggregate-zero constants. An explicit constant
  `component_type` is retained in the export.

### Emit instruction pattern

Fields: `opcode`, `name`, `operands`, `result_component_type` (result
`ComponentType`), `cast_opcode`, `aggregate`/`extract_index`,
`capture`/`replace_captured`, `cbuffer_field`.

`cbuffer_field: { handle, field, component }` reads a field of a cbuffer declared
with `fields` in an earlier step. It is resolved at load into `CBufferLoadLegacy`
plus `extractvalue` and needs a `name`
([resource_declarations.md](resource_declarations.md)).

Numeric `result_component_type` values are `I1`, `I8`/`U8`, `I16`/`U16`,
`I32`/`U32`, `I64`/`U64`, and `F16`/`F32`/`F64`. Unsupported component types
produce execution errors; opcode and shader-model restrictions still apply.

### Emit operand pattern

Fields: `index`, `kind` (`call`/`constant`/`resource`/`undefined`), `capture`,
`handle`, `instruction`, `constant_int_values`/`constant_float_values`,
`component_type`. An explicit constant type must agree with the instruction's
operand type; otherwise the type is signature-derived.

For `kind: constant`, entries in `constant_int_values` and
`constant_float_values` may be numeric literals or variable names, following
SM5's typed immediate array syntax. Variable names read recipe `env` values
or per-call `PatchOptions` overrides at execution time, for both match and emit
operands. `capture` retains its SSA capture meaning and does not read env.
The instruction operand type determines integer/float width. For example:

```yaml
env:
  temporal_slices: 32
  dither_strength: 0.5
# Integer instruction operand:
# {index: 1, kind: constant, constant_int_values: [temporal_slices]}
# Floating-point instruction operand:
# {index: 1, kind: constant, constant_float_values: [dither_strength]}
# Mixed vector entries:
# {index: 1, kind: constant, constant_float_values: [0.25, dither_strength]}
```

Integer env values may feed float arrays. Floating-point env values feeding
integer arrays must be finite, integral and representable at the requested width;
booleans convert to 0/1. Missing variables and invalid conversions produce execution
errors, including during matching. Integer arrays require integer operands and
float arrays require floating-point operands. Explicit emit `component_type`
must agree with the operand type; match `component_type` remains a type guard.
Constant and undefined cast sources must specify `component_type` independently
of the result type, for both `opcode` and `cast_opcode`. Captured cast sources
retain their own type. Missing or unsupported source types produce execution errors.
One array entry broadcasts to the full vector width; multiple entries must match
that width. Scalar operands require one entry. In matching, incompatible candidate
shapes are skipped; emit shape mismatches remain execution errors.
`constant_int_values` takes precedence if both arrays are populated. Emit literals
retain LLVM's existing conversion behavior.
Integer match literals use signed comparisons by default. Explicit `U8`, `U16`,
`U32` and `U64` guards use unsigned comparisons and require nonnegative literals;
`i1` literals match only 0 or 1. Float comparisons use operand precision. Env
references convert to the matched operand's type before comparison.

These arrays describe scalar/vector instruction constants, not aggregate array,
struct or pointer constants. Direct integer literals are limited to `int64_t`;
full-range `U64` values can be supplied through env variables.

The C++ `OperandPattern` and `EmitOperand` array member types are now
`std::vector<std::variant<std::string, int64_t>>` and
`std::vector<std::variant<std::string, double>>`. Callers assigning an existing
numeric `std::vector` must copy its elements into the variant array.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: apply_rule
    name: emit_blue_noise
    rewrite_mode: before
    rule:
      name: emit_blue_noise_rule
      match:
        - opcode: Ret
      emit:
        - opcode: Call
          name: blue_noise
          operands:
            - index: 0
              handle: fast_noise
```

</details>

## `check_shader_version`

| field | meaning |
|---|---|
| `name` | required |
| `major` | required — expected major version |
| `minor` | required — expected minor version |

Fails when the program's shader model does not match. Publishes `major_version` /
`minor_version` results under the step name.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: check_shader_version
    name: require_sm6
    major: 6
    minor: 0
```

</details>

## `check_opcode_count`

| field | meaning |
|---|---|
| `name` | required |
| `dxil_opcodes` | optional list of DXIL opcode names |
| `llvm_opcodes` | optional list of LLVM opcode names |

Publishes per-opcode counts under the step name (accessible via dot notation,
e.g. `count_ops.Frc`).

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: check_opcode_count
    name: count_ops
    llvm_opcodes: [Frc, Trunc, Call]
```

</details>

## `check_resource_count`

| field | meaning |
|---|---|
| `name` | required |

Counts resource declarations; publishes `textures` / `samplers` / `cbuffers` /
`uavs` / `total`.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: check_resource_count
    name: resource_counts
```

</details>

## Captures and State

- All match/emit captures share one global namespace across the recipe;
  duplicates are rejected at parse time.
- Captures persist across steps.
- Steps publish a boolean under their `name` and their results under the same
  name for dot-notation conditions.
