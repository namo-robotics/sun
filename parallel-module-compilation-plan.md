# Parallel compilation of Sun modules

## Goal and approach

Reduce clean compilation time while preserving language semantics, borrow
checking, diagnostics, ABI, deterministic output, and cross-module optimization.

Start with **serial declaration and type collection, followed by synchronous
module workers**. Each logical module ultimately produces its own LLVM module
and object file. Module interfaces and caching are later optimizations; resumable
analysis and a general dependency scheduler are not required for this version.

The [December 2026 benchmark](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.md)
identified semantic analysis and native-unit preparation as major costs.
[Raw measurements](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.json)
and the [earlier performance plan](compilation-performance-plan.md) provide the
baseline. Those measurements used Sun `3fa953397ad8` and LLVM 20.1.8; remeasure
the current compiler before claiming improvements. Existing native backend
parallelization is already implemented and should be reused.

## Current state

The compiler already has declaration collection, constant dependency resolution,
registry-owned module names, retained file/module scopes, separate callable body
storage, and synchronized scope-child retention. The central
`ProgramInterface::finishDeclarationPreparation()` boundary validates tracked
prerequisites and freezes prepared scopes and registration metadata.

Declaration names now have session-owned storage separate from expression facts.
Clearing body-checking facts preserves source and generated declaration names;
resolved reference and call names remain body-checking facts. Expression facts
now belong to each worker's `AnalysisContext`. Constant evaluation uses the
requesting state's facts while completed global initialization results stay in a
session-owned cache keyed by declaration local ID. Tests cover reuse after
body-fact cleanup and serial two-module construction and publication from
separate builders sharing one session. Each `AnalysisContext` owns its expression
facts and scope position; the later builder owns body construction and imports
parameter storage types from prepared contracts. Completing a prepared callable copies its contract into the
output without redefining the session signature. Named function, function
template, and intrinsic records are now constructed privately and copied into
session storage by declaration analysis before readiness is exposed. Failed
function preparation leaves the registered function record unchanged and does
not expose a ready signature. Named function preparation stages receiver and
value parameter records privately and delays lifetime parameter publication
until the complete contract is built. Failed construction preserves those
registered binders for a corrected retry. Declaration analysis now also prepares
lambda, nominal, variable, binding, and generated-storage contracts. Synchronized
session publication and module-local result ownership remain unfinished.

`ProgramInterface` now owns session registries, prepared names and environments,
completed constants, and the remaining serial preparation services. Each
analyzer owns an `AnalysisContext` that combines private expression facts, active
scope/file/class position, diagnostics, collection depth, analysis phase, and
prerequisite-body tracking with lookup and scope-navigation operations. There is
no separate context wrapper. `programInterface()` exposes shared data through a
const reference. Initial `AnalysisContext::prepareProgramInterface()` access is
private to the analyzer and state and rejects requests after the shared
preparation boundary.
Late construction uses individual state operations for generated identities,
definition scopes, callable inputs, class progress, and constant publication.
Constant evaluation reads the interface and publishes through the state’s
constant cache operation. The driver retains the interface separately from private state.

The driver calls `SemanticAnalyzer::prepareProgramInterface()` to construct
initial contracts and check and evaluate source global initializers. It receives
a `shared_ptr<const ProgramInterface>` and explicitly passes that interface to
`analyzeModule(interface, moduleId)` for each logical source module, then calls
`finishProgram(interface)` to obtain checked results, followed by a separate
`SemanticUnitBuilder::build` call. Preparation records a
source-ordered module list with the global module first. The global module uses
the absent declaration local ID and checks only global declarations. Reopened
fragments share a task; nested modules have separate tasks. Each task drains its
owned specialization work. Completion rejects missing source tasks and drains
late generated work and verifies the prepared initialization plan before returning
checked results. Tasks currently run
sequentially with one analyzer, followed by one construction pass. The serial analyzer retains its source,
artifact identity, checked prerequisite bodies, and queued work between calls;
the next stage rejects foreign, unprepared, or consumed handoffs. An abandoned
prepared analyzer discards queued work. Existing whole-program callers use a
delegating adapter. This is the explicit driver boundary; mutable nominal views
and late construction still need isolation for a transitively immutable handle
and independent module workers.

