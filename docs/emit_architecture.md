# Shared instruction emission and matching

Each backend keeps its internal emitter in `src/dxp/sm5/step/common/Emit.hpp/.cpp`
or `src/dxp/sm6/step/common/Emit.hpp/.cpp`, under the corresponding
`dxp::sm5::step::common` or `dxp::sm6::step::common` namespace. Consuming steps
import the names they use explicitly:

```cpp
namespace dxp::sm6::step {
using common::EmitContext;
using common::EmitInstruction;
// Step execution supplies bindings and the insertion builder.
}
```

Public recipe types retain their existing namespaces and headers. The emit
modules are internal; they do not add a public API or change the YAML surface.

SM5's `EmitContext` supplies captures, environment variables, register bindings,
registered templates, the template pool base, declaration metadata, and logging.
Optional local operand bindings take precedence over cross-step captures for
ordinary rewrite emits. Template bodies use their existing global capture scope
and temporary bindings. Repeat expansion restores shadowed variables after both
successful emission and errors. Instruction construction, operand resolution,
template/repeat expansion, blob copying, and extended-opcode generation belong
to `Emit.cpp`.

SM6's `EmitContext` supplies an LLVM insertion builder, module/DXIL state, local
values, environment values, optional global captures, and resource/function
resolvers. `apply_rule` supplies shader captures; `declare_function` supplies
parameters and earlier body results, with resource handles created inside the
helper. `EmitResult` tracks newly generated instructions separately from the
optional SSA value, so stores and void calls are successful emissions.

Neither emitter receives a `MatchResult`. Matching, capture publication,
insertion/replacement placement, and shader mutation stay in `ApplyRuleStep`.
SM6 also keeps dominance and live-use checks there. SM5 template declarations
register bodies for later expansion; SM6 function declarations execute the
emitter directly while constructing a helper.

The backends share this boundary and naming convention, while their contexts
reflect their different instruction models: SM5 register operands and token
streams, and SM6 typed SSA values and LLVM functions.

Matching follows the same organization in each backend's internal
`step/common/Match.hpp/.cpp`, under `step::common`. `ApplyRuleStep.cpp` explicitly
imports the match types and entry points it uses. Public pattern types remain
in `Rule.hpp`, with their existing namespaces and inclusion paths.

`MatchResult` contains matched instruction locations and local captures.
SM5's read-only `MatchContext` supplies existing captures and declaration
metadata; SM6's supplies environment values, existing captures, and DXIL
resource metadata, plus an error output for constant resolution. Matching
does not publish captures or mutate the shader. Sequence and window discovery
belong to `Match.cpp`; match selection, exports, capture publication, anchor
selection, and replacement checks stay in `ApplyRuleStep.cpp`. SM6's rewrite
operations are free helpers there rather than methods on `MatchResult`.

SPIR-V follows the same organization in `src/dxp/spirv/step/common`, on top of
`ShaderProgram`, an editor of the module's words that preserves instructions it
does not know. It differs in these points:

- `Match.hpp` matches one instruction and the definitions of its operands instead
  of a sequence, because compilers order the same calculation differently.
- `OutputFlow.hpp` finds the values that reach a shader output, for `feeds`, and
  rewires only the path to it.
- `Emit.cpp` has a table of the instructions a recipe can emit with their operand
  types, because DXP does not validate the module before the driver gets it. Image
  instructions have a table of their operands (`kImageInstructions`).
- `EmitResult` is as in SM6: instructions without a result (in the table `kEffects`)
  are successful emissions without a value. `EmitReadsWritable` tells
  `ApplyRuleStep.cpp` which reads access memory the shader can write. The step keeps
  those reads at the matched instruction.
- `Recipe.cpp` checks after all steps that every added output is written on every
  path through the shader, because several rules can write it. In SM6 the DXIL
  validator does that.
