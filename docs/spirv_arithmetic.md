# Arithmetic of SM5 and DXIL in SPIR-V recipes

Every SM5 and DXIL instruction that calculates a value from values, and the
[SPIR-V recipe](spirv_recipe_schema.md) with the same result. The names in the third
column are `opcode`s for both `emit` and `match`, except `CompositeConstruct`:
[values are traced](spirv_recipe_schema.md#value-matching) through it. `F(a, b)` stands
for `{opcode: F, operands: [{capture: a}, {capture: b}]}`, and a number for a
`constant`.

`spirv_arithmetic_test` has a case for each instruction, and fails when this table
and the instructions DXP can emit differ.

## Common differences

- **Types.** SM5 registers and DXIL integers are signless, SPIR-V integers are signed
  or unsigned. `Bitcast` with `result_component_type: U32` or `I32` only changes the
  type. `UDiv`, `UMod`, `UDot`, `IAddCarry`, `ISubBorrow` and `UMulExtended` need
  unsigned operands.
- **Bools.** A comparison returns a bool, not SM5's mask of 0 or ~0. `Select(c, -1, 0)`
  makes the mask, `INotEqual(mask, 0)` the bool. `and` of a mask and a number is
  `Select(c, number, 0)`.
- **Undefined results.** Where D3D defines the result for every input, SPIR-V often
  does not, see the last column. The driver can then return anything, so guard the
  operand before the instruction, not the result after it. Constant operands in range
  need no guard.
- **Source and result modifiers** are instructions: `FNegate`, `GLSL.FAbs`, `saturate`.
- **Two results.** `IAddCarry`, `ISubBorrow`, `UMulExtended`, `SMulExtended`,
  `GLSL.ModfStruct` and `GLSL.FrexpStruct` return a structure. An emitted one is a
  value of two components, `x` for the first result and `y` for the second. Its
  operands are therefore scalars: emit one instruction per component of a vector. To
  match only one result, use [`extract`](spirv_recipe_schema.md#two-result-instructions).
- **Bit widths.** Types other than 32-bit ones and bool must already exist in the
  module. When a module only loads, stores and converts 8-bit or 16-bit numbers, the
  first rule that calculates with them adds the capability `Float16`, `Int16` or
  `Int8`. Bit field, bit reversal and bit count instructions, `GLSL.Find*`,
  derivatives and `GLSL.Pack*` only work with 32 bits. Transcendental functions like
  `GLSL.Sin` and `GLSL.Pow` do not work with 64 bits.

## Floats

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `mov`, `dmov` | - | - | Not needed: `{capture: a}` is the value |
| `add`, `dadd` | `fadd` | `FAdd(a, b)` | |
| - | `fsub` | `FSub(a, b)` | |
| `mul`, `dmul` | `fmul` | `FMul(a, b)` | |
| `div`, `ddiv` | `fdiv` | `FDiv(a, b)` | |
| `rcp`, `drcp` | - | `FDiv(1, a)` | |
| - | `frem` | `FRem(a, b)` | Undefined for b = 0. HLSL's `fmod` |
| `mad` | `FMad` | `mad(a, b, c)` | |
| `dfma` | `Fma` | `GLSL.Fma(a, b, c)` | The result may be rounded twice |
| `dp2`, `dp3`, `dp4` | `Dot2`, `Dot3`, `Dot4`, `FDot` | `Dot(a, b)` | The operands' size selects the width: use `components` |
| `min`, `dmin` | `FMin` | `GLSL.NMin(a, b)` | `GLSL.FMin` may return NaN when one operand is NaN |
| `max`, `dmax` | `FMax` | `GLSL.NMax(a, b)` | The same for `GLSL.FMax` |
| `_sat` | `Saturate` | `saturate(a)` | NaN becomes 0, which `GLSL.FClamp` does not guarantee |
| `_abs` | `FAbs` | `GLSL.FAbs(a)` | |
| `-` | `fsub -0, a` | `FNegate(a)` | |
| `frc` | `Frc` | `GLSL.Fract(a)` | |
| `round_ne` | `Round_ne` | `GLSL.RoundEven(a)` | `GLSL.Round` leaves the rounding of 0.5 to the driver |
| `round_ni` | `Round_ni` | `GLSL.Floor(a)` | |
| `round_pi` | `Round_pi` | `GLSL.Ceil(a)` | |
| `round_z` | `Round_z` | `GLSL.Trunc(a)` | |
| `exp` | `Exp` | `GLSL.Exp2(a)` | `GLSL.Exp` has base e |
| `log` | `Log` | `GLSL.Log2(a)` | Undefined below 0, D3D returns NaN. `GLSL.Log` has base e |
| `sqrt` | `Sqrt` | `GLSL.Sqrt(a)` | Undefined below 0, D3D returns NaN |
| `rsq` | `Rsqrt` | `GLSL.InverseSqrt(a)` | Undefined for 0 and below, D3D returns infinity for 0 and NaN below |
| `sincos` | `Sin`, `Cos` | `GLSL.Sin(a)`, `GLSL.Cos(a)` | |
| - | `Tan`, `Asin`, `Acos`, `Atan` | `GLSL.Tan(a)`, `GLSL.Asin(a)`, `GLSL.Acos(a)`, `GLSL.Atan(a)` | |
| - | `Hsin`, `Hcos`, `Htan` | `GLSL.Sinh(a)`, `GLSL.Cosh(a)`, `GLSL.Tanh(a)` | |
| - | `IsNaN` | `IsNan(a)` | |
| - | `IsInf` | `IsInf(a)` | |
| - | `IsFinite` | `LogicalNot(LogicalOr(IsNan(a), IsInf(a)))` | |
| - | `IsNormal` | `ULessThan(ISub(BitwiseAnd(Bitcast(a), 2147483647), 8388608), 2130706432)` | `Bitcast` to `U32` |
| `deriv_rtx_coarse`, `deriv_rty_coarse` | `DerivCoarseX`, `DerivCoarseY` | `DPdxCoarse(a)`, `DPdyCoarse(a)` | Pixel shaders only, like all derivatives. Adds the capability `DerivativeControl` |
| `deriv_rtx_fine`, `deriv_rty_fine` | `DerivFineX`, `DerivFineY` | `DPdxFine(a)`, `DPdyFine(a)` | The same |
| `deriv_rtx`, `deriv_rty` | - | `DPdx(a)`, `DPdy(a)` | The driver chooses coarse or fine. HLSL's `ddx` is coarse in SM5 and DXIL |
| `eval_centroid` | `EvalCentroid` | `GLSL.InterpolateAtCentroid(input)` | Pixel shaders only. All three take an [input](spirv_recipe_schema.md#input-interpolation), not a value |
| `eval_sample_index` | `EvalSampleIndex` | `GLSL.InterpolateAtSample(input, sample)` | |
| `eval_snapped` | `EvalSnapped` | `GLSL.InterpolateAtOffset(input, offset)` | The offset is in pixels as floats, D3D's in 1/16 of a pixel as integers |
| - | `Dot2AddHalf` | `FAdd(FConvert(Dot(a, b)), c)` | The module must already have the 16-bit float type |

## Integers

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `iadd` | `add` | `IAdd(a, b)` | |
| - | `sub` | `ISub(a, b)` | |
| `ineg` | `sub 0, a` | `SNegate(a)` | |
| `imul`, `umul` (low) | `mul` | `IMul(a, b)` | |
| `umul` (high) | `UMul` | `UMulExtended(a, b)` | `x` is the low half, `y` the high one. SM5 names the high one first |
| `imul` (high) | `IMul` | `SMulExtended(a, b)` | The same |
| `imad`, `umad` | `IMad`, `UMad` | `IAdd(IMul(a, b), c)` | `mad` is for floats |
| `uaddc` | `UAddc` | `IAddCarry(a, b)` | `x` is the sum, `y` the carry |
| `usubb` | `USubb` | `ISubBorrow(a, b)` | `x` is the difference, `y` the borrow |
| `udiv` | `UDiv` | `udiv(a, b)`, `umod(a, b)` | ~0 for b = 0, where `UDiv` and `UMod` are undefined |
| - | `udiv`, `urem` | `UDiv(a, b)`, `UMod(a, b)` | Undefined for b = 0 in DXIL too |
| - | `sdiv`, `srem` | `SDiv(a, b)`, `SRem(a, b)` | Undefined for b = 0, and for the lowest integer divided by -1 |
| `imin`, `imax` | `IMin`, `IMax` | `GLSL.SMin(a, b)`, `GLSL.SMax(a, b)` | |
| `umin`, `umax` | `UMin`, `UMax` | `GLSL.UMin(a, b)`, `GLSL.UMax(a, b)` | |
| `ishl` | `shl` | `ShiftLeftLogical(a, BitwiseAnd(n, 31))` | Undefined for n above 31, D3D uses the low 5 bits. A constant up to 31 needs no `BitwiseAnd` |
| `ushr` | `lshr` | `ShiftRightLogical(a, BitwiseAnd(n, 31))` | The same |
| `ishr` | `ashr` | `ShiftRightArithmetic(a, BitwiseAnd(n, 31))` | The same |
| `and`, `or`, `xor`, `not` | `and`, `or`, `xor` | `BitwiseAnd(a, b)`, `BitwiseOr(a, b)`, `BitwiseXor(a, b)`, `Not(a)` | For bools see below |
| `ubfe` | `Ubfe` | `BitFieldUExtract(a, offset, width)` | SPIR-V takes the value first, D3D last, after width and offset. One offset and width for all components. Undefined when the field extends past bit 31, see below |
| `ibfe` | `Ibfe` | `BitFieldSExtract(a, offset, width)` | The same |
| `bfi` | `Bfi` | `BitFieldInsert(base, a, offset, width)` | The same: D3D's order is width, offset, a, base |
| `bfrev` | `Bfrev` | `BitReverse(a)` | |
| `countbits` | `Countbits` | `BitCount(a)` | |
| `firstbit_lo` | `FirstbitLo` | `GLSL.FindILsb(a)` | ~0 when no bit is set, as in D3D |
| `firstbit_hi` | `FirstbitHi` | `GLSL.FindUMsb(a)` | Counts from bit 0 like HLSL's `firstbithigh`, D3D's instruction from bit 31, see below |
| `firstbit_shi` | `FirstbitSHi` | `GLSL.FindSMsb(a)` | The same |
| - | `Dot4AddU8Packed` | `IAdd(UDot(a, b), c)` | Adds the capabilities `DotProduct` and `DotProductInput4x8BitPacked`, and before SPIR-V 1.6 the extension `SPV_KHR_integer_dot_product` |
| - | `Dot4AddI8Packed` | `IAdd(SDot(a, b), c)` | The same |
| `msad` | `Msad` | - | SPIR-V has no such instruction. Extract the bytes with `BitFieldUExtract`, and sum up `Select(ref, abs(ref - src), 0)` in a `declare_function` |

When a recipe cannot know that the inputs are in range, these give D3D's result for
those that SPIR-V leaves undefined:

- `ubfe`, `ibfe`, `bfi`: the offset is `o = BitwiseAnd(offset, 31)` and the width
  `GLSL.UMin(BitwiseAnd(width, 31), ISub(32, o))`. A width of 0 gives 0, or the base,
  in both.
- `firstbit_hi`: with `n = GLSL.FindUMsb(a)` it is
  `Select(IEqual(n, -1), n, ISub(31, n))`.

## Comparisons, bools and selection

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `eq`, `deq` | `fcmp oeq` | `FOrdEqual(a, b)` | False for NaN |
| `ne`, `dne` | `fcmp une` | `FUnordNotEqual(a, b)` | True for NaN, unlike `FOrdNotEqual` |
| `lt`, `dlt` | `fcmp olt` | `FOrdLessThan(a, b)` | |
| `ge`, `dge` | `fcmp oge` | `FOrdGreaterThanEqual(a, b)` | |
| - | `fcmp ogt`, `ole`, `one` | `FOrdGreaterThan(a, b)`, `FOrdLessThanEqual(a, b)`, `FOrdNotEqual(a, b)` | |
| - | `fcmp ueq`, `ult`, `ugt`, `ule`, `uge` | `FUnordEqual(a, b)`, `FUnordLessThan(a, b)`, `FUnordGreaterThan(a, b)`, `FUnordLessThanEqual(a, b)`, `FUnordGreaterThanEqual(a, b)` | |
| - | `fcmp uno`, `ord` | `LogicalOr(IsNan(a), IsNan(b))` | `ord`: with `LogicalNot` |
| `ieq`, `ine` | `icmp eq`, `ne` | `IEqual(a, b)`, `INotEqual(a, b)` | |
| `ilt`, `ige` | `icmp slt`, `sge` | `SLessThan(a, b)`, `SGreaterThanEqual(a, b)` | |
| `ult`, `uge` | `icmp ult`, `uge` | `ULessThan(a, b)`, `UGreaterThanEqual(a, b)` | |
| - | `icmp sgt`, `sle`, `ugt`, `ule` | `SGreaterThan(a, b)`, `SLessThanEqual(a, b)`, `UGreaterThan(a, b)`, `ULessThanEqual(a, b)` | |
| `movc`, `dmovc` | `select` | `Select(c, a, b)` | The condition is a bool |
| `swapc` | - | `Select(c, b, a)`, `Select(c, a, b)` | |
| `and`, `or`, `xor`, `not` of masks | `and`, `or`, `xor` of `i1` | `LogicalAnd(a, b)`, `LogicalOr(a, b)`, `LogicalNotEqual(a, b)`, `LogicalNot(a)`, `LogicalEqual(a, b)` | |
| `or` of all components | `or` of all, `VectorReduceOr` | `Any(a)` | For bools. HLSL's `any` |
| `and` of all components | `and` of all, `VectorReduceAnd` | `All(a)` | For bools. HLSL's `all` |

## Conversions

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `ftoi` | - | `ftoi(a)` | Clamps to the integer range, NaN becomes 0. `ConvertFToS` is undefined for both |
| `ftou` | - | `ftou(a)` | The same, `ConvertFToU` is undefined for both |
| `dtoi`, `dtou` | `fptosi`, `fptoui`, `LegacyDoubleToSInt32`, `LegacyDoubleToUInt32` | `ConvertFToS(a)`, `ConvertFToU(a)` | Undefined out of range. For `dtoi` and `dtou`, clamp with `GLSL.NClamp` first, with the limits as doubles |
| `itof`, `itod` | `sitofp` | `ConvertSToF(a)` | |
| `utof`, `utod` | `uitofp` | `ConvertUToF(a)` | For a bool: `Select(c, 1, 0)` |
| `dtof`, `ftod` | `fptrunc`, `fpext`, `LegacyDoubleToFloat` | `FConvert(a)` | |
| - | `trunc`, `zext` | `UConvert(a)` | To an unsigned type. For a bool: `Select(c, 1, 0)` |
| - | `sext` | `SConvert(a)` | For a bool: `Select(c, -1, 0)` |
| - | `bitcast`, `BitcastF32toI32` and the like | `Bitcast(a)` | Types of the same size |
| `f32tof16` | `LegacyF32ToF16` | `GLSL.PackHalf2x16(CompositeConstruct(a, 0))` | One component at a time. D3D rounds toward 0, here the driver chooses the rounding |
| `f16tof32` | `LegacyF16ToF32` | `GLSL.UnpackHalf2x16(a)` | One component at a time: `components: x` is the low 16 bits, `y` the high ones. Denormals can become 0 |
| - | - | `QuantizeToF16(a)` | Both of these conversions at once. Denormals become 0 |
| - | `MakeDouble` | `GLSL.PackDouble2x32(CompositeConstruct(low, high))` | |
| - | `SplitDouble` | `GLSL.UnpackDouble2x32(a)` | `x` is the low half |
| - | `Unpack4x8` | `BitFieldUExtract(a, 8, 8)`, `BitFieldSExtract(a, 8, 8)` | One for each byte |
| - | `Pack4x8` | `BitFieldInsert(a, b, 8, 8)` | One for each byte after the first. To clamp, `GLSL.SClamp` or `GLSL.UClamp` first |

## Vectors

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| swizzles, masks | `shufflevector` | `CompositeConstruct(a, b)` | Or `components` of any value |
| `x#[i]` | `extractelement` | `VectorExtractDynamic(v, i)` | Up to 4 components. Undefined for an out-of-range index |
| `x#[i]` | `insertelement` | `VectorInsertDynamic(v, a, i)` | The same |

## Waves and quads

These calculate across the active invocations of the wave, SPIR-V's subgroup. SM5 has
none.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| - | `WaveGetLaneIndex`, `WaveGetLaneCount` | `{handle: lane}` | Inputs, not instructions: add the `built_in` `SubgroupLocalInvocationId` or `SubgroupSize` with [`add_resource`](spirv_recipe_schema.md#input-and-output-signatures). `GroupNonUniform` |
| - | `WaveIsFirstLane` | `GroupNonUniformElect()` | `GroupNonUniform`. No operands |
| - | `WaveAnyTrue`, `WaveAllTrue` | `GroupNonUniformAny(c)`, `GroupNonUniformAll(c)` | `GroupNonUniformVote`. Takes one bool |
| - | `WaveActiveAllEqual` | `GroupNonUniformAllEqual(a)` | `GroupNonUniformVote`. Returns one bool for a whole vector, D3D one per component |
| - | `WaveActiveBallot` | `GroupNonUniformBallot(c)` | `GroupNonUniformBallot`. Returns 4 unsigned integers |
| - | `WaveAllBitCount` | `GroupNonUniformBallotBitCount(GroupNonUniformBallot(c))` | The same, with `group_operation: reduce` |
| - | `WavePrefixBitCount` | `GroupNonUniformBallotBitCount(GroupNonUniformBallot(c))` | The same, with `exclusive_scan` |
| - | `WaveReadLaneFirst` | `GroupNonUniformBroadcastFirst(a)` | `GroupNonUniformBallot` |
| - | `WaveReadLaneAt` | `GroupNonUniformBroadcast(a, lane)`, `GroupNonUniformShuffle(a, lane)` | `GroupNonUniformBallot`, `GroupNonUniformShuffle`. The lane of a broadcast must be a constant, or from SPIR-V 1.5 on uniform in the wave. A shuffle takes any lane, as in D3D |
| - | `WaveActiveOp` sum | `GroupNonUniformFAdd(a)`, `GroupNonUniformIAdd(a)` | `GroupNonUniformArithmetic` for this and all rows down to `WavePrefixOp`, with `group_operation: reduce` |
| - | `WaveActiveOp` product | `GroupNonUniformFMul(a)`, `GroupNonUniformIMul(a)` | |
| - | `WaveActiveOp` min | `GroupNonUniformFMin(a)`, `GroupNonUniformSMin(a)`, `GroupNonUniformUMin(a)` | `GroupNonUniformUMin` needs an unsigned operand |
| - | `WaveActiveOp` max | `GroupNonUniformFMax(a)`, `GroupNonUniformSMax(a)`, `GroupNonUniformUMax(a)` | The same for `GroupNonUniformUMax` |
| - | `WaveActiveBit` | `GroupNonUniformBitwiseAnd(a)`, `GroupNonUniformBitwiseOr(a)`, `GroupNonUniformBitwiseXor(a)` | |
| - | `WavePrefixOp` | `GroupNonUniformFAdd(a)`, `GroupNonUniformIAdd(a)`, `GroupNonUniformFMul(a)`, `GroupNonUniformIMul(a)` | With `exclusive_scan`: D3D's prefixes exclude the lane itself. `inclusive_scan` includes it |
| - | `QuadReadLaneAt` | `GroupNonUniformQuadBroadcast(a, 2)` | `GroupNonUniformQuad`. The index is 0 to 3, a constant or from SPIR-V 1.5 on uniform in the quad |
| - | `QuadReadLaneAt` with an index that differs | `Select(IEqual(i, 3), GroupNonUniformQuadBroadcast(a, 3), rest)` | `rest` is the same for 2, then for 1, and finally `GroupNonUniformQuadBroadcast(a, 0)`. Vulkan does not define which lanes of the wave form a quad, so do not derive one from the lane index |
| - | `QuadOp` | `GroupNonUniformQuadSwap(a, 0)` | `GroupNonUniformQuad`. The direction is a constant: 0 is `QuadReadAcrossX`, 1 `QuadReadAcrossY`, 2 `QuadReadAcrossDiagonal` |
| - | `QuadVote` | `LogicalOr(q, GroupNonUniformQuadSwap(q, 1))` | `QuadAny`, with `q = LogicalOr(c, GroupNonUniformQuadSwap(c, 0))`. `QuadAll`: with `LogicalAnd` |
| - | `WaveMultiPrefixBitCount` | `GroupNonUniformBallotBitCount(BitwiseAnd(GroupNonUniformBallot(c), mask))` | With `exclusive_scan` |

- **Capability.** The last column names the capability the instruction adds to the
  module. The scope is always the subgroup and is not an operand in `emit` or `match`.
- **Version.** These instructions need SPIR-V 1.3 (Vulkan 1.1). In an older module
  they are an error.
- **Device.** Vulkan only guarantees `GroupNonUniformElect`, in compute shaders. Before
  using the module, the host must check `VkPhysicalDeviceSubgroupProperties` (or
  `subgroupSupportedOperations` and its siblings in
  `VkPhysicalDeviceVulkan11Properties`):
  - `supportedOperations` has a bit for each capability (`VK_SUBGROUP_FEATURE_BASIC_BIT`
    for `GroupNonUniform`, then `VOTE`, `BALLOT`, `ARITHMETIC`, `SHUFFLE`, `QUAD`).
  - `supportedStages` must include the shader's stage. Quad operations outside of pixel
    and compute shaders need `quadOperationsInAllStages`.
  - A lane index that is not a constant needs the feature `subgroupBroadcastDynamicId`,
    except for a shuffle.
  - 8, 16 and 64-bit integers and 16-bit floats need `shaderSubgroupExtendedTypes`.
- **Placement.** The result depends on which invocations reach the instruction, and
  therefore on the block it is in.
- **Helper invocations** can be excluded from all but quad operations, as in D3D.
- **Inactive lanes.** Reading from one is undefined, as in D3D.
- **Matching.** A pattern with `group_operation` only matches that operation, one
  without it matches any.

## HLSL intrinsics that D3D compilers expand

SPIR-V has a single instruction for these, so shaders contain them and recipes can
emit them.

| HLSL | | SPIR-V recipe | Differences |
|---|---|---|---|
| `pow` | | `GLSL.Pow(a, b)` | D3D's is `exp2(b * log2(a))`. Undefined for a < 0, and for a = 0 with b <= 0 |
| `exp`, `log` | | `GLSL.Exp(a)`, `GLSL.Log(a)` | |
| `lerp` | | `GLSL.FMix(a, b, t)` | |
| `clamp` | | `GLSL.NClamp(a, low, high)`, `GLSL.FClamp(a, low, high)`, `GLSL.SClamp(a, low, high)`, `GLSL.UClamp(a, low, high)` | Undefined for low > high |
| `step`, `smoothstep` | | `GLSL.Step(edge, a)`, `GLSL.SmoothStep(low, high, a)` | |
| `sign`, `abs` | | `GLSL.FSign(a)`, `GLSL.SSign(a)`, `GLSL.SAbs(a)` | HLSL's `sign` returns an integer |
| `min`, `max`, `round` | | `GLSL.FMin(a, b)`, `GLSL.FMax(a, b)`, `GLSL.Round(a)` | They do not have D3D's semantics, see [floats](#floats) |
| `atan2` | | `GLSL.Atan2(y, x)` | Undefined when both are 0 |
| `radians`, `degrees` | | `GLSL.Radians(a)`, `GLSL.Degrees(a)` | |
| `length`, `distance`, `normalize` | | `GLSL.Length(a)`, `GLSL.Distance(a, b)`, `GLSL.Normalize(a)` | |
| `cross` | | `GLSL.Cross(a, b)` | 3 components |
| `reflect`, `refract`, `faceforward` | | `GLSL.Reflect(i, n)`, `GLSL.Refract(i, n, eta)`, `GLSL.FaceForward(n, i, ng)` | `eta` has one component |
| `ldexp` | | `GLSL.Ldexp(a, exponent)` | The exponent is an integer |
| `frexp` | | `GLSL.FrexpStruct(a)` | `x` is the significand, `y` the exponent as a float |
| `modf` | | `GLSL.ModfStruct(a)` | `x` is the fraction, `y` the whole number |
| `fwidth` | | `Fwidth(a)`, `FwidthFine(a)`, `FwidthCoarse(a)` | |
| - | | `FMod(a, b)`, `SMod(a, b)` | The result has the sign of b. Undefined for b = 0 |
| - | | `GLSL.Asinh(a)`, `GLSL.Acosh(a)`, `GLSL.Atanh(a)` | |
| - | | `GLSL.PackSnorm4x8(a)`, `GLSL.PackUnorm4x8(a)`, `GLSL.PackSnorm2x16(a)`, `GLSL.PackUnorm2x16(a)` | They clamp their input |
| - | | `GLSL.UnpackSnorm4x8(a)`, `GLSL.UnpackUnorm4x8(a)`, `GLSL.UnpackSnorm2x16(a)`, `GLSL.UnpackUnorm2x16(a)` | |

## Not carried over

| SM5 | DXIL | SPIR-V recipe | Why |
|---|---|---|---|
| - | `WaveMatch`, `WaveMultiPrefixOp` | - | They need an extension, `SPV_NV_shader_subgroup_partitioned` or `SPV_EXT_shader_subgroup_partitioned`. Which one depends on how the game created its device, and a recipe cannot know that |
| - | matrices, linear algebra | - | Values in a recipe are scalars and vectors. Process the columns of a matrix one by one |
| - | `alloca`, `load`, `store`, `getelementptr`, `phi`, `extractvalue` | - | A named emit replaces the variable, and patterns are traced through these |