`SemanticUnitBuilder::buildModule(moduleResult)` constructs a source module's unit
from independently retained module decisions. Reopened fragments share output;
nested modules and the global module remain separate. Function bodies, including
late specializations, follow their declaration's module owner. Cross-module
callables and globals are retained as imported contracts in private output copies,
and each unit retains its ordered subset of the prepared initialization plan.
Tests cover mutual calls, generated ownership, nominal dependencies, and borrow
checking after releasing frontend storage. Completed program results now expose
`extractModuleResult(moduleId)`, which copies module-owned expression facts,
checking decisions, generated storage, and ordered initializers into a read-only
`ModuleAnalysisResult`. `SemanticUnitBuilder::buildModule(moduleResult)` consumes
that result after the aggregate result and analyzer have been released. Source
syntax remains explicitly borrowed from the driver's retained tree; generated
syntax and frontend types remain retained through the shared interface. The
extraction requires completed program analysis so late specializations are not
lost. Shared contract isolation and construction before the final join remain
unfinished. The driver continues to use whole-program construction.

Semantic analysis is still serial. Construction state and nominal frontend views
remain mutable.
Freezing registration metadata does not make contracts immutable or registries
thread-safe. Private construction, synchronized publication, module workers,
and direct module emission are the remaining work.

## Required separation of analysis and construction

The current serial driver runs two distinct operations:

```cpp
auto checked = analyzer.finishProgram(interface);
auto unit = SemanticUnitBuilder::build(*checked);
```

The later module scheduler must preserve this separation per logical module:

```cpp
auto analysis = analyzer.analyzeModule(interface, moduleId);
auto unit = builder.buildModule(analysis);
```

The module-local API above is the concurrency target. The current analyzer already
returns checked results and neither owns nor calls `SemanticUnitBuilder`. The driver
owns both operations and their lifetimes. Construction consumes read-only results;
it does not receive a mutable `AnalysisContext` or call analysis services.

Analysis resolves and publishes declaration records, including function and
parameter types, lifetime requirements, nominal layouts, and generated identities.
It retains body decisions such as selected declarations and overloads, captures,
conversions, storage categories, loop targets, and initialization decisions.
The checked-module result must own or explicitly retain the syntax, types,
constants, and source information needed to interpret those decisions. Construction
must not depend on the analyzer's active scope, transient locals, or mutable syntax
that is discarded after checking. Use explicit data, not queued builder callbacks.

The builder turns those results into body operations and independent output copies
of prepared declarations and dependencies. Missing checked information is an error,
not permission to resolve an annotation or prepare a declaration. Template export
environments and output source mappings belong to output copies; constructing them
must not rewrite shared contracts.

Constant evaluation already reads ASTs, declaration records, and expression facts.
It may request prerequisite body analysis without requiring a semantic tree. Keep
those checked results for the later construction operation and do not analyze the
body twice. Borrow checking follows construction and retains its separate role.

Apply the split per module. A module can construct its output after its analysis
finishes while another module is still being analyzed. Final definition ownership,
generated work, global initialization, and publication still require the join
specified below. Do not add a whole-program analysis/construction barrier merely
to separate the APIs.

**Migration status:** the serial driver now runs analysis and construction as
separate operations. `finishProgram` returns `ProgramAnalysisResult`, and the driver
invokes `SemanticUnitBuilder::build` afterward. The analyzer and its handlers
retain typed checking decisions without owning or calling a builder. Declaration
analysis prepares named functions, intrinsics, lambdas, nominal types, variables,
bindings, and generated storage. Construction uses private registry copies and
reads retained facts; constant evaluation continues to use checked ASTs.
Interrupted analysis retains checked results for a separate editor snapshot pass.
The current result covers the serial program; splitting it into independently
publishable module results remains part of the concurrency migration below.

## Compilation flow

```mermaid
flowchart LR
    Collect[Collect declarations and types] --> Resolve[Resolve required constants and contracts]
    Resolve --> Ready[Finish shared preparation]
    Ready --> Workers[Analyze modules in parallel]
    Workers --> Checked[Checked module results]
    Checked --> Build[Driver invokes semantic unit construction]
    Build --> Borrow[Borrow-check module units]
    Borrow --> Join[Join all required work and validate]
    Join --> IR[Emit one LLVM module per Sun module]
    IR --> Native[ThinLTO planning and parallel object emission]
    Native --> Link[Link once]
```

1. Register source and imported declarations, resolve names and types, and merge
   partial declarations. Complete required signatures, layouts, and top-level
   specialization contracts. Ordinary function bodies remain unchecked.
