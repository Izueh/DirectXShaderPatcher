# SM5 YAML Recipe Schema

JSON Schema companion: [sm5_recipe_schema.json](sm5_recipe_schema.json)

> The JSON schema is **generated** from the glaze meta that defines the parser
> surface (`tools/gen_schema.cpp`, run via the `schema_sync` ctest) and is the
> **authoritative field reference** (every key, enum value, and step shape).
> This page deliberately does **not** re-enumerate every field — it covers
> semantics, constraints, and worked examples. For any key-level question,
> read the generated JSON.
> When the YAML surface changes, regenerate with `gen_schema` and update this
> page to match.

SM5 recipes are specific to `dxp::sm5` / DXBC token
IR patching.

## Recipe Structure

Every SM5 recipe is a YAML document with the following top-level keys:

| key | required | meaning |
|---|---|---|
| `version` | optional, defaults to `1` | application-defined recipe revision, an unsigned 32-bit integer |
| `env` | optional | variable definitions accessible via conditions |
| `meta` | optional | opaque host metadata, any YAML value; reported by `Recipe::GetMeta()` and never interpreted by DXP (see [resource_declarations.md](resource_declarations.md#recipe-level-meta)) |
| `upgrade_to_sm51` | optional: `never` (default), `auto`, `always` | whether the patched shader is written as SM5.1, see [sm51_upgrade.md](sm51_upgrade.md). `never` keeps SM5.0 and refuses a `space`, `auto` upgrades when an `add_resource` declaration has a non-zero `space`, `always` whenever the recipe changes the shader |
| `steps` | required | non-empty array of step objects, executed in order |

Each step has a unique `name` and a `kind` that determines its behaviour.

`Recipe::GetVersion()` returns the parsed `version` from either `ParseFromText`
or `ParseFromFile`. Include it in shader cache keys and bump it when a recipe
changes to invalidate cached shaders from previous revisions. It does not select
a schema or shader model. Recipes built in C++ also default to `1`; pass a
revision to the constructor, such as `dxp::sm5::Recipe recipe(2)`, to set it.

## Step Kinds

| kind | Purpose |
|---|---|
| `add_resource` | Declares resources (textures, raw/structured buffers, cbuffers, samplers, UAVs, input/output signatures, temps) |
| `apply_rule` | Matches instruction patterns and rewrites them (or probes without mutating) |
| `check_shader_version` | Filters unless the program shader model matches `major`/`minor` (mismatch is a non-error no-match) |
| `check_opcode_count` | Counts occurrences of requested opcodes and publishes results |
| `check_resource_count` | Counts resource declarations and publishes results |
| `declare_template` | Declares a reusable instruction template (temps + emit block) that `apply_rule` emit entries instantiate via `template:` |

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
| `is` | Truthy check — the named variable/state/result resolves to a truthy value |
| `eq` / `ne` / `gt` / `gte` / `lt` / `lte` | Comparison — `lhs` vs `rhs`, both typed literals or variable references |
| `and` | All children must be true |
| `or` | At least one child must be true |
| `not` | Inverts the containing condition (default `false`) |

Comparison operands are typed: string values are treated as variable references
(resolved via dot notation or the variable store), everything else as a literal,
so both `eq: {lhs: count_ops.mov, rhs: 0}` and `eq: {lhs: 0, rhs: count_ops.mov}`
are valid. Numbers of different types compare by value. A bool can only be
compared with another bool; comparing it with a number is always `false`, even
with `ne`. Missing values resolve to `false`.

## `add_resource`

Declares resources (textures, raw/structured buffers, cbuffers, samplers, UAVs,
input/output signatures, temps). All declaration arrays use the same element
shape; only the relevant fields are honored per declaration type:

| field | applies to | meaning |
|---|---|---|
| `handle` | all | unique identifier; referenced by `apply_rule` emit operands via `handle` |
| `register_index` | all | explicit bind point, or omitted for auto-assign |
| `space` | textures, raw/structured resources, cbuffers, samplers, uavs | register space: a number, or the name of an `env` variable that holds it (so the host picks it when it runs the recipe). Default `0`. A non-zero space needs `upgrade_to_sm51: auto` and makes the output SM5.1; the register is then chosen inside that space, so `t0` in space 100 sits beside the game's `t0` in space 0 |
| `reverse_bind` | all | auto-assign in reverse order: take the **highest** free slot (scan down from the max) instead of the lowest. Game shaders commonly occupy the low registers, so taking the lowest free slot can collide with the game's own bindings (and those overrides are never restored) — reverse order lands the patched resource far from the game's usage (e.g. t127 for textures). |
| `elements` | cbuffers | number of 16-byte elements (derived from `fields` when omitted) |
| `fields` | cbuffers | `{ name, type, width, offset, default, meta }` layout; recipe-side only, see [resource_declarations.md](resource_declarations.md) |
| `meta` | textures, raw/structured, cbuffers, samplers, uavs | opaque metadata for hosts, reported verbatim and never interpreted |
| `interpolation` | inputs | `InterpolationMode` key (`linear`, `constant`, …) |
| `semantic_name` | inputs, outputs | the element's semantic (`TEXCOORD`, `SV_PrimitiveID`, `SV_Target`, …); needs `update_metadata` |
| `semantic_index` | inputs, outputs | semantic index, default `0`; `SV_Target<n>` is always in `o<n>` |
| `comp_type` | inputs, outputs | `F32` (default), `U32` or `I32`; system values have a fixed type |
| `vector_size` | inputs, outputs | components, 1..4 (default 4); sets the declaration's mask (`v3.xy`) |
| `mode` | samplers | `SamplerMode` key (`default`, `comparison`, `mono`) |
| `kind` | uavs | `typed`, `raw`, or `structured` |
| `stride` | structured_resources, uavs | byte stride (required for structured resources) |
| `dimension` | textures | `ResourceDimension` key (`texture3d`, `texture2darray`, etc.) |
| `globally_coherent` | uavs | bool |
| `has_counter` | uavs | bool |

### Metadata (`update_metadata`)

A pipeline links stages by their signature chunks (ISGN/OSGN and the ISG1, OSG1
and OSG5 variants), not by the `dcl_input`/`dcl_output` instructions, so an
input or output added only to the code is invisible to the runtime. With
`update_metadata: true` on the step, each of its `inputs` and `outputs` needs a
`semantic_name` and becomes an element of every signature chunk of that kind:
the chunk keeps its format and its register order, the semantic gets its system
value, component type and masks as FXC would write them, and STAT counts the
declaration. Vertex and pixel shaders only.

| stage | inputs | outputs |
|---|---|---|
| vertex | any non-SV semantic; `SV_VertexID`, `SV_InstanceID` (`dcl_input_sgv`) | any non-SV semantic; `SV_Position`, `SV_ClipDistance`, `SV_CullDistance`, `SV_RenderTargetArrayIndex`, `SV_ViewportArrayIndex` (`dcl_output_siv`) |
| pixel | any non-SV semantic; `SV_Position` (always noperspective), `SV_ClipDistance`, `SV_CullDistance`, `SV_RenderTargetArrayIndex`, `SV_ViewportArrayIndex` (`dcl_input_ps_siv`); `SV_PrimitiveID`, `SV_IsFrontFace`, `SV_SampleIndex` (`dcl_input_ps_sgv constant`) | `SV_Target` 0..7 only |

The register is chosen among those neither a declaration nor the signature
uses (signatures often list registers the code never reads). Values the input
assembler or the rasterizer generates (`SV_VertexID`, `SV_InstanceID`,
`SV_PrimitiveID`, `SV_IsFrontFace`, `SV_SampleIndex`) go after every other
element, where the compiler places them. Adding a semantic the signature
already has, a register it already uses, or a semantic the stage can't take
fails; with `required: false` that element is skipped and leaves neither a
declaration nor a signature element behind.

```yaml
- kind: add_resource
  name: primitive_id
  update_metadata: true
  inputs:
    - { handle: primitive, semantic_name: SV_PrimitiveID }   # -> dcl_input_ps_sgv constant v3.x, primitive_id
```

The same switch describes the step's resources in the reflection (RDEF), under
their `handle`, as FXC describes the HLSL resource: float4 textures and typed
UAVs, byte address and structured buffers (with their stride, and the counter
of a UAV that has one), comparison samplers, and constant buffers with the
variables of their `fields` (names, offsets, types). A shader whose reflection
was stripped gets an RDEF that describes the added resources only (with a
warning); a handle the reflection already names is an error.

Independently of the switch, the written shader always carries:

- **SFI0** with the optional features the final code uses, as FXC sets them: UAVs
  outside the pixel and compute stages, UAV registers u8 and up in SM5.0, a
  vertex shader writing `SV_RenderTargetArrayIndex`/`SV_ViewportArrayIndex`.
- **RDEF in the output's layout.** An SM5.1 output (an upgrade, or SM5.1 input)
  has every binding with its space and range id, the ids its declarations have
  in the code. A 5.0 RDEF that can't be carried to 5.1 (a resource array, a
  binding with no declaration) is left out, as it used to be always, unless the
  recipe added reflection to it: then the run fails.

`temps` entries are either string handles or `{name, count}` arrays: a
`count` declares a temp array of that many registers starting at the binding
(base register + element). An emit temp operand references an array element
via `handle: {name, element_index}` — the element (literal or variable,
e.g. the 0-based `iteration` variable) is added to the base register (1-D
register = base + element, NOT 2-D index entries).

Register limits: textures/raw/structured ≤ 127, cbuffers ≤ 14, samplers ≤ 15,
uavs ≤ 63, inputs ≤ 31, outputs ≤ 7.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: add_resource
    name: my_declarations
    textures:
      - handle: my_texture
    samplers:
      - handle: my_sampler
        register_index: 11
        mode: comparison
    temps: [temp0, temp1]
```

</details>

## `apply_rule`

Matches instruction patterns and rewrites them (or probes without mutating).

| field | meaning |
|---|---|
| `name` | required, unique |
| `required` | optional, default `true` — stop-fast on no-match; the step is reported failed (success=false) and remaining steps do not run |
| `match_mode` | optional: `first`, `last`, `match_all` (default `first`) |
| `rewrite_mode` | optional: `none`, `replace`, `before`, `after`, `replace_range`, `before_last_return` (default `replace`). `replace` swaps the **entire matched sequence** with the emit block; `replace_range` replaces a custom sub-range via `range_start_offset`/`range_end_offset` (default end `-1` = whole window); `before`/`after` insert the emit relative to `insert_index` without erasing; `before_last_return` inserts the emit before the **last** `ret`/`retc` in the program — match patterns are optional in this mode (usable as a guard) and it is designed for blob insertion via `blob:` emit entries |
| `insert_index` | insertion position (used with `before`/`after`; defaults to `0` for `before`, last match for `after`) |
| `range_start_offset` / `range_end_offset` | rewrite sub-range for `rewrite_mode: replace_range`, relative to the first matched instruction; `range_end_offset: -1` (default) extends to the last matched instruction |
| `rule` | required (optional when `match_blob` is used with no interior rewriting) — the rule object |
| `match_blob` | optional blob window capture — see **Blob capture and reinsertion** below. XOR with `match` and `scope` |
| `emit_blob` | optional window disposition, only valid with `match_blob`: `mode: none` (default), `replace`, `before`, `after` |
| `scope` | optional name of a previously captured blob — the step's rule runs against the blob interior instead of the shader; the shader is never touched. XOR with `match` and `match_blob` |
| `condition` | optional guard |

## Blob capture and reinsertion

`match_blob` captures a **window** of instructions delimited by a start and an end
pattern: `match_start` matches at position *i*, `match_end` at position *j >= i*,
and everything in between (inclusive) is the window. The window is stored **by
value** under `match_blob.capture` in the global capture namespace.

```yaml
steps:
  # capture + interior rewrite + splice back in one step
  - kind: apply_rule
    name: fix_window
    match_blob:
      match_start: {opcode: mov}
      match_end: {opcode: sample_l}
      capture: my_block
    emit_blob:
      mode: replace   # none (default) | replace | before | after
    rule:             # scoped to the blob interior
      match_mode: match_all
      rewrite_mode: replace
      match:
        - opcode: frc
      emit:
        - opcode: mov
          operands: [...]
```

Semantics:

- **`emit_blob: mode`** controls what happens to the captured window after
  interior rewriting: `none` (default — shader untouched, store updated with the
  post-mutation copy), `replace` (transformed blob replaces the window in the
  same execution pass), `before`/`after` (transformed blob inserted before the
  window start / after the window end; the original window is preserved).
- **Interior rules** run against the blob's own instruction vector with full
  `rewrite_mode` freedom (including `insert_index` — the blob interior is
  concrete at run time). An interior failure is a hard error naming the blob and
  the rule.
- **`scope:`** steps mutate a previously captured blob (the shader is never
  touched). Reinsertion goes through a `blob:` emit entry in a later step.
- **`blob: <name>` emit entries** expand a stored blob into any emit stream
  (deep copy — each emit produces an independent duplicate). Mutually exclusive
  with `opcode` and `capture` on the same emit entry.
- The capture store always holds the **post-mutation** copy, so "modify in the
  same step" and "save for later" compose predictably.
- `before_last_return` pairs naturally with blob insertion: match patterns are
  optional, and the emit stream (which may contain `blob:` entries) is inserted
  before the program's last `ret`/`retc`.

Example — capture a window, then insert it before the last return:

```yaml
steps:
  - kind: apply_rule
    name: stash_block
    match_blob: {match_start: {opcode: mov}, match_end: {opcode: sample_l}, capture: stash}
  - kind: apply_rule
    name: insert_before_last_ret
    rewrite_mode: before_last_return
    rule:
      emit:
        - blob: stash
```

`rule` fields:

| field | meaning |
|---|---|
| `match` | required, non-empty list of instruction match patterns |
| `emit` | optional list of emit instruction patterns |

### Match instruction pattern

| field | meaning |
|---|---|
| `opcode` | opcode to match (SM5 canonical name, e.g. `mov`) |
| `capture` | stores the matched instruction under this name |
| `saturate` | optional bool |
| `interpolation` | optional `InterpolationMode` |
| `test_boolean` | optional int |
| `operands` | list of operand patterns |
| `dimension` | optional `ResourceDimension` — matches declaration dimension |
| `return_type` | optional array of 4 `ResourceReturnType` — matches per-component return types |
| `structure_stride` | optional uint — matches structured buffer stride |
| `access_pattern` | optional `CbufferAccessPattern` — matches cbuffer access pattern |
| `mode` | optional `SamplerMode` — matches sampler mode |
| `uav_flags` | optional uint — matches UAV flags |

### Emit instruction pattern

| field | meaning |
|---|---|
| `opcode` | opcode to emit (mutually exclusive with `capture`) |
| `capture` | emits a previously captured instruction |
| `saturate` / `interpolation` / `test_boolean` | optional overrides |
| `operands` | list of emit operand patterns |
| `dimension` | optional `ResourceDimension` — emitted declaration dimension |
| `return_type` | optional array of 4 `ResourceReturnType` — emitted per-component return types |
| `structure_stride` | optional uint — emitted structured buffer stride |
| `access_pattern` | optional `CbufferAccessPattern` — emitted cbuffer access pattern |
| `mode` | optional `SamplerMode` — emitted sampler mode |
| `uav_flags` | optional uint — emitted UAV flags |
| `template` | instantiates a template declared by a preceding `declare_template` step (mutually exclusive with `opcode`, `capture`, and `blob`) |
| `params` | caller-provided params (template entries only): map of declared param name → add_resource temp name or capture name (puts caller handles in scope for the template); rejected on `opcode`/`capture`/`blob:` entries |
| `repeat` | per-iteration repeat: `times` (literal, `>= 1`) + `params` (typed value arrays, one length-`times` array per param); on `template:` entries it repeats the whole template body `times` times with caller params; on `template` emits the repeat + params are template-set (see `declare_template`); on `opcode`/`capture`/`blob:` entries it emits `times` identical copies with per-iteration param binding |

YAML anchors/aliases (`&`/`*`) are supported anywhere in a recipe: an emit
entry (or any other fragment) anchored once and aliased elsewhere expands
identically to writing it twice — reuse emit blocks across rules and templates
without engine support:

```yaml
emit:
  - &center_tap
    opcode: sample_c_lz
    operands: [ ... ]
  - *center_tap
```

Emit operands are validated at Validate time — rule emits and template emits
are validated by the same shared validation:

- Operand count must match the opcode layout (e.g. `mov` = 2, `add` = 3).
- A temp/temp-array `handle:` operand must carry an explicit `components:`
  (temp handles carry no component mode); `capture:` operands inherit the
  captured operand's component mode instead.
- The destination (first) operand must use `mask` selection mode (not
  swizzle/select).

### Operand pattern (match and emit)

Full field list (any/type/indices/immediates_u32–f64/handle/components/modifier/
capture/match_capture/export_as) is in the generated JSON. Key semantics:

- An operand may use explicit `indices` OR shorthand immediates arrays
  (`immediates_u32` … `immediates_f64`), not both.
- Shorthand entries are literals or variable names (resolved from recipe env). A variable is
  converted by value to the array's type: `cell: 4.0` in `immediates_f32` is `4.0f`, `shift: 16`
  in `immediates_f32` is `16.0f`, `shift: 16` in `immediates_u32` is `16`. Integer arrays take
  integers, bools and integral doubles in range; a value the array can't represent (`4.5` in
  `immediates_u32`) fails the run. In match patterns a variable entry matches its converted value
  only; a missing variable matches nothing.
- `handle` resolves a declaration handle from an `add_resource` step (emit only)
  and requires an explicit `type`. Cannot be combined with `indices` or
  `immediates_*` arrays.
  On a `constant_buffer` operand, `handle: { name, field }` reads a cbuffer field
  by name. It is resolved at load into `element_index` plus a component selection,
  and needs the cbuffer to be declared with `fields` in an earlier step
  ([resource_declarations.md](resource_declarations.md)).
  In emit patterns, a temp/temp-array `handle:` operand requires explicit
  `components:` (rejected at Validate time); `capture:` operands need no
  `components:` — they inherit the captured operand's selection.
- `capture` names the operand: in a match pattern it stores the matched operand
  under that name; in an emit operand it replays a previously captured operand
  (same-match first, then the cross-step global store). Explicit `indices`
  replace captured index entries position by position, resolved like any emit
  index (literal, `capture:` of a captured index value, relative operand); an
  `any: true` entry keeps the captured operand's entry at that position, so
  `capture: view, indices: [{any: true}, {immediate_lo: 36}]` reads row 36 of
  the captured cbuffer's register. `any: true` in an emit needs the operand's
  `capture` (rejected at validation otherwise). Typed immediates are ignored
  when capture is present. `handle` overrides the first index entry but preserves subsequent
  entries (e.g. cbuffer element_index). Conflicting sources
  (`handle`+`immediates_*`, `indices`+`immediates_*`) are rejected.
- `match_capture` (match patterns only) constrains the match: the operand must
  equal a previously captured operand (a prior step's global store, or a
  same-match capture). It is rejected in emit patterns.
- `export_as` publishes the operand's resource/immediate data into the patch
  report. Works with or without `capture`; resource and signature exports are
  enriched with the operand's declaration info (see below).
- `decl` (match patterns only) cross-references the operand against its
  declaration — see **Declaration cross-reference (`decl:`)** below. Rejected
  in emit patterns.

### Declaration cross-reference (`decl:`)

A nested `decl:` subobject on a **match** operand constrains the operand's
register to a declaration whose payload matches all specified fields. The
engine indexes the shader's `dcl_*` instructions by register bind point and
keeps the index up to date as steps mutate the program, so constraints see
declarations added by earlier `add_resource` steps.

| field | valid operand types | resolved against |
|---|---|---|
| `dimension` | `resource`, `unordered_access_view` | the resource/UAV dcl for the operand's register (`texture2d`, `texture2darray`, `texture3d`, `raw_buffer`, …) |
| `return_type` | `resource`, `unordered_access_view` | array of 4 `ResourceReturnType` keys, compared per component |
| `structure_stride` | `resource`, `unordered_access_view` | byte stride (structured buffers) |
| `mode` | `sampler` | `dcl_sampler` mode (`default`, `comparison`, `mono`) |
| `access_pattern` | `constant_buffer` | `dcl_constant_buffer` access pattern |
| `semantic` | `input`, `output` | SIV/SGV NameToken of the signature dcl (`position`, `primitive_id`, `is_front_face`, …) — what HLSL spells SV_Position etc. |
| `interpolation` | `input` | `dcl_input_ps*` interpolation mode |

Semantics:

- Every specified field must equal the declaration — missing declaration or
  unresolvable register index is a **no-match**, never an error.
- Field/type mismatches (`dimension` on a sampler, `semantic` on a temp, …)
  are rejected at validation time (validation runs lazily on the first
  `Execute`, not at parse).
- Geometry-shader vertex-axis inputs are unsupported by design: signature
  constraints key on the attribute axis only.

```yaml
# match samples whose texture register is declared as texture2darray
- kind: apply_rule
  name: patch_array_samples
  rule:
    match:
      - opcode: sample
        operands:
          - any: true
          - any: true
          - type: resource
            decl:
              dimension: texture2darray
          - any: true

# match reads of the SV_Position input, whatever v# it lives on
- kind: apply_rule
  name: guard_position_read
  rule:
    match:
      - opcode: mad
        operands:
          - any: true
          - any: true
          - any: true
          - type: input
            decl:
              semantic: position
```

### Enriched exports

When an operand with `export_as` resolves to a declaration, the published
`ResourceUsage` carries the declaration payload alongside the existing fields
(`handle`, `binding_class`, `register_index`, `accessed_components`):

| payload | set for | meaning |
|---|---|---|
| `dimension` | textures, UAVs | `ResourceDimension` value from the dcl |
| `return_types` | textures, UAVs | per-component `ResourceReturnType` values |
| `structure_stride` | structured buffers/UAVs | byte stride |
| `semantic` | inputs, outputs | `SignatureSemantic` value (position, primitive_id, …) |
| `interpolation` | pixel shader inputs | `InterpolationMode` value |

Exports of operands with no resolvable declaration leave these unset. Input
and output operands are now exportable (handle `input` / `output`); previously
only resource/sampler/cbuffer/immediate operands published data.

### Index pattern

Fields: `any`, `representation` (`immediate32` … `immediate64_plus_relative`),
`immediate_lo`/`immediate_hi`, `capture`/`match_capture`, `relative_operand`
(nested operand pattern for relative addressing). `relative_operand` requires a
`relative`-style representation and cannot nest; it must use explicit `indices`
(no shorthand arrays).

### Instruction-level fields for declaration opcodes

Declaration opcodes (`dcl_resource`, `dcl_constant_buffer`, `dcl_sampler`,
`dcl_unordered_access_view_*`) encode dimension, return type, access pattern,
and mode directly in their instruction tokens (Token0, Token2). Recipes can
specify these via dedicated instruction-level fields instead of extended
opcodes:

| field | valid opcodes | meaning |
|---|---|---|
| `dimension` | `dcl_resource`, `dcl_unordered_access_view_*` | `ResourceDimension` key (`texture2d`, `texture2darray`, `texture3d`, etc.) |
| `return_type` | `dcl_resource`, `dcl_unordered_access_view_*` | array of 4 `ResourceReturnType` keys (`float`, `uint`, `snorm`, etc.) |
| `structure_stride` | `dcl_resource`, `dcl_unordered_access_view_*` | byte stride for structured buffers |
| `access_pattern` | `dcl_constant_buffer` | `CbufferAccessPattern` key (`immediate_indexed`, `dynamic_indexed`) |
| `mode` | `dcl_sampler` | `SamplerMode` key (`default`, `comparison`, `mono`) |
| `uav_flags` | `dcl_unordered_access_view_*` | raw uint32 (coherency/UAV flags) |

When any instruction-level field is present, the operand count validation is
relaxed: only the register operand is required (the rest is encoded via the
fields). Fields are validated at parse time — `dimension` on a non-resource
declaration, `mode` on a non-sampler, etc. are rejected.

### Extended opcodes

SM5 resource-access opcodes (`ld`, `sample` family, `gather4` family, `resinfo`,
and `ld_raw`/`ld_structured`) canonically carry chained extended-opcode tokens
(`sample_controls` offsets, `resource_dim`, `resource_return_type`). The engine
keeps emitted chains canonical automatically; `extended_opcodes` lets recipes
match and control them explicitly.

**Match** (on `match` entries): absent = wildcard (any chain, including none);
empty list = the instruction must carry no extended tokens; otherwise the list
must match the instruction's chain exactly (count + per-entry rule). Entries:

| entry | meaning |
|---|---|
| `- any: true` | position wildcard (matches any token at this position) |
| `- raw: <uint32>` | exact 32-bit token |
| `- type: sample_controls` | type-only match |
| `- type: sample_controls` + `sample_controls: {u,v,w}` | type + offsets |
| `- type: resource_dim` + `resource_dim: {dimension, structure_stride}` | type + dim/stride |
| `- type: resource_type` + `resource_return_type: [t0,t1,t2,t3]` | type + return types |

**Emit** (on `emit` entries): entries are verbatim (chain bit 31 is assigned by
the engine from the final position). `raw: <uint32>` emits the token exactly;
`type:` entries carry one of `sample_controls` / `resource_dim` /
`resource_return_type` with the matching payload. Members of the canonical
ResourceDim + ResourceReturnType pair omitted from the chain are synthesized
from the resource declaration (or fixed metadata for `ld_raw`/`ld_structured`)
in canonical order; a resource-access emit with no resolvable declaration is a
hard error. Typed entries must be canonical-ordered and non-duplicated.
`sample_controls` offsets are 4-bit two's complement (−8..7) and only valid on
sample/gather4-family opcodes; extended opcodes are rejected on opcodes whose
canonical chain carries none (e.g. `mov`, `store_raw`).

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: apply_rule
    name: replace_frc_with_mov
    match_mode: match_all
    rewrite_mode: replace
    rule:
      match:
        - opcode: frc
          operands:
            - type: temp
              capture: dst
            - type: temp
              capture: src
      emit:
        - opcode: mov
          operands:
            - type: temp
              capture: dst
            - type: temp
              capture: src
```

</details>

## `declare_template`

Declares a reusable instruction template: a named set of temporary registers
(`temps`) plus an emit block. `apply_rule` emit entries instantiate it with
`template: <name>`, expanding the block inline at the entry's position. Nested
instantiation (`template:` inside a template's emit) is rejected at compile
(nested templates are unsupported).

| field | meaning |
|---|---|
| `name` | required, unique template name |
| `temps` | required, flat list of temp register names — unique across all templates and all `add_resource` temps; become bindings in the shared handle namespace scoped to each instantiation's expansion |
| `params` | optional, flat list of declared param names (caller handle scope) — unique per template, disjoint from `temps`, unique across all templates, and disjoint from all `add_resource` temp/handle names; the template's bodies may reference them as temp-type `handle:` |
| `emit` | required, list of emit instruction patterns (the template body); each emit may carry its own `repeat:` (template-set `times` + `params`) |

Semantics:

- **Reuse pool model** — all templates share one fixed register block at the
  reserved temp base (after the shader's original temps), width = the maximum
  temp count across all templates. Every instantiation reuses the same block
  (template temp names are unbound after each expansion, so reuse is safe);
  there is no per-instantiation cursor advance and no pool overflow error.
  `add_resource` temps start above the pool; `dcl_temps` covers
  original + pool + added temps.
- **Ordering** — every `declare_template` step must precede every
  `add_resource` step (validated).
- **Repeat** — repeats live on emits only. Template emits carry template-set
  `repeat:` (`times` + `params` set by the template, not the caller); each
  repeated emit expands `times` copies with per-iteration param binding and
  the 0-based `iteration` variable (bound per iteration, usable as
  `element_index:` values, unbound after). Entry-level `repeat` on `template:`
  entries repeats the whole body `times` times with caller params (composing
  with per-emit repeats).
- **Names** — a repeat `params` entry named `iteration` is rejected (reserved);
  a temp named `iteration` is rejected; a param named `iteration` is rejected.
  Template temp names referenced via `handle:` outside template instantiations
  are rejected at validate time.
- **Handle references inside templates** — temp-type `handle:` must name one
  of the template's own temps or one of its declared `params`; other handle
  types must name a known global handle (validated; forward `add_resource`
  references are rejected).
- **Param contract** — a template's declared `params` are caller-provided
  handle scope: each declared param must be provided by every instantiating
  emit entry (`params:` map), and each provided name must be either an
  add_resource temp name (owner-owned register) or a capture name producible
  by a previous or current match step (writes back to the original register).
  Provided registers are bound for the whole expansion (including repeat
  iterations) and unbound after; the instantiating owner reads the results
  through its own handles. The pool stays private scratch — results flow only
  through explicit params.
- **Template emit validation** — template emits are validated like rule emits
  (shared validation: operand count per layout, temp-handle `components:`
  requirement, destination mask mode, per-slot types).
- **Template captures** — template emits CAN use `capture:`. Required captures
  are registered at declare-time and enforced at the invoking `apply_rule`
  step's Validate: each required capture must be producible by a previous or
  current match step (name-level). Runtime resolution consults the global
  capture store; a required capture unavailable at expansion time is a named
  runtime error.
- `dcl_temps` is grown to cover the pool only when a template is actually
  instantiated in the run.

```yaml
steps:
  - kind: declare_template
    name: shadow_tap
    temps: [tap_x, tap_y]
    emit:
      - opcode: mov
        operands:
          - type: temp
            handle: {name: tap_x}
            components: {selection_mode: mask, value: x}
          - type: temp
            capture: uv
      - opcode: mov
        operands:
          - type: temp
            handle: {name: tap_y}
            components: {selection_mode: mask, value: x}
          - type: temp
            capture: uv2
  - kind: apply_rule
    name: insert_shadow
    rule:
      match:
        - opcode: sample_l
          operands:
            - capture: uv
            - capture: uv2
      emit:
        - template: shadow_tap
          repeat:
            times: 6
            params:
              uv: {u32: [1, 2, 3, 4, 5, 6]}
```

## `check_shader_version`

Filters unless the program shader model matches `major`/`minor` (mismatch is a
non-error no-match).

| field | meaning |
|---|---|
| `major` | required — expected major version |
| `minor` | required — expected minor version |

Fails when the program's shader model does not match. Publishes `major_version` /
`minor_version` results under the step name.

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: check_shader_version
    name: require_sm5
    major: 5
    minor: 0
```

</details>

## `check_opcode_count`

Counts occurrences of requested opcodes and publishes results.

| field | meaning |
|---|---|
| `opcodes` | required, non-empty list of SM5 opcode names |

Publishes per-opcode counts under the step name (accessible via dot notation,
e.g. `count_ops.mov`).

<details>
<summary>Example</summary>

```yaml
steps:
  - kind: check_opcode_count
    name: count_ops
    opcodes: [mov, add, mul]
```

</details>

## `check_resource_count`

Counts resource declarations and publishes results.

| field | meaning |
|---|---|

Counts textures, samplers, cbuffers, uavs, and thread groups; publishes
`textures` / `samplers` / `cbuffers` / `uavs` / `thread_groups` / `total`.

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
- Captures persist across steps (operands, instructions, index values).
- Steps publish a boolean under their `name` and their results under the same
  name for dot-notation conditions.
