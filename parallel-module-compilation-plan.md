# Parallel compilation of Sun modules

## Goal and approach

Reduce clean compilation time while preserving language semantics, borrow
checking, diagnostics, ABI, deterministic output, and cross-module optimization.

Start with **serial declaration and type collection, followed by synchronous
module workers**. Each logical module ultimately produces its own LLVM module
and object file. Generated specialization units are separate deterministic output
owners, compiled by the tasks that first request them. Module interfaces and caching are later optimizations; resumable
analysis and a general dependency scheduler are not required for this version.

The [December 2026 benchmark](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.md)
identified semantic analysis and native-unit preparation as major costs.
[Raw measurements](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.json)
and the [earlier performance plan](compilation-performance-plan.md) provide the
baseline. Those measurements used Sun `3fa953397ad8` and LLVM 20.1.8; remeasure
the current compiler before claiming improvements. Existing native backend
parallelization is already implemented and should be reused.

## Current state

The driver now separates `ProgramInterfacePreparer`, `ModuleAnalyzer`, and final
session completion. Both coordinators compose the existing semantic checking
operations; neither owns a semantic builder. `SemanticAnalyzer` remains their
common checking implementation and a low-level serial adapter for existing
callers. Its constructor requires an explicit `AnalysisSession`.

`ProgramInterface` is immutable preparation output. It owns independent copies
of initial declaration and type records, source module local IDs, and the ordered
initialization decisions. Exact constants use type local IDs rather than mutable
frontend type pointers. Nominal frontend definitions are removed from the copies.
Neither module checking nor semantic construction can modify this interface.

`AnalysisSession` owns mutable frontend registries, retained definition scopes,
completed constants, generated syntax, specialization work, and nominal contract
preparation progress shared between checking tasks. The driver retains one session
for the compilation. Existing frontend operations still require serial access;
the session is not yet a synchronized registry implementation. Active lexical
position, diagnostics, expression facts, and checking helpers belong to the
current task's `AnalysisContext` and checking implementation.

The preparer can be destroyed before module checking begins. Checked prerequisite
bodies and aggregate decisions are transferred through the session between serial
tasks. Each module coordinator creates a fresh checking implementation and adopts
that retained work. The session detaches retained results' ownership references to
avoid a cycle. This serial adapter preserves current output consumers; splitting
the retained aggregate into independently published module results is unfinished.

In the current serial adapter, source tasks are ordered with global scope first. Reopened fragments share a task;
nested modules are separate. After all source tasks,
`AnalysisSession::finalizeProgramAnalysis()` drains late generated work and
validates initialization coverage. Its outcome contains a completed
`ProgramAnalysisResult` or a diagnostic with incomplete checked decisions.
Each `ModuleAnalyzer::analyze()` returns a success or failure outcome and retains
its decisions in the session. `AnalysisSession::extractModuleResult()` copies
module decisions only when serial `buildModule` construction is requested before
the next source task starts. Completed program results still support extraction
of final module definition sets, including late generated work. Source syntax
remains borrowed from the driver; generated syntax and frontend dependencies
remain retained by the session. The legacy driver sequences a checking adapter
and `SemanticUnitBuilder::constructProgram`; construction owns failure snapshot
recovery. These whole-program adapters are not barriers for the future module
pipeline, which applies outcome boundaries per source and generated unit.

Named function, lambda, and intrinsic contract construction stages parameter
records privately before publication. Failed parameter construction preserves
registered binders or avoids allocating intrinsic binders, allowing corrected
retries. Contract construction, nominal frontend views, and shared registry
publication still need isolation and synchronization before concurrent checking.

Source tasks now drain their own claimed specialization bodies across module
boundaries, including nested discoveries, before handing work back to the session.
Unclaimed collection work stays assigned by origin, and another active requester's
claims are not taken. The existing session registry reuses identities and completed
bodies. Construction and code generation still use the whole-program adapter;
separate cached generated units and per-module emission are not implemented yet.

## Remaining ownership work

Replace the serial aggregate handoff with module-owned checked result publication,
while retaining prerequisite bodies exactly once. Make late declaration/type
reservation and specialization claims safe between concurrently active contexts.
The immutable interface must remain unchanged throughout that work. Preserve
separate builder ownership and self-contained output copies.

## Required separation of analysis and construction

The current serial driver runs two distinct operations:

```cpp
auto analysis = session.finalizeProgramAnalysis();
auto construction = SemanticUnitBuilder::constructProgram(std::move(analysis));
```

The later module scheduler must preserve this separation per logical module:

```cpp
auto analysis = moduleAnalyzer.analyze();
auto construction = builder.constructModule(std::move(analysis));
```

The module-local API above is the concurrency target. The current serial adapter
uses `ModuleAnalyzer::analyze()` followed by explicit
`AnalysisSession::extractModuleResult(module)` instead of creating unused
snapshots. Neither analyzer owns or calls `SemanticUnitBuilder`. The driver owns
both operations and their lifetimes. Construction consumes read-only results;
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
separate operations. `AnalysisSession::finalizeProgramAnalysis()` returns an outcome containing checked
results or a diagnostic with incomplete decisions, and the driver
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
    Prepare[Prepare shared program interface] --> Workers[Dispatch module tasks]
    Workers --> Analyze[Analyze one module]
    Analyze --> Construct[Construct its semantic unit]
    Construct --> Borrow[Borrow-check its unit]
    Borrow --> IR[Emit its LLVM module]
    Analyze --> Claim[Claim or reuse specialization]
    Claim --> Generated[Requester checks, constructs and emits generated unit]
    IR --> Join[Join source and generated work, validate coverage]
    Generated --> Join
    Join --> Native[ThinLTO planning and parallel object emission]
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
4. Each task analyzes its module, constructs its semantic unit, borrow-checks
   it, and emits its LLVM module. These stages overlap across tasks: A can emit
   IR while B is analyzing. Each stage returns an outcome containing successful
   output or a diagnostic and retained partial work. Analysis never calls a
   builder, and construction never calls analysis. Ordinary calls need only the
   published signature. A specialization's first requester claims and completes
   its generated work; other requesters reuse the shared results.