2. Resolve pending contracts and inferred types, then attempt constant evaluation
   of every source global initializer. Check prerequisite bodies as needed and
   retain their results for later reuse. Publish computed values or runtime
   initialization results, validate startup order, and retain the ordered plan
   before module tasks start. Report genuine dependency cycles and preserve
   constant-evaluation rules and limits.
3. Finish shared preparation before dispatching ordinary module workers. All
   required initial contracts and lookup scopes must be ready and read-only.
4. Run module analysis synchronously with a private `AnalysisContext` and builder
   per module task, reading the shared `ProgramInterface`. Ordinary cross-module
   calls read the callee's signature without waiting for its body, so mutually
   calling modules can run concurrently.
5. Join source and generated work, verify initialization and semantic coverage,
   then close module definition sets. Completion consumes the prepared plan;
   it never reevaluates or reorders globals. A global absent from the plan is an
   error. Only then start module emission.

Upfront collection covers the declarations required by the program, not every
possible generic instantiation. Workers still construct body-local declarations
and newly requested specializations through the shared registry services.

## Ownership and publication

| Owner | Data and responsibility |
| --- | --- |
| Driver | Session lifetime, one bounded worker pool, phase boundaries, joining, and linking |
| ProgramInterface | Shared declaration/type registries, prepared names and scopes, completed constants, specialization requests, and published results |
| Module task | Private AnalysisContext, active scope stack, expression facts, temporary syntax, builders, and borrow-checker state |
| Native task | Private LLVM context, module, target state, and code-generation caches |

Each analysis worker receives a read-only view of the shared `ProgramInterface`
and owns its `AnalysisContext`. The driver passes its completed checked results
to a separately owned `SemanticUnitBuilder`. Do not share private state or put
a global mutex around it. Task state belongs to the logical task, not the
operating-system thread. `AnalysisContext` combines private data, lookup operations,
and scope guards; do not introduce a separate context wrapper.

The initial `ProgramInterface` supplies the full prepared program interface:
source and imported declaration contracts, types and layouts, completed constant
results, and definition-site lookup environments. Workers read these shared
records without making mutable local copies. Missing specializations and other
late declarations use explicit reservation and publication services.

Keep one `SemanticAnalyzer` implementation for preparation and module analysis;
do not add separate preparation, module, or checker orchestrator classes. Initial
preparation and later checking must be separated by ownership and API access.
The current serial pipeline closes initial preparation explicitly before body
entry, and checking helpers cannot obtain the whole mutable interface through
`AnalysisContext`. Completing the strict read-only handoff still requires removing
mutable aliases from nominal views and prepared records and isolating late
contract construction. A const reference and a runtime phase check alone do not
provide that final guarantee. Module analyzers must eventually accept only the
prepared read-only handle and controlled late-publication services.

At the output boundary, each module produces a self-contained `SemanticUnit` for
borrow checking and code generation. Its builder retains independent copies of
the module's declarations and required dependency contracts, types, constants,
and source mappings, alongside its bodies. Published units must remain usable
after their worker state and shared interface are released. These output copies
are distinct from the shared contracts workers read during analysis. Close final
module definition sets only after all source and generated work has joined.
This ownership also supports later extraction of module interfaces without
requiring serialization or caching in the first implementation.

Publishing means transferring a completed object into session-owned read-only
storage and relinquishing mutable access to it. Publish contracts and bodies
separately: finishing a body must not rewrite its signature. Remove mutable
aliases through nominal type views and syntax annotations. Readers must never
observe partially constructed records.

Registry reservation, type interning, lookup, and publication use stable storage
and short locks. Construct outside locks; never hold them while waiting or
calling another analysis service. Publish completed contents before marking them
ready. Competing equivalent requests share one canonical identity and producer.
Failures retain their underlying diagnostic and wake dependents.

Declaration and type local IDs belong to the session. Body operation local IDs
need their body/module owner when referenced elsewhere. Persistent IDs, symbols,
output ordering, and diagnostics must not depend on allocation or worker order.

### Scope ownership and name lookup

A logical module is the compilation boundary, not a source file. Reopened
fragments share one module identity; nested modules have separate tasks.
Declarations outside explicit modules belong to a synthetic root module.
Preserve imported artifact boundaries and original source order.

