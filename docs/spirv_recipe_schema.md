# SPIR-V YAML Recipe Schema

JSON Schema companion: [spirv_recipe_schema.json](spirv_recipe_schema.json)

> The JSON schema is **generated** from the glaze meta that defines the parser
> surface (`tools/gen_schema.cpp`, run via the `schema_sync` ctest) and is the
> **authoritative field reference**. This page covers semantics, constraints and
> worked examples. When the YAML surface changes, regenerate with `gen_schema`
> and update this page to match.

SPIR-V recipes are specific to `dxp::spirv`. They patch the modules of Vulkan
games, and those that DXVK and vkd3d-proton translate from D3D shaders. They are
available in x64 and x86 builds.

An SM5 or SM6 recipe cannot be reused as is. SPIR-V has no saturate modifier and
no `mad`, and the same HLSL compiles to different instructions: DXC clamps a
whole vector, DXVK clamps one component at a time, glslang passes values through
variables. A pattern therefore describes the definition of a value, not a
sequence of instructions.

## Recipe Structure

`version`, `env`, `meta` and `steps` are the same as in
[SM6 recipes](sm6_recipe_schema.md#recipe-structure).

## Step Kinds

| kind | Purpose |
|---|---|
| `add_resource` | Declares textures, UAVs, buffers, samplers, inputs and outputs for later rules |
| `declare_function` | Names an emit block that later rules can call |
| `apply_rule` | Matches an instruction with its operands and rewrites it, or only captures values without `emit` |
| `check_shader_version` | Matches when the module's SPIR-V version is `major`.`minor` |
| `check_opcode_count` | Counts the instructions named in `opcodes` |
| `check_resource_count` | Counts descriptors by [class](#resource-pattern): `textures` (SRVs), `samplers`, `cbuffers`, `uavs`, `total`. An array counts once, a combined image sampler only as a texture. `thread_groups` is always 0 |

## `declare_function`

```yaml
- kind: declare_function
  name: blend
  params: [a, b, factor]
  emit:
    - { name: rest, opcode: FSub, operands: [{ constant: 1 }, { capture: factor }] }
    - { name: first, opcode: FMul, operands: [{ capture: a }, { capture: rest }] }
  return: { opcode: mad, operands: [{ capture: b }, { capture: factor }, { capture: first }] }
```

The function is expanded at the call site instead of becoming an `OpFunction`.
Its `params` therefore have no type, and the same declaration works on scalars
and vectors. They are the only captures its body can use. It can call functions
declared by earlier steps.

`emit: [{function: blend, operands: [{capture: x}, {capture: y}, {constant: 0.5, component_type: F32}], ...}]`
calls it, with one operand per parameter.

The body can contain [instructions without a result](#instructions-with-side-effects),
without a `name`. `return` is then optional: a function without one is called like
such an instruction.

## Common Step Fields

`name`, `condition` and `required` are the same as in
[SM6 recipes](sm6_recipe_schema.md#common-step-fields). With `required: false`,
`add_resource` skips a declaration that cannot be added and logs a warning.

## Conditions

[Conditions](sm6_recipe_schema.md#conditions) read the results of earlier steps,
e.g. `condition: {is: count.FMul}`. A rule's optional `name` holds whether it
matched, like the step's `name`: `condition: {is: gamma}`.

## `add_resource`

```yaml
version: 1
env:
  added_set: 7
steps:
  - kind: add_resource
    name: add_lut
    textures:
      - { handle: lut, set: added_set, binding: 45, kind: Texture3D }
    samplers:
      - { handle: linear_clamp, set: added_set, binding: 33 }
    cbuffers:
      - handle: settings
        set: added_set
        binding: 13
        type: Settings
        fields:
          - { name: strength, type: F32, default: 1 }
          - { name: tint, type: F32, width: 3 }
    inputs:
      - { handle: position, built_in: FragCoord }
  - kind: apply_rule
    name: grade
    rule:
      match: { opcode: saturate, capture: clamped, feeds: { output: 0, components: xyz } }
      emit:
        - { name: graded, opcode: ImageSampleExplicitLod, operands: [{ handle: lut }, { handle: linear_clamp }, { capture: clamped, components: xyz }, { constant: 0 }] }
        - { opcode: FMul, operands: [{ capture: graded, components: xyz }, { cbuffer_field: { handle: settings, field: tint } }], replace_captured: clamped }
```

| array key | fields |
|---|---|
| `textures` | read-only resources: `kind`, `element_type` (`F32` by default, `U32`, `I32`), `stride` |
| `uavs` | the same, plus `format` and `globally_coherent` |
| `cbuffers` | `fields` (required), `type`, `size`: see [resource declarations](resource_declarations.md#cbuffer-fields) |
| `samplers` | |
| `inputs` | `built_in`, or `location` with `component`, `comp_type`, `vector_size`, `interp_mode` |
| `outputs` | the same without `interp_mode` |

The step only declares: emits of later rules access the [resources](spirv_resources.md)
and [outputs](#shader-outputs) by their `handle`, which also becomes the variable's
`OpName`.

### Bindings

Textures, UAVs, cbuffers and samplers take a `handle`, a `set` (0 by default), a
`binding` and [`meta`](resource_declarations.md). `set`, `binding` and
`binding_limit` can name an `env` variable.

- Without `binding`, the lowest free binding of the set is chosen. With
  `reverse_bind: true` it is the highest free one below `binding_limit` (128 by
  default). An array occupies one binding.
- "Free" means unused by this module. Other stages of the pipeline and the
  game's set layout can still use it, so prefer a set the game does not have. A
  high binding can cost memory: a layout may reserve room for all bindings below
  it.
- Vulkan numbers all descriptor types together. A binding that holds another
  kind of resource is an error. Two variables of the same kind can share a binding
  when both are read-only and DXP has not chosen that binding. A resource that the
  shader or the recipe can write cannot be declared twice: capture the shader's own,
  or use the handle of the added one.
- The host adds the bindings to the pipeline layout. They are reported in
  `RecipeReport::new_bindings`: `register_index` is the binding, `space` the set.

### Textures and UAVs

`kind` uses the names of SM6 recipes, `Texture2D` by default:

| kind | texture | UAV |
|---|---|---|
| `Texture1D`, `Texture1DArray` | sampled image | storage image |
| `Texture2D`, `Texture2DArray`, `Texture3D` | sampled image | storage image |
| `Texture2DMS`, `Texture2DMSArray` | sampled image | storage image |
| `TextureCube`, `TextureCubeArray` | sampled image | none, use a `Texture2DArray` of the faces |
| `TypedBuffer` | uniform texel buffer | storage texel buffer |
| `RawBuffer` | storage buffer, `NonWritable` | storage buffer |
| `StructuredBuffer`, with `stride` | storage buffer, `NonWritable` | storage buffer |

```yaml
textures:
  - { handle: lights, set: added_set, kind: StructuredBuffer, stride: 48 }
uavs:
  - { handle: history, set: added_set, format: Rgba16f, globally_coherent: true }
  - { handle: exposure, set: added_set, kind: RawBuffer, element_type: U32 }
```

- A UAV other than a raw or structured buffer needs a `format`, named as in the
  specification (e.g. `Rgba16f`, `R11fG11fB10f`, `R32ui`). The view the host
  binds must have this format. `element_type` must match it: `U32` for `...ui`,
  `I32` for `...i`, `F32` for the others.
- `format: Unknown` accepts a view of any format, but needs the features
  `shaderStorageImageReadWithoutFormat` and `shaderStorageImageWriteWithoutFormat`.
- `stride` is a multiple of 4 up to 2048. Buffers are declared as arrays of
  32-bit words.
- Storage buffers use the storage class the module already uses, otherwise the
  one of its SPIR-V version, so they never need an extension.
- `globally_coherent` becomes the `Coherent` decoration. The Vulkan memory model
  (DXVK 3) does not allow this decoration, so there DXP marks each access a rule
  emits instead.
- UAVs have no hidden counter. Declare
  `{handle: counter, kind: RawBuffer, element_type: U32}` in `uavs` and use
  [`AtomicIAdd`](spirv_resources.md#counters).

Some required features do not show in the module's capabilities, e.g.
`fragmentStoresAndAtomics` for a UAV in a pixel shader. See the
[full list](spirv_resources.md#required-device-features).

### Input and output signatures

```yaml
inputs:
  - { handle: position, built_in: FragCoord }
  - { handle: motion, location: 5, vector_size: 3, interp_mode: linear_noperspective }
outputs:
  - { handle: velocity, location: 1, vector_size: 2 }
  - { handle: depth, built_in: FragDepth }
```

| stage | `built_in` of an input | of an output |
|---|---|---|
| vertex | `VertexIndex`, `InstanceIndex` | `Position`, `Layer`, `ViewportIndex` |
| pixel | `FragCoord`, `FrontFacing`, `PrimitiveId`, `SampleId`, `SampleMask`, `Layer`, `ViewportIndex` | `FragDepth`, `SampleMask` |
| compute | `WorkgroupId`, `LocalInvocationId`, `GlobalInvocationId`, `LocalInvocationIndex`, `NumWorkgroups` | |
| all but ray tracing | `SubgroupLocalInvocationId`, `SubgroupSize`: the lane index and lane count of the [wave](spirv_arithmetic.md#waves-and-quads). They need SPIR-V 1.3, or a module with the capability `SubgroupBallotKHR` | |

- A variable the shader already declares is reused, including a member of a block
  such as `gl_PerVertex`.
- `location` is for vertex and pixel shaders. `component` is its first component
  (0 by default), `vector_size` is 1 to 4 (by default the rest of the location)
  and `comp_type` is `F32` (default), `U32` or `I32`. For a location the shader
  already has, omitted fields come from its declaration.
- A location that overlaps another variable is an error, and so are pixel shader
  outputs of different types at one location.
- `interp_mode` uses the names of [SM6 recipes](sm6_recipe_schema.md), for pixel
  shaders. Integers are always `constant`.
- The previous stage must write an added input, and the render pass needs an
  attachment for an added output. DXP sees one module and cannot check either.
- `SampleId`, and an `interp_mode` with `sample`, make the shader run per sample.
- `FragDepth` also adds the execution mode `DepthReplacing`, which moves the depth
  test after the shader. Adding it to a shader with `EarlyFragmentTests` is an
  error.

## `apply_rule`

```yaml
version: 1
steps:
  - kind: apply_rule
    name: gamma
    match_mode: match_all
    rule:
      match:
        opcode: GLSL.Pow
        capture: encoded
        operands: [{ capture: color }, { constant: 2.2 }]
      emit:
        - { name: scaled, opcode: FMul, operands: [{ capture: color }, { constant: 0.5 }] }
        - { opcode: GLSL.Pow, operands: [{ capture: scaled }, { constant: 2.4 }], replace_captured: encoded }
```

| field | meaning |
|---|---|
| `match_mode` | `first` (default), `last` or `match_all`, in module order |
| `rewrite_mode` | `none`, `replace` (default), `before` or `after` |
| `rule.name` | optional, see [conditions](#conditions) |
| `rule.match` | one instruction with patterns for its operands |
| `rule.emit` | optional list of emit instruction patterns. At least one needs `replace_captured` or a side effect |

| `rewrite_mode` | insertion point |
|---|---|
| `none` | nothing is emitted, the rule only matches and captures |
| `replace` | where the new value can replace the old one, see [dominance](#dominance). Instructions with side effects go right after the matched one, or take its place when it has no result |
| `before` | right before the matched instruction |
| `after` | right after it |

### Opcode names

`opcode` is a SPIR-V instruction without its `Op` prefix (`FMul`,
`ImageSampleImplicitLod`), or `GLSL.` and a GLSL.std.450 function (`GLSL.Exp2`).
These names cover several instructions:

| opcode | operands | matches | emits |
|---|---|---|---|
| `saturate` | value | `GLSL.FClamp`/`GLSL.NClamp` to 0 and 1, and min and max in either order | `GLSL.NClamp`: NaN becomes 0, as in D3D |
| `mad` | a, b, c | `GLSL.Fma`, and `FAdd` of an `FMul` | `FMul` and `FAdd` |
| `ftoi`, `ftou` | a float | `ConvertFToS`, `ConvertFToU` | the same, clamped to the integer range as in D3D. NaN becomes 0 |
| `udiv`, `umod` | a, b, unsigned | `UDiv`, `UMod` | the same, with ~0 for b = 0 as in D3D |
| `constant` | none | any constant, as an operand only | - |

`FMul` also matches `VectorTimesScalar`. For the SPIR-V counterpart of each D3D
instruction and its differences, see
[arithmetic of SM5 and DXIL](spirv_arithmetic.md) and
[resource instructions](spirv_resources.md).

### Value matching

Each component of a value is traced to its definition: through copies, vector
construction, extraction, insertion and shuffles, and through variables when only
one store reaches the load. The instructions for copies and composites cannot be
matched themselves. Every component of the matched instruction must match.

Tracing also crosses function calls, which glslang and DXVK 2 leave in the
module: from a call to the returned value, and from a parameter to the argument,
also through a pointer. Tracing does not follow what a callee writes to a parameter
or to a module-scope variable, nor a call whose `return`s have different values,
except on the path to an output ([`feeds`](#feeds)).

- A rule that matches independently of the call site counts once and changes the
  callee.
- A rule that depends on the arguments of a call only matches at that call site.
  The new value is calculated after the call and replaces its result, so the callee
  stays unchanged for its other callers. An emit that needs a value only available
  in the callee is an error, except with `feeds`: the new value then reaches the
  output next to the callee's own result.
- An instruction [placed at the match](#terminators-and-control-flow) runs in
  every call of the function. A rule that depends on arguments must then match all
  call sites with `match_all`, otherwise it is an error. It changes the function
  once.

### Terminators and control flow

```yaml
- kind: apply_rule
  name: at_the_end
  match_mode: match_all
  rewrite_mode: before
  rule:
    match: { opcode: Return, entry_point: true }
    emit: [{ opcode: Nop }]
```

- The matched instruction may have no result (`Store`, `ImageWrite`, `Kill`,
  `Return`). Its operands can still be matched and captured, but the instruction
  itself cannot be captured.
- `entry_point: true` in `match` restricts the rule to the entry point function,
  `false` to the functions it calls. A `Return` of a callee does not end the
  shader, so a rule without `entry_point` that matches one and emits there is an
  error. A shader can have several `Return`s, and `Kill` ends it too.
- `emit` entries keep their order, and no memory access is placed between them and
  the matched instruction. A rule with `before` or `after`, or with a side effect,
  is never moved: a value that is not available there is an error.
- A `GroupNonUniform*` instruction depends on the invocations that execute it
  together. It is also emitted at the matched instruction, even with `replace`.
- Nothing can be inserted before a `Label`, `Phi` or `Variable`, which begin a
  block. `after` one of them inserts behind all of them.
- Nothing can be inserted after a terminator, or between a merge instruction and
  its branch. `before` the branch inserts before the merge. A terminator cannot be
  replaced.
- Compilers order calculations differently. Prefer a store or the end of the
  shader as the anchor for a side effect.

### Replacement semantics (SSA)

`replace_captured` names a capture of this rule. Without `feeds`, all uses of the
value are rewired to the emitted one, except those by the emit itself. The
capture must be the whole result of one instruction, or
[one of its two results](#two-result-instructions). The new value must have the
same type and the same number of components, or one component for all of them.

With `replace`, a matched instruction without a result is removed when no entry
has `replace_captured`: `emit: [{ opcode: Nop }]` removes a store. With
`replace_captured` it stays and uses the new value, and side effects next to it
need `before` or `after`. An instruction with both a result and a side effect (an
atomic, a call) always stays.

### Dominance

Every captured value an emit consumes must dominate the insertion point, as in
[SM6](sm6_recipe_schema.md#dominance). `replace` looks for an insertion point that
satisfies this: after the definition of the replaced value, after the matched
instruction, or after a call. When there is none, it is an error.

With `before` and `after`, a value that is also used earlier cannot be replaced.

### Cross-step captures

Later steps can use a capture in `emit`, and in `match` with `match_capture`. In
contrast to SM6, reusing the name in `capture` is an error, and
`replace_captured` only takes captures of the same rule. Emitting a capture whose
rule did not match is an error, and so is emitting one that `match_all` captured
with several different values.

### Pruning

Instructions that lose their last use are removed after the rule. Values that
later steps can still use as captures stay until the recipe ends. Other
instructions are left as they are.

### Match instruction pattern

Fields: `opcode`, `operands`, `capture`, `group_operation` and `extract` as in the
[operand pattern](#match-operand-pattern), plus [`feeds`](#feeds) and
[`entry_point`](#terminators-and-control-flow), which restrict the match.

### Match operand pattern

| key | meaning |
|---|---|
| `opcode` | the instruction that defines the value. Without it any value matches |
| `operands` | patterns for the first operands, the rest is ignored. The two operands of a commutative instruction (`FMul`, `FAdd`, ...) match in either order |
| `group_operation` | the operation of a [wave](spirv_arithmetic.md#waves-and-quads) `opcode`: `reduce`, `inclusive_scan` or `exclusive_scan`. Without it any matches. The scope is not an operand of the pattern |
| `extract` | `{indices: [0]}` or `{indices: [1]}`: one result of a [two-result](#two-result-instructions) `opcode` |
| `constant` | a number, the name of an `env` variable, or a list of 1 to 4 of them, one per component. Compared at the precision of the module's type |
| `resource` | a descriptor, a value read from it, or a pointer to it ([resource pattern](#resource-pattern)) |
| `input`, `output` | a shader input or output, or a pointer to it ([input and output pattern](#input-and-output-pattern)) |
| `capture` | names the value for `emit` and later steps, and [exports](#exports) it |
| `match_capture` | the value must equal one captured by an earlier operand or step |

### Two-result instructions

`IAddCarry`, `ISubBorrow`, `UMulExtended`, `SMulExtended`, `GLSL.ModfStruct` and
`GLSL.FrexpStruct` return a structure of two results. `extract` selects one by its
member index. Without `extract`, the pattern matches both. In `match`, a capture with
`extract` is the selected result alone, so it can be replaced while the other one
stays:

```yaml
match: { opcode: UMulExtended, extract: { indices: [1] }, capture: high, operands: [{ capture: a }, { constant: 3435973837 }] }
emit: [{ opcode: ShiftRightLogical, operands: [{ capture: high }, { constant: 2 }], replace_captured: high }]
```

A rule with a captured operand for each result can replace both.

### Resource pattern

`resource` matches a texture, a sampler, a value of a buffer, or a pointer to one
of them (e.g. what `Store` writes to). All given fields must match:

| field | meaning |
|---|---|
| `set`, `binding` | the descriptor's binding |
| `offset` | byte offset of a value in a buffer: a number, or a list with one per component |
| `resource_class` | `SRV`, `UAV`, `CBuffer` or `Sampler` |
| `resource_kind` | a [texture or buffer kind](#textures-and-uavs), `CBuffer` or `Sampler` |
| `element_type` | component type of an image: `F32`, `U32`, `I32`, `U64`, `I64` |
| `stride` | of a structured buffer, in bytes |
| `resource_name` | `OpName` of the variable or of a buffer's type |
| `resource_name_like` | regular expression that matches part of one of these names (POSIX extended, as in SM6) |

`offset` follows the module's layout decorations, so it equals the D3D offset
however the compiler splits the buffer into members:

```yaml
match:
  opcode: FMul
  operands:
    - { opcode: ImageSampleImplicitLod, operands: [{ resource: { set: 0, binding: 3 } }] }
    - { resource: { set: 0, binding: 0, offset: [16, 20, 24] }, capture: tint } # cb0[1].xyz
```

The fields after `offset` find a resource whose binding is unknown or differs
between shaders:

```yaml
match:
  opcode: ImageSampleExplicitLod
  capture: graded
  operands: [{ resource: { resource_kind: Texture3D, element_type: F32 }, capture: lut }]
```

- **Omitted `set` or `binding`.** With one of the fields after `offset`, an omitted
  `set` or `binding` matches any. Otherwise it is 0: `resource: {binding: 3}` is
  set 0, and `resource: {}` is set 0 and binding 0.
- **Combined image samplers.** GLSL and DXVK 2 declare a texture and its sampler as
  one descriptor. It matches as both: `SRV` and `Sampler`, the texture's kind and
  `Sampler`. It is exported and counted as a texture. When a module combines a
  separate texture and sampler with `OpSampledImage`, a pattern with the class or
  kind `Sampler` matches the sampler. Any other pattern, including one with only a
  binding, matches the texture. A fetch has no sampler.
- **Raw and structured buffers.** A storage buffer of `uint` with stride 4 is a
  `RawBuffer`. A pattern for a `StructuredBuffer` matches it too, because the
  module does not distinguish them: DXC compiles `ByteAddressBuffer` and
  `StructuredBuffer<uint>` to the same type, and DXVK 2 does so with all raw and
  structured buffers. The original stride is then lost and `stride` is 4. Other
  storage buffers are a `StructuredBuffer`, with a `stride` when their only member
  is an array.
- **Names.** Release builds often strip `OpName`. A pattern with a name matches
  nothing there.

Vulkan has no resource classes, so they are derived from the declaration:

| class | descriptors |
|---|---|
| `SRV` | sampled images, uniform texel buffers, input attachments (without a kind), and read-only storage buffers: `NonWritable` on the variable or on all of its members |
| `UAV` | storage images, also with `NonWritable`, storage texel buffers, other storage buffers |
| `CBuffer` | uniform buffers |
| `Sampler` | samplers |

### Input and output pattern

`input` and `output` match variables of the shader's interface. Such a pattern can
only add `capture` and `match_capture`. All fields are optional:

| field | meaning |
|---|---|
| `location` | links the variable to the other stage, the vertex buffer or the render target. Each matrix column and array element has its own |
| `built_in` | the specification's name (e.g. `FragCoord`), also for a member of `gl_PerVertex`. Mutually exclusive with `location` |
| `components` | some of `xyzw`: one for all components, or one per component. They count from the start of the location. A pointer must cover all of them |
| `interp_mode` | of a pixel shader input with a location, or of a built-in as listed in [exports](#exports): `constant` (flat) or one of the `linear` modes |

An output is usually the pointer operand of a `Store`:

```yaml
match:
  opcode: Store
  operands: [{ output: { built_in: Position } }, { capture: position }]
```

| D3D semantic | `built_in` |
|---|---|
| `SV_Position` | `Position`, as a pixel shader input `FragCoord`. Its `w` is 1 / w of the vertex shader's position, D3D's is w |
| `SV_VertexID`, `SV_InstanceID` | `VertexIndex`, `InstanceIndex`. They include the first vertex and instance of the draw, D3D's do not: a compiler may subtract `BaseVertex` and `BaseInstance` |
| `SV_IsFrontFace` | `FrontFacing` |
| `SV_SampleIndex` | `SampleId` |
| `SV_PrimitiveID` | `PrimitiveId` |
| `SV_RenderTargetArrayIndex`, `SV_ViewportArrayIndex` | `Layer`, `ViewportIndex` |
| `SV_ClipDistance`, `SV_CullDistance` | `ClipDistance`, `CullDistance` |
| `SV_Depth` | `FragDepth` |
| `SV_Target`n | none, it is `location` n |
| `SV_DispatchThreadID`, `SV_GroupID`, `SV_GroupThreadID`, `SV_GroupIndex` | `GlobalInvocationId`, `WorkgroupId`, `LocalInvocationId`, `LocalInvocationIndex` |

- Other semantics are not kept in the module, the compiler assigns them locations.
- The vertex index of a geometry or tessellation shader input is not compared.
- A dynamic index hides what follows it: a member of `gl_in[i]` is only matched by
  `input: {}`.
- The second source of dual source blending has no `location`, because it shares
  the one of the first.

### `feeds`

`feeds: {output: 0, components: xyz}` only matches values that reach this pixel
shader output without another calculation in between. The value can be one of
several that control flow merges there. In other stages, nothing matches. `output`
is a location (0 by default), `components` are some of `xyzw` (all by default).

With `feeds`, `replace_captured` only rewires the path to these components. Other
uses of the value, in the shader or in other components, keep the old one:

```yaml
rule:
  match:
    opcode: saturate
    capture: clamped
    operands: [{ capture: color }]
    feeds: { output: 0, components: xyz }
  emit:
    - { capture: color, replace_captured: clamped }
```

This removes the clamp of the color and keeps the one of alpha, even when a single
instruction clamps both. Only the capture of the matched instruction can be
replaced with `feeds`.

### Emit instruction pattern

An entry is an [operand pattern](#emit-operand-pattern) that can also have a
`name`, for later entries, and [`replace_captured`](#replacement-semantics-ssa).

Every instruction in the [arithmetic](spirv_arithmetic.md) and
[resource](spirv_resources.md) tables can be emitted. `CompositeConstruct` takes 2 to 4
scalars or vectors and makes a vector of all of their components. Textures, samplers
and buffers are added ones or [the shader's own](spirv_resources.md#resource-operands).

`image_operand` marks the optional image operands of such an instruction. They
come last, in any order: `Bias`, `Lod`, `Grad` (twice, for x and y),
`ConstOffset`, `Offset`, `Sample`, `MinLod`.

```yaml
emit:
  - opcode: ImageSampleImplicitLod
    operands: [{ handle: lut }, { handle: linear_clamp }, { capture: uv }, { image_operand: Bias, constant: -1 }, { image_operand: ConstOffset, constant: [1, 0] }]
    replace_captured: old
```

A [two-result](#two-result-instructions) instruction returns a value of two
components, `x` for the first result and `y` for the second. For example, the high
half of a product:

```yaml
emit:
  - { name: product, opcode: UMulExtended, operands: [{ capture: a }, { constant: 3435973837 }] }
  - { opcode: ShiftRightLogical, operands: [{ capture: product, components: y }, { constant: 2 }], replace_captured: quotient }
```

Derivatives (`DPdxFine`, ...) are for pixel shaders only. A
[wave](spirv_arithmetic.md#waves-and-quads) instruction that reduces or scans
needs a `group_operation`. All wave instructions need SPIR-V 1.3 and a device that
supports them:

```yaml
emit:
  - { opcode: GroupNonUniformFMax, group_operation: reduce, operands: [{ capture: brightness }], replace_captured: brightest }
```

### Emit operand pattern

An operand is exactly one of `opcode`, `function`, `capture`, `constant`, `handle`
or `cbuffer_field`.

- `capture` is a captured value or the `name` of an earlier entry.
- `function` calls a [declared function](#declare_function), with `operands` for its
  parameters.
- `handle` is an added input, or as an operand a texture, a sampler or a buffer.
- `cbuffer_field: {handle: settings, field: gain}` reads a whole field of an added
  cbuffer.
- `components: zyx` selects and reorders components of the value, also of an
  `opcode` or a `function`.
- The operands of a calculation must have the same type (except e.g. the condition of
  `Select`), and constants take it from the others. `component_type` is for constants
  without such a context: those that are not an operand, and one of the operands when
  all are constants.
- `result_component_type` is required for conversions (`ConvertFToU`, `UConvert`,
  `Bitcast`, ...) and refused elsewhere.
- Types other than 32-bit ones and bool must already exist in the module.
- Scalars and vectors can be mixed: a scalar is used for every component.

### Instructions with side effects

The instructions below have no result. They can only be entries of `emit`, without
`name` and `replace_captured`, and a rule with one does not have to replace anything.
They run at the [matched instruction](#terminators-and-control-flow) and are never
pruned, nor are their operands:

| opcode | operands |
|---|---|
| `Nop` | none. It does nothing, but marks where a rule matches |
| `StoreOutput` | an output and the value, see [shader outputs](#shader-outputs) |
| `Kill` | a bool: the pixel is [discarded](#discard) where it is true |
| `ImageWrite`, `RawBufferStore`, `Store` | the [destination](spirv_resources.md) and the value |
| `ControlBarrier`, `MemoryBarrier` | [scopes and semantics](spirv_resources.md#barriers) |

`LoadOutput`, `ImageRead`, [atomics](spirv_resources.md#atomics) and reads of a
buffer the shader can write also run at the matched instruction. They have a
result, so they can have a `name`, replace a value and be an operand.

### Shader outputs

```yaml
- kind: add_resource
  name: add
  outputs:
    - { handle: velocity, location: 1, vector_size: 2 }
    - { handle: color, location: 0 }
- kind: apply_rule
  name: at_the_end
  match_mode: match_all
  rewrite_mode: before
  rule:
    match: { opcode: Return, entry_point: true }
    emit:
      - { opcode: StoreOutput, operands: [{ handle: velocity }, { constant: [0, 0] }] }
      - { name: drawn, opcode: LoadOutput, operands: [{ handle: color, components: xyz }] }
      - { opcode: StoreOutput, operands: [{ handle: color, components: xyz }, { opcode: FMul, operands: [{ capture: drawn }, { constant: 0.5 }] }] }
```

The output is the `handle` of an [added](#input-and-output-signatures) one, which
can already exist in the shader, or the `capture` of a pointer to one:

```yaml
match: { opcode: Store, operands: [{ output: { built_in: Position }, capture: position }, { capture: value }] }
emit: [{ opcode: StoreOutput, operands: [{ capture: position, components: w }, { constant: 1 }] }]
```

- `components` selects the components of the output to write or read, in this order.
  The others keep their value. Without `components`, the access covers the whole
  output, or what the captured pointer points to.
- The value needs the type of the output and as many components, or one for all.
  Constants take the type.
- `LoadOutput` returns what the shader and rules have written so far. A later store
  does not change the returned value. It is an error when a path reaches the
  `LoadOutput` without a store.
- **An added output must be written on every path through the shader** that does
  not discard the pixel, in all of its components. This is checked after the whole
  recipe, so several rules can write it together. When the writing rule may not match
  or has a `condition`, give the `add_resource` step the same condition: an added
  output that stays unwritten is an error as soon as any rule changes the module.
  Outputs the shader already had are not checked.
- `feeds` and patterns of later steps see what a rule has written.
- **`FragDepth`.** A shader can promise the depth test that its depth is only
  greater, less or unchanged (`DepthGreater`, `DepthLess`, `DepthUnchanged`, D3D's
  `SV_DepthGreaterEqual` and `SV_DepthLessEqual`). The test may rely on it, so
  `StoreOutput` to `FragDepth` removes the execution mode, and with it the early test
  it allows. `replace_captured` on the shader's own value keeps the mode, so use
  `StoreOutput` when the new depth can break the promise. With `EarlyFragmentTests` a
  written depth has no effect, so `StoreOutput` is an error.

### Input interpolation

```yaml
- kind: add_resource
  name: add
  inputs: [{ handle: uv, location: 1, vector_size: 2 }]
- kind: apply_rule
  name: at_the_sample
  rule:
    match: { opcode: FMul, capture: product, operands: [{ input: { location: 0 }, capture: color }] }
    emit:
      - { name: there, opcode: GLSL.InterpolateAtOffset, operands: [{ handle: uv }, { constant: [0.25, -0.25] }] }
      - { name: color_there, opcode: GLSL.InterpolateAtCentroid, operands: [{ capture: color }] }
      - { opcode: FMul, operands: [{ capture: color_there }, { capture: there, components: x }], replace_captured: product }
```

`GLSL.InterpolateAtCentroid`, `GLSL.InterpolateAtSample` and
`GLSL.InterpolateAtOffset` are HLSL's `EvaluateAttributeCentroid`,
`EvaluateAttributeAtSample` and `EvaluateAttributeSnapped`, for pixel shaders.

- The input is the `handle` of an added one, or the `capture` of a value read from
  one or of a pointer to one. It must have a location and 32-bit floats: built-ins
  such as `FragCoord` are refused. `components` selects some of its components.
- The sample is an integer. The offset is two floats, in pixels from the center, y
  down. D3D's integer offset is in 1/16 of a pixel, so divide it by 16. Vulkan only
  guarantees D3D's range, -0.5 to 0.4375. The device limits are
  `minInterpolationOffset` and `maxInterpolationOffset`.
- These instructions add the capability `InterpolationFunction`, which needs the
  feature `sampleRateShading`. The shader still runs once per pixel.

### Discard

```yaml
emit: [{ opcode: Kill, operands: [{ opcode: FOrdLessThan, operands: [{ capture: alpha }, { constant: 0.5 }] }] }]
```

This is SM5's `discard_nz`. For `discard_z`, wrap the condition in a `LogicalNot`.

- When the module declares the capability `DemoteToHelperInvocation`, DXP emits that
  instruction, as in D3D: the pixel is not written, and derivatives in its neighbors
  stay defined. Modules of DXVK, and of DXC for Vulkan 1.3, declare it when they
  discard pixels themselves.
- Otherwise DXP emits `Kill`, so the host has no feature to enable. Derivatives after
  it are undefined in the neighbors, so place it after the texture reads.

### Exports

A captured constant is reported in `RecipeReport::immediate_values`. A captured
descriptor, input or output is reported in `RecipeReport::resource_usage`, under
the name of the `capture`. There is no `export_as` as in SM5.

| field | descriptors | inputs and outputs |
|---|---|---|
| `binding_class` | `Texture`, `Uav`, `CBuffer`, `Sampler`, by [class](#resource-pattern) | `Input`, `Output` |
| `register_index`, `space` | binding and set | location (0 for a built-in) and 0 |
| `dimension` | of textures and storage buffers | - |
| `return_type` | of images. `UNorm` and `SNorm` only for storage images that declare their format, a sampled one is `Float` | - |
| `structure_stride` | of a `StructuredBuffer`, when known | - |
| `accessed_components` | the components D3D's instruction would select, see below | the captured components |
| `semantic` | - | of a built-in with a D3D semantic |
| `built_in` | - | the specification's name |
| `interpolation` | - | of a pixel shader input with a location, and of a built-in that D3D declares one for, see below |

`accessed_components` corresponds to SM5's report, the swizzle or mask of the
operand:

| captured | components |
|---|---|
| a component of a cbuffer | its position in the 16-byte register |
| a texture or a storage image | all four, though the shader may use fewer. `x` for a comparison (except a gather) and for the sample count, `xy` for `ImageQueryLod` |
| components of a storage buffer | their positions, counted from the lowest captured one |
| the pointer of a `Load` or `Store` | as many as it reads or writes, from `x` |
| a storage buffer in `ArrayLength` | all four |
| a sampler, and the destination of an atomic | none |

`interpolation` of a built-in is what D3D declares, unless the module decorates it
otherwise: `linear_noperspective` for `FragCoord`, `constant` for `PrimitiveId`,
`FrontFacing`, `SampleId`, `Layer` and `ViewportIndex`, `linear` for `ClipDistance`
and `CullDistance`. Other built-ins have none.

### Errors

A rule without a match is not an error, see
[`required`](sm6_recipe_schema.md#common-step-fields). `Execute` returns an error
and no module when a rule matches but cannot be applied, e.g. when types differ or
a captured value does not dominate the insertion point. A malformed or truncated
module is an error too.

DXP does not validate the output. Run `spirv-val` on it when writing a recipe.

## Captures and State

These are the same as in [SM6 recipes](sm6_recipe_schema.md#captures-and-state).
See [cross-step captures](#cross-step-captures) for the differences.

## Not carried over

Features of SM5 and SM6 recipes that SPIR-V recipes do not have, and their
replacements:

| SM5, SM6 | instead |
|---|---|
| `rewrite_mode: replace_range`, `range_start_offset`, `range_end_offset`, `insert_index`, a `match` that lists several instructions, and the blobs of SM5 (`match_blob`, `emit_blob`, `scope`) | One pattern with its operands. Compilers interleave other instructions, so adjacency means nothing. Replace the last value: instructions that lose their last use are pruned. `before` and `after` refer to the matched instruction, the last one of the calculation |
| `temps` (SM5) | The `name` of an `emit` |
| `declare_template`, `template` (SM5) | [`declare_function`](#declare_function) |
| `repeat` (SM5) | Write the entries out, with YAML anchors and aliases to keep them short. SM6 has none either |
| `export_as` | `capture`, see [exports](#exports) |
| `upgrade_to_sm51`, `update_metadata` (SM5) | Nothing: a `set` always works, and DXP keeps the entry point's interface up to date |
| `has_counter` (SM5) | A separate buffer and [`AtomicIAdd`](spirv_resources.md#counters) |
| One recipe for all | One file each for SM5, SM6 and SPIR-V. Bindings, names and instructions differ |

Instructions without a counterpart are listed with the reasons under
[arithmetic](spirv_arithmetic.md#not-carried-over), and in the rows with a `-` in
the third column of [resource instructions](spirv_resources.md#textures).

## C++

```cpp
#include <dxp/spirv/Recipe.hpp>

const auto recipe = dxp::spirv::Recipe::ParseFromFile("unclamp.recipe.yml");
const auto report = recipe->Execute(module_bytes);  // std::span<const uint8_t>
if (report && report->modified) UseModule(report->output_bytes);
```

A patched module can need more than the original. `RecipeReport::added_capabilities`
and `added_extensions` list what it declares and the input does not, with the
specification's names (`Geometry`, `SPV_KHR_storage_buffer_storage_class`). Before
using the module, the host must check that the device has the corresponding
features and extensions enabled. `dxp spirv patch` prints them.
