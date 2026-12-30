# Resource instructions of SM5 and DXIL in SPIR-V recipes

Every SM5 and DXIL instruction that reads, writes or queries a texture, a buffer or
groupshared memory, and the [SPIR-V recipe](spirv_recipe_schema.md) that replaces it.
`F(a, b)` stands for `{opcode: F, operands: [a, b]}`, and a trailing operand like
`Bias: n` for `{image_operand: Bias, capture: n}`. `tex`, `samp` and `buf` are a
`handle` or a `capture`, see [resource operands](#resource-operands).

The names in the third column are `opcode`s of an `emit`. `spirv_images_test` and
`spirv_buffers_test` have cases for them, and fail when this table and the
instructions DXP can emit differ. For calculations, see
[arithmetic](spirv_arithmetic.md).

## Textures

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `sample` | `Sample` | `ImageSampleImplicitLod(tex, samp, uv)` | Pixel shaders only, see [implicit levels](#implicit-levels) |
| `sample_b` | `SampleBias` | `ImageSampleImplicitLod(tex, samp, uv, Bias: n)` | The same |
| `sample_l` | `SampleLevel` | `ImageSampleExplicitLod(tex, samp, uv, level)` | |
| `sample_d` | `SampleGrad` | `ImageSampleExplicitLod(tex, samp, uv, Grad: ddx, Grad: ddy)` | |
| `sample_c` | `SampleCmp` | `ImageSampleDrefImplicitLod(tex, samp, uv, ref)` | Needs a comparison sampler. Returns one component, not four. Not for a `Texture3D` |
| - | `SampleCmpBias` | `ImageSampleDrefImplicitLod(tex, samp, uv, ref, Bias: n)` | The same |
| `sample_c_lz` | `SampleCmpLevelZero`, `SampleCmpLevel` | `ImageSampleDrefExplicitLod(tex, samp, uv, ref, level)` | The same |
| - | `SampleCmpGrad` | `ImageSampleDrefExplicitLod(tex, samp, uv, ref, Grad: ddx, Grad: ddy)` | The same |
| `gather4` | `TextureGather` | `ImageGather(tex, samp, uv, component)` | The component is a constant. 2D textures and cubes only, as in D3D |
| `gather4_c` | `TextureGatherCmp` | `ImageDrefGather(tex, samp, uv, ref)` | |
| `gather4_po` | `TextureGather` | `ImageGather(tex, samp, uv, component, Offset: o)` | A dynamic offset needs `ImageGatherExtended`. For four offsets, emit four gathers, as DXC does |
| `gather4_po_c` | `TextureGatherCmp` | `ImageDrefGather(tex, samp, uv, ref, Offset: o)` | The same |
| - | `TextureGatherRaw` | `ImageGather(tex, samp, uv, component)` | For an integer texture |
| `ld` | `TextureLoad` | `ImageFetch(tex, at, level)` | Integer coordinates. The level defaults to 0 |
| `ld2dms` | `TextureLoad` | `ImageFetch(tex, at, Sample: n)` | The sample index is required |
| `ld` (buffer) | `BufferLoad` | `ImageFetch(tex, at)` | For a `TypedBuffer` |
| `ld_uav_typed` | `TextureLoad`, `BufferLoad` | `ImageRead(tex, at)` | Always returns four components. `Sample: n` for a multisampled texture |
| `store_uav_typed` | `TextureStore`, `BufferStore` | `ImageWrite(tex, at, value)` | At least as many components as the format has, or one for all of them |
| - | `TextureStoreSample` | `ImageWrite(tex, at, value, Sample: n)` | |
| offsets (`_aoffimmi`) | operands of the above | `ConstOffset: o` | Constant, except `Offset` in a gather. Not for cubes |
| `_cl` (minimum level) | operand of the above | `MinLod: n` | With an implicit level, a bias or gradients. Adds the capability `MinLod` |
| `_s` (tiled resources), `check_access_fully_mapped` | `CheckAccessFullyMapped` | - | Needs SPIR-V's sparse reads and the feature `shaderResourceResidency`. The regular instruction reads the same values |
| - | `WriteSamplerFeedback`, `WriteSamplerFeedbackBias`, `WriteSamplerFeedbackLevel`, `WriteSamplerFeedbackGrad` | - | Vulkan has no sampler feedback |

Reads return 4 components unless noted otherwise. The array layer is the last
component of a coordinate, so a cube array has 4.

## Queries

These return unsigned integers, SM5 mostly floats: convert with `ConvertUToF`.
`ImageQueryLod` returns floats.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `resinfo` | `GetDimensions` | `ImageQuerySizeLod(tex, level)` | The last component is the number of layers, for a cube array the number of cubes |
| `resinfo` (number of levels) | `GetDimensions` | `ImageQueryLevels(tex)` | |
| `resinfo` (UAV, samples), `bufinfo` (typed) | `GetDimensions` | `ImageQuerySize(tex)` | For resources without mip levels |
| `sampleinfo` (texture) | `GetDimensions` | `ImageQuerySamples(tex)` | |
| `sampleinfo` (rasterizer) | `RenderTargetGetSampleCount` | - | Not available to a pixel shader. The host can pass it in a cbuffer |
| `samplepos` | `Texture2DMSGetSamplePosition`, `RenderTargetGetSamplePosition` | - | SPIR-V has no such instruction. Use the specification's standard sample locations as constants, or a cbuffer |
| `lod` | `CalculateLOD` | `ImageQueryLod(tex, samp, uv)` | Pixel shaders only. `x` is clamped to the existing levels, `y` is not. The coordinate has no layer |
| `bufinfo` (structured) | `GetDimensions` | `ArrayLength(buf)` | The number of elements |
| `bufinfo` (raw) | `GetDimensions` | `IMul(ArrayLength(buf), 4)` | `ArrayLength` counts 32-bit words, D3D bytes |

## Buffers and shared memory

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `ld_raw` | `RawBufferLoad`, `BufferLoad` | `RawBufferLoad(buf, offset)` | The offset is in bytes. `components: xyzw` on `buf` reads 4 components, without it one |
| `ld_structured` | `RawBufferLoad`, `BufferLoad`, `RawBufferVectorLoad` | `RawBufferLoad(buf, element, offset)` | The same, with the offset inside the element |
| `store_raw` | `RawBufferStore`, `BufferStore` | `RawBufferStore(buf, offset, value)` | Writes all components of the value, or those that `components` on `buf` selects |
| `store_structured` | `RawBufferStore`, `BufferStore`, `RawBufferVectorStore` | `RawBufferStore(buf, element, offset, value)` | The same |
| `mov cb[n]` | `CBufferLoad`, `CBufferLoadLegacy` | `RawBufferLoad(buf, offset)` | For a cbuffer of the shader, with a constant offset: 16 times the register. For an added one use [`cbuffer_field`](spirv_recipe_schema.md#emit-operand-pattern) |
| `ld_raw`, `ld_structured` (`g#`) | `load` | `Load(place)` | Reads through a captured pointer: a scalar or vector of a buffer, or `groupshared` memory |
| `store_raw`, `store_structured` (`g#`) | `store` | `Store(place, value)` | The same |

- An offset is a multiple of the component's size. It can be dynamic when the buffer,
  or the element, only consists of 32-bit words, as in all added buffers. In a buffer
  with other members it must be constant.
- **Out of bounds.** D3D returns 0 for a read and drops a write. In Vulkan this depends
  on `robustBufferAccess2` and `robustImageAccess2`, which DXVK and vkd3d-proton
  enable.
- **`groupshared`** memory of the shader is only reachable through a captured pointer,
  at the place it points to: there is no recipe for other elements. New groupshared
  memory cannot be added, use a UAV instead.
- An added buffer is read and written as its `element_type`, the shader's own as the
  types the module declares. `Bitcast` converts.

## Atomics

`place` is one of:

- a texture and a coordinate (`tex, at`, for a multisampled one also `Sample: n` at
  the end),
- a raw buffer and an offset,
- a structured buffer, an element and an offset,
- a captured pointer.

All atomics return the original value, like SM5's `imm_` variants. An instruction and
its variant (e.g. `atomic_iadd` and `imm_atomic_iadd`) therefore have the same recipe.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `atomic_iadd` | `AtomicBinOp` 0 | `AtomicIAdd(place, value)` | To subtract, add the negative value |
| `atomic_and`, `atomic_or`, `atomic_xor` | `AtomicBinOp` 1, 2, 3 | `AtomicAnd(place, value)`, `AtomicOr(place, value)`, `AtomicXor(place, value)` | |
| `atomic_imin`, `atomic_imax` | `AtomicBinOp` 4, 5 | `AtomicSMin(place, value)`, `AtomicSMax(place, value)` | |
| `atomic_umin`, `atomic_umax` | `AtomicBinOp` 6, 7 | `AtomicUMin(place, value)`, `AtomicUMax(place, value)` | |
| `imm_atomic_exch` | `AtomicBinOp` 8 | `AtomicExchange(place, value)` | Works with floats too |
| `atomic_cmp_store`, `imm_atomic_cmp_exch` | `AtomicCompareExchange` | `AtomicCompareExchange(place, value, compared)` | SPIR-V's order: D3D takes the compared value first. Floats only in added buffers, compared bitwise |
| `imm_atomic_alloc`, `imm_atomic_consume` | `BufferUpdateCounter` | `AtomicIAdd(buf, 0, 1)` | Added buffers have no hidden counter, see [counters](#counters). The counter of a buffer of the game is a buffer in the module |

A texture needs the format `R32i` or `R32ui`, for `AtomicExchange` also `R32f`. Recipes
do not support atomics on other formats.

In a **pattern**, an atomic has SPIR-V's operands: the pointer, the scope, the
semantics (two of them for `AtomicCompareExchange`), then the value. The pointer to a
texel is an `ImageTexelPointer`:

```yaml
match:
  opcode: AtomicIAdd
  operands: [{ opcode: ImageTexelPointer, capture: texel, operands: [{ resource: { binding: 16 } }] }]
emit: [{ opcode: AtomicUMax, operands: [{ capture: texel }, { constant: 7 }] }]
```

### Counters

```yaml
- kind: add_resource
  name: add
  uavs: [{ handle: counter, set: 7, kind: RawBuffer, element_type: U32 }]
- kind: apply_rule
  name: count
  rewrite_mode: after
  rule:
    match: { opcode: Store, operands: [{ output: { location: 0 } }] }
    emit: [{ name: index, opcode: AtomicIAdd, operands: [{ handle: counter }, { constant: 0 }, { constant: 1 }] }]
```

`index` is what `IncrementCounter` returns. For `DecrementCounter`, add 4294967295 and
subtract 1 from the result, because D3D returns the new value there. The host
initializes the counter.

## Barriers

The operands are constants with SPIR-V's enum values, as DXC writes them: the
execution scope (2 is the workgroup), the memory scope (1 the device, 2 the workgroup)
and the memory semantics. These are 8 (`AcquireRelease`) plus the memory: 64 for
buffers, 256 for `groupshared`, 2048 for textures.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `sync_g` | `Barrier` 8 | `MemoryBarrier(2, 264)` | `GroupMemoryBarrier` |
| `sync_g_t` | `Barrier` 9 | `ControlBarrier(2, 2, 264)` | `GroupMemoryBarrierWithGroupSync` |
| `sync_ugroup` | `Barrier` 4 | `MemoryBarrier(2, 2120)` | |
| `sync_ugroup_t` | `Barrier` 5 | `ControlBarrier(2, 2, 2120)` | |
| `sync_ugroup_g`, `sync_ugroup_g_t` | `Barrier` 12, 13 | `MemoryBarrier(2, 2376)`, `ControlBarrier(2, 2, 2376)` | |
| `sync_uglobal` | `Barrier` 2 | `MemoryBarrier(1, 2120)` | `DeviceMemoryBarrier`. The only one outside of compute shaders |
| `sync_uglobal_t` | `Barrier` 3 | `ControlBarrier(2, 1, 2120)` | `DeviceMemoryBarrierWithGroupSync` |
| `sync_uglobal_g`, `sync_uglobal_g_t` | `Barrier` 10, 11 | `MemoryBarrier(1, 2376)`, `ControlBarrier(2, 1, 2376)` | `AllMemoryBarrier`, `AllMemoryBarrierWithGroupSync` |
| `sync_t` | `Barrier` 1 | `ControlBarrier(2, 2, 0)` | |
| - | `BarrierByMemoryType`, `BarrierByMemoryHandle` | `MemoryBarrier(scope, semantics)` | One of the above. There is no barrier for a single resource |
| - | `BarrierByNodeRecordHandle` | - | Vulkan has no such records |

For a module with the Vulkan memory model (DXVK 3), DXP translates these values, so the
recipe is the same.

## Resource operands

A texture, a sampler or a buffer is one of:

- the `handle` of an [added](spirv_recipe_schema.md#add_resource) one,
- the `capture` of one the shader declares: a pattern with `resource` captures it from
  an operand of an instruction that uses it. For a buffer, the capture is a pointer
  into it or a value loaded from it.

`RawBufferLoad` addresses the captured buffer from its beginning. `Load`, `Store` and
atomics access the captured place. When a loaded value is captured whole, that is all
of its components, otherwise only the captured ones. With `y` captured from `v.y`,
`Store(y, 9)` writes that component, and the first component of `y` is `x`.

**Combined image samplers.** GLSL and DXVK 2 declare a texture and its sampler as one
descriptor, and other modules combine them before each read. Such a capture is both, so
pass it twice:

```yaml
match: { opcode: ImageSampleImplicitLod, capture: old, operands: [{ capture: tex }, { capture: uv }] }
emit: [{ opcode: ImageSampleExplicitLod, operands: [{ capture: tex }, { capture: tex }, { capture: uv, components: xy }, { constant: 0 }], replace_captured: old }]
```

An added sampler works with a texture of the shader. The sampler of a combined image
sampler only works with its own texture.

`components: xy` is needed because a shader can pass more components than the texture
takes, as those of Direct3D 9 games do.

**Arrays.** A capture is the element the shader accesses. When the element differs per
pixel (`NonUniform`), DXP decorates the emitted accesses the same way. The module
already has the capability. There is no recipe for another element, and added resources
cannot be arrays.

**Read-only and write-only.** A rule cannot write a resource the module declares
`NonWritable`, or read one that is `NonReadable`.

**Functions.** A resource cannot be an argument of a `declare_function`. A `handle` in
its body works.

## Placement

Accesses whose order matters are emitted at the matched instruction, in the order of
the entries: `ImageRead`, `Load` and `RawBufferLoad` of a UAV, atomics, writes and
barriers. Reads of memory the shader cannot write are placed where their value is
needed, like calculations.

**Coherence.** Accesses a rule emits are coherent for an added UAV with
`globally_coherent` and for a coherent one of the shader. With the Vulkan memory model,
each access must declare this itself, which DXP does. For the shader's own UAV it copies
this from the shader's other accesses. When all of them are in functions that take the
UAV as a parameter, DXP does not find them and a barrier is needed.

### Implicit levels

`ImageSampleImplicitLod`, `ImageSampleDrefImplicitLod` and `ImageQueryLod` derive the
level from the coordinate's derivatives. In a branch that the neighboring pixels do not
take, the level is undefined, and nothing reports that. With `replace`, the instruction
is emitted where the replaced value was. `ImageSampleExplicitLod` works everywhere.

## Required device features

`RecipeReport::added_capabilities` reports the features that have a capability. The
others are not visible in the module:

| what a rule does | feature | capability |
|---|---|---|
| writes or atomics in a pixel shader | `fragmentStoresAndAtomics` | - |
| writes or atomics in a vertex, tessellation or geometry shader | `vertexPipelineStoresAndAtomics` | - |
| `Offset` | `shaderImageGatherExtended` | `ImageGatherExtended` |
| `MinLod` | `shaderResourceMinLod` | `MinLod` |
| calculates with 16 or 8 bit numbers in a module that only loads, stores and converts them, or has a constant of them | `shaderFloat16`, `shaderInt16`, `shaderInt8` | `Float16`, `Int16`, `Int8` |
| a UAV with the format `Unknown` | `shaderStorageImageReadWithoutFormat`, `shaderStorageImageWriteWithoutFormat` | `StorageImageReadWithoutFormat`, `StorageImageWriteWithoutFormat` |
| a UAV with samples | `shaderStorageImageMultisample` | `StorageImageMultisample` |
| `GLSL.InterpolateAtCentroid`, `GLSL.InterpolateAtSample`, `GLSL.InterpolateAtOffset` | `sampleRateShading` | `InterpolationFunction` |
| `AtomicExchange` on `R32f` | `shaderImageFloat32Atomics` | - |
| `AtomicExchange` on floats in a buffer of the shader, or in its shared memory | `shaderBufferFloat32Atomics`, `shaderSharedFloat32Atomics` | - |
| atomics on a `TypedBuffer` | the format feature `STORAGE_TEXEL_BUFFER_ATOMIC` | - |

Offsets are limited to `minTexelOffset`..`maxTexelOffset` (at least -8 to 7), those of
gathers to `minTexelGatherOffset`..`maxTexelGatherOffset`. DXP does not know the
device's limits. A texture that is compared needs a format with the feature
`SAMPLED_IMAGE_DEPTH_COMPARISON`, usually a depth format.