Keep one session-owned lexical scope tree. File/module fragments retain their
own using bindings and refer to registry-owned module names. Preserve overload
resolution, shadowing, visibility, and private access across files in the same
module. Lookup reads published data without lazily creating scopes or caches.

Each body or specialization scope has one constructing task. Attach children
beneath retained definition scopes through synchronized retention; a child-list
snapshot does not authorize reading unfinished bindings. Specializations use
the template's definition scope, not the caller's imports or private access.
Dump scope contents only after workers join, in stable source/owner order,
including incomplete work after failure. Retain the tree until dumping finishes.

## Implementation sequence

### 1. Separate analysis from semantic output and publish contracts

The serial driver-owned boundary is implemented. Before adding concurrency,
extend it to independently retained module results and synchronized publication:

1. Extend the completed-program `ModuleAnalysisResult` extraction to publication
   at module completion while preserving the explicit analysis-then-construction
   sequence and retained prerequisite decisions. Remove the aggregate result's
   duplicate decision storage when worker ownership replaces serial extraction.
2. Freeze or copy the shared declaration and type inputs each result references;
   a const handle alone does not make frontend views immutable.
3. Keep generated-work ownership and final global initialization coordination
   explicit when module construction can overlap other module analysis.
4. Extend the serial boundary regressions to concurrent source, imported,
   generated, and interrupted module results.


Audit `ProgramInterface`, `AnalysisContext`, `DeclarationRegistry`, `TypeRegistry`,
nominal frontend views, and `SemanticUnitBuilder`. Expression facts, active
scope/file/class state, diagnostics, and phase tracking already belong to each
`AnalysisContext`; body construction belongs to the later driver-owned builder. Finish isolating
mutable syntax, unresolved inputs, and contract construction from shared
preparation storage. Keep completed contracts and lookup data in
`ProgramInterface`, with explicit services for publication.

Reuse `finishDeclarationPreparation()` as the initial worker admission boundary.
Strengthen immutable ownership and publication behind it rather than adding
another freeze framework. Preserve self-contained output and a whole-program
adapter for existing consumers.

### 2. Implement concurrent registries and specialization coordination

Provide canonical reservation, readiness-aware lookup, immutable contract/body
publication, retained failure, and synchronized type interning. Extend the
existing distinction between specialization signatures and queued bodies.

The requesting task constructs a missing specialization contract inline in a
private `AnalysisContext`, then publishes it before checking its body. A separate
builder constructs the body from its completed checked results. A concurrent reader
may wait for that contract only if its producer is already running; it must not
wait for a queued producer behind blocked workers. Detect same-thread and
cross-thread dependency cycles. `--jobs 1` performs this work without self-waits.

Claim each required body exactly once. The requesting task finishes its claimed
work, including nested discoveries, before completing. Bodies discovered during
initial collection are assigned to workers; bodies already checked for constants
are reused. Generated definitions belong to the generic origin's module,
regardless of which worker checks them. Imported origins use explicit synthetic
specialization modules. Ordinary calls never wait for body completion.

Late contracts can have compile-time prerequisites. They need a safe synchronous
claim/execution path, including when a required body belongs to a module that has
not started. Never wait for queued body work or duplicate analysis. Prove these
cases before enabling them in experimental mode; otherwise diagnose the
unsupported path. Do not silently restart whole-program analysis.

### 3. Run module workers

Dispatch one analysis task per logical module after shared preparation succeeds.
Use one driver-owned pool bounded by `--jobs`, CPU limits, and memory limits.
Keep module traversal synchronous; do not introduce nested pools or continuations.
Add worker timing with this first concurrent implementation.

Publish completed bodies under their definition-owner modules. Borrow checking
uses private loan/move state and coverage sets. Preserve global initializer order,
destruction behavior, target assertions, and nested callable checks. Before
emission, validate combined coverage and global initialization summaries.

Completion requires all required bodies and initializers, no outstanding claims
or producers, and no unresolved or failed requests. Late specializations may add
definitions to an otherwise completed module until this final join. On failure,
cancel work, wake waiters, join workers, and retain valid partial debug data;
never publish a final artifact. Keep diagnostics deterministic across schedules.

### 4. Emit modules directly

Emit one LLVM module and object per logical Sun module, plus explicit support
and imported units. Do not merge application IR and repartition it by instruction
count. Keep LLVM objects private to each native task and reuse the native backend.