5. Join source and generated work and validate initialization and semantic
   coverage before cross-module optimization and final linking. Completion
   consumes the prepared initialization plan; it never reevaluates or reorders
   globals. A global absent from the plan is an error. LLVM emission can precede
   this join; no final artifact is published until validation succeeds.

Upfront collection covers the declarations required by the program, not every
possible generic instantiation. Workers still construct body-local declarations
and newly requested specializations through the shared registry services.

## Ownership and publication

| Owner | Data and responsibility |
| --- | --- |
| Driver | Session lifetime, one bounded worker pool, phase boundaries, joining, and linking |
| ProgramInterface | Immutable initial declaration/type contracts, module identities, and initialization decisions |
| AnalysisSession | Shared frontend registries and definition environments, generated work, specialization coordination, and retained results |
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

Keep `ProgramInterfacePreparer` and `ModuleAnalyzer` as separate coordinators
using the same semantic checking operations through composition. Do not duplicate
signature resolution, expression checking, body checking, or constant evaluation.
The preparer may invoke body checking for a compile-time prerequisite and retain
that result for later source tasks. Module checking may construct late contracts
through `AnalysisSession`; it never modifies the frozen `ProgramInterface`.
Use explicit lifecycle methods rather than friend access between these owners.

At the output boundary, each module produces a self-contained `SemanticUnit` for
borrow checking and code generation. Its builder retains independent copies of
the module's declarations and required dependency contracts, types, constants,
and source mappings, alongside its bodies. Published units must remain usable
after their worker state and shared interface are released. These output copies
are distinct from the shared contracts workers read during analysis. Close final
source-module definition sets at source-task completion. Later specialization
requests produce separate generated units instead of reopening source units.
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

1. Completed source tasks support explicit `ModuleAnalysisResult` extraction
   from the session, preserving the analysis-then-construction sequence and
   retained prerequisite decisions. Replace this serial snapshot with
   session-owned immutable publication and remove the aggregate result's
   duplicate decision storage.
   The current adapter still groups generated definitions with their origins.
   Replace that output grouping with deterministic generated units so later
   requests cannot reopen an already emitted source module.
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
preparation storage. Keep immutable initial contracts in `ProgramInterface` and shared frontend
coordination in `AnalysisSession`, with explicit services for late publication.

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
are reused. Producer responsibility is distinct from lexical and output ownership:
if B first requests A.identity<i32>, B performs its checking, separate semantic
construction, borrow checking, and code generation. Definition-site lookup and
visibility still come from A. The definition is emitted once in a generated unit
whose persistent identity derives from the generic origin and canonical arguments,
never from B or worker order. Keep the declaration's lexical module and generic
origin intact; track generated-unit emission ownership separately. Imported origins
use the same generated-unit rule. Ordinary calls never wait for body completion.

The session cache owns canonical specialization identities, published contracts,
checked results, constructed units, and emission results at distinct readiness
stages. Concurrent equivalent requests share one producer and reuse its completed
outputs; they do not each emit a definition. Cached emission results are owned
artifacts or serialized IR, never mutable LLVM objects shared between workers.
Retain the producer's diagnostic on failure. The requester completes nested generated work before its task finishes.
The cache is initially in-memory for one compilation; persistence and cross-build
invalidation remain later work.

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

Publish source bodies under their logical modules and specialization bodies under
their deterministic generated units. Each task drives analysis, construction,
borrow checking, and LLVM emission for its source unit and claimed generated work.
No whole-program analysis/construction or construction/emission barrier is allowed.
Borrow checking uses private loan/move state and coverage sets. Preserve global
initializer order, destruction behavior, target assertions, and nested callable
checks. Validate combined coverage and global initialization summaries at the join.

Completion requires all required bodies and initializers, no outstanding claims
or producers, and no unresolved or failed requests. Late specializations add
separate generated units; completed source units remain closed. On failure,
cancel work, wake waiters, join workers, and retain valid partial debug data;
never publish a final artifact. Keep diagnostics deterministic across schedules.

### 4. Emit modules directly

Emit one LLVM module and object per logical Sun module, plus deterministic
generated specialization units and explicit support and imported units. Do not merge application IR and repartition it by instruction
count. Keep LLVM objects private to each native task and reuse the native backend.

Assign exactly one definition owner for globals, specializations, vtables,
constants, and generated helpers. A support module owns program-wide startup,
shutdown, entry wrappers, and shared runtime helpers. Preserve global ordering,
constant addresses, exception identity, debug metadata, and native archive inputs.

Stage required Moon metadata/bitcode without concurrently mutating library
readers. Use available imported module boundaries; do not require a new Moon
format. For optimized builds, retain ThinLTO summary/import planning and its
barrier before parallel optimization and object emission. O0 omits ThinLTO and
may emit private objects before the final join; publication still waits for validation.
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
- Coordination: B requests A's specialization and finishes it before B completes;
  C reuses its identity, checked body, constructed output, and emitted definition.
  Nested requests stay with their producer; unclaimed work and other producers'
  claims are not taken. Generated-unit identities and output owners do not depend
  on which requester wins. Competing/nested specializations build once; contract readers do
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