Assign exactly one definition owner for globals, specializations, vtables,
constants, and generated helpers. A support module owns program-wide startup,
shutdown, entry wrappers, and shared runtime helpers. Preserve global ordering,
constant addresses, exception identity, debug metadata, and native archive inputs.

Stage required Moon metadata/bitcode without concurrently mutating library
readers. Use available imported module boundaries; do not require a new Moon
format. For optimized builds, retain ThinLTO summary/import planning and its
barrier before parallel optimization and object emission. O0 omits ThinLTO.
Link once after all validation succeeds and clean partial outputs on failure.

### 5. Integrate and measure

Introduce `--parallel-modules`, off by default during development. `--jobs 1`
must exercise the new pipeline. Start with native executables; keep JIT, Moon
serialization, editor analysis, and other modes on existing paths until covered.
Reject explicitly requested unsupported modes and `--partition-size` combined
with module mode. Update CLI help, ownership documentation, and benchmark metadata.
Version affected artifact-cache behavior; worker count must not affect identity.

## Validation and acceptance

Add focused tests with each milestone, then run the existing suite:

- Names and scopes: reopened/nested modules, file-local using bindings, private
  access, partial classes, overloads, imports, and definition-site specialization.
- Preparation: unresolved required contracts prevent dispatch; ordinary bodies
  remain unchecked; prerequisite bodies are evaluated and retained exactly once.
- Isolation: concurrent module bodies and mutual calls work without shared mutable
  analysis states, builders, local scope bindings, type views, or LLVM objects.
- Output independence: module units retain their required dependency contracts,
  types, constants, and source mappings; borrow checking and code generation
  remain valid after releasing worker states and the shared interface.
- Coordination: competing/nested specializations build once, contract readers do
  not wait for bodies, real cycles are diagnosed, and no worker waits on queued
  producers. Cover late compile-time dependencies, failure, and cancellation.
- Completion: late generated definitions are retained; initialization, borrow
  coverage, cleanup, ABI/runtime behavior, and partial debug output are correct.
- Determinism: compare diagnostics and normalized semantic output at 1, 2, 4,
  and 8 workers. Artifacts must match across worker counts under the same module
  strategy; legacy partitions require ABI/runtime equivalence, not identical bytes.

Use controlled scheduling tests rather than elapsed-time assertions, repeated
shuffled runs, and ThreadSanitizer for isolated worker/registry tests where
supported. Build and run CTest from the Sun repository root according to
`AGENTS.md`, using at most half the available cores. Documentation-only changes
do not require a compiler rebuild.

Benchmark the current compiler against the legacy path at O0 and the normal
optimized profile, with fixed inputs, affinity, and module layout. Use one
preparation build and five measured builds for acceptance. Report total elapsed
and CPU time, peak memory, serial collection/constant time, time to first body,
worker utilization/waits, specialization work, borrow checking, IR generation,
ThinLTO planning, object emission, executable size, and runtime behavior.

Include the baseline/generics workloads, small programs, many tiny modules,
one large module, uneven modules, signature-heavy code, expensive constants,
and real projects such as `sun_ui` and `sun_plot`. Report the serial fraction
honestly: module workers do not remove initial collection costs.

Retain these promotion targets, subject to measurement rather than prediction:

| Measure | Gate |
| --- | --- |
| Eight-worker total time | At least 20% lower for optimized baseline and generics |
| One-worker and small-program time | No repeatable regression above 5% |
| Peak memory at the same worker limit | No growth above 25% without an approved tradeoff |
| Executable size | No growth above 5% without an approved tradeoff |
| Sustained runtime | No repeatable regression above 3% |
| Correctness, ABI, and determinism | No failures |

Repeat measurements when ranges overlap a claimed change. Do not enforce noisy
performance thresholds on shared CI machines or claim eight-worker results on
machines without eight available CPUs.

## Later: module interfaces and caching

After measuring module workers, consider extracting dependency interfaces from
the immutable contracts retained in self-contained module units. Include required transitive types/layouts, constants,
visibility, generic syntax, and compile-time bodies. Use compiler records rather
than generated header text that must be reparsed.

Extraction alone does not reduce collection cost. Caching needs persistent IDs,
complete dependency tracking, compiler/format versions, target/ABI/options, and
invalidation for relevant source, import, generic, and compile-time changes.
Measure cold builds, warm hits/misses, loading, validation, and serialization.
Independent interface generation or removal of the global collection barrier
is a separate later proposal, not a prerequisite for the first module workers.
