# Parallel compilation of Sun modules

## Goal and evidence

Reduce clean compilation time by compiling each logical Sun module separately
on a worker, producing its own LLVM module and object file directly. Preserve
language semantics, borrow checking, deterministic output, diagnostics, and
cross-module optimization.
This is an implementation plan, not a claim that the proposed speedups have
already been achieved.

This plan follows the December 19, 2026 local benchmark and complements
[the earlier compilation performance plan](compilation-performance-plan.md).
That document contains the native backend prototype and historical measurements;
do not repeat its already implemented backend parallelization.

Evidence is in the workspace-local
[report](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.md),
[raw results](../../build/sun_benchmarks/ci-rerun/full/run-1797702378395-455495/results.json),
and adjacent timing JSON files. These are retained investigation artifacts, not
repository dependencies. The run used Sun `3fa953397ad8`, LLVM 20.1.8, a Ryzen 9
7950X, and logical CPUs 0–7. Source inspection for this plan used `55b7c17d5be9`;
rebuild and remeasure the current revision before attributing changes to this plan.

The diagnostic builds below hold CPU affinity and the 10,000-instruction
partition budget fixed, changing only the worker limit. Each cell is a median
of five measured builds after one preparation build. These differ slightly from
the report's ordinary language comparisons, which also change CPU affinity.

| Diagnostic workload | Native units | 1 worker | 8 workers | Speedup |
| --- | ---: | ---: | ---: | ---: |
| Baseline, O0 | 27 | 6.297 s | 4.831 s | 1.30× |
| Baseline, optimized | 27 | 13.789 s | 6.983 s | 1.97× |
| Generics, O0 | 10 | 2.309 s | 1.957 s | 1.18× |
| Generics, optimized | 10 | 3.908 s | 2.329 s | 1.68× |

The baseline has 256 source modules and 8,192 concrete transforms. Generics has
32 generated modules and 2,048 specializations. Eight native workers were
actually used in every measured eight-worker diagnostic build.

| Selected stage, 8 workers | Baseline O0 | Baseline optimized | Generics optimized |
| --- | ---: | ---: | ---: |
| Source parsing | 0.144 s | 0.143 s | 0.006 s |
| Semantic analysis | 1.602 s | 1.601 s | 0.901 s |
| Borrow checking | 0.141 s | 0.139 s | 0.037 s |
| Initial LLVM IR generation | 0.262 s | 0.260 s | 0.059 s |
| Partition preparation and serialization | 1.234 s | 2.373 s | 0.382 s |
| LLVM optimization | 0 s | 1.014 s | 0.280 s |
| Machine-code generation | 0.225 s | 1.002 s | 0.251 s |

Stage bars measure unions of active intervals and can overlap or nest. Do not
add them to reconstruct total build time. In the optimized baseline's serial
partition preparation, raw nested records show approximately 0.405 s cloning,
0.405 s bitcode serialization, and 1.140 s ThinLTO import planning. These are
included in the partition-preparation row, not additional costs.

The priority is therefore semantic analysis and preparation of native units.
Parallel parsing alone cannot produce a large improvement, and parallel IR
emission alone saves little unless it also removes combined-module partitioning.
Keep ThinLTO planning visible: direct module emission does not automatically
eliminate its cost. Input hashing is another roughly 0.28 s, but changing it is
outside this workstream.

## Architecture and invariants

### Current implementation

- `Driver::parseSourceFiles` retains one `SourceFileAST` per input file, including
  its original module fragments. The registry associates reopened fragments with
  one logical module. A source file is not an independent compilation unit.
- `SemanticAnalyzer` loads libraries, prepares using bindings, registers
  declarations, resolves types and signatures, checks bodies and generated
  specializations, and evaluates global
  initializers. Its scopes, registries, syntax preparation, and builder are mutable.
- `SemanticUnitBuilder` publishes one immutable `SemanticUnit`. Borrow checking
  and code generation read it without retaining frontend state.
- `BorrowChecker::check` checks initializers and function bodies sequentially,
  sharing a visited-operation set and finally checking whole-unit coverage.
- `CodegenVisitor::codegen` declares symbols and emits every body into one LLVM
  module. The driver links required Moon definitions before native preparation.
- `partitionCompilationUnits` assigns definitions, promotes cross-unit symbols,
  clones and serializes units, and prepares ThinLTO imports. Only afterward do
  isolated LLVM workers optimize and emit objects.

Implementation entry points are `src/driver/pipeline/`,
`src/semantic_analysis/`, `src/borrow_checker/semantic_unit_checker.cpp`,
`src/codegen/expressions/semantic_expressions.cpp`, and
`src/driver/parallel_compilation/native_compilation.cpp`. Consult the semantic
program and driver READMEs for ownership contracts, but verify concurrency claims
against implementation; some overview diagrams predate the native worker path.

### Target flow

First collect names and resolve every declaration contract that does not need a
computed value. Mark the remaining contracts pending and record their constant,
layout, and inferred-type dependencies. In `evaluateConstants`, analyze
only the bodies required by those dependencies, perform compile-time evaluation,
and finish newly unblocked contracts. Repeat as dependencies are discovered.
Only then dispatch the remaining logical-module bodies to workers sharing the
published contracts and specialization service.

```mermaid
flowchart TD
    Driver[Driver owns session, worker pool, and stage coordination]
    Driver --> Inputs[Discover inputs, parse files, and load import contracts]
    Inputs --> Register[registerDeclarations: establish identities, type objects, and scope bindings]
    Register --> Contracts[collectDeclarations: resolve available declarations and mark pending ones]
    Contracts --> Prerequisites[evaluateConstants: resolve pending declarations and evaluate constants]
    Prerequisites -->|new dependencies| Contracts
    Prerequisites -->|contracts ready| Modules[Assign logical modules and definition owners]
    Modules --> Workers[Run synchronous module analysis and borrow checking on workers]
    Workers <-->|reserve and read published contracts| Registries[Thread-safe declaration and type registries]
    Workers <-->|prepare contracts and claim required bodies| Specializer[Thread-safe specializer]
    Workers --> Specializations[Requesting tasks analyze claimed bodies in private contexts]
    Specializations -->|nested requests| Specializer
    Specializations --> Results[Publish bodies under their definition owners]
    Workers --> Join[Driver joins tasks after their owned work completes]
    Results --> Join
    Join --> Complete[Freeze module definition sets]
    Complete --> IR[Emit one LLVM module per logical Sun module in parallel]
    IR --> Summaries[Resolve imports and prepare ThinLTO summaries]
    Summaries --> Native[Optimize and emit one object per module in parallel]
    Native --> Link[Driver validates results and links once]
```

A logical module is the compilation boundary, not a source file or a group of
LLVM functions. Associate reopened fragments in existing source order, preserving
file-local using statements. Give each nested logical module its own task; its declarations
retain their parent namespace and visibility. Top-level declarations outside an
explicit module belong to one synthetic root module. A Moon package is an
artifact boundary and may contain several logical modules.

Start with one LLVM module and one object per logical Sun module. Do not combine
small modules or split large ones by instruction count in this design. Measure
uneven workloads and tiny-module overhead before proposing a different policy.
A small, explicit support module owns program-wide startup and runtime helpers.
Imported native archives remain native linker inputs.

Ordinary cross-module calls require the callee's published contract, not its
completed body. Mutually calling modules can therefore compile concurrently.
Track genuine dependencies on unresolved layout, constants, inferred results,
and specialization contracts separately; a call graph is not the scheduling
DAG. Preserve valid recursion and report actual semantic dependency cycles.

### Scope ownership and name lookup

One compilation session is shared by all analysis tasks. Its declaration
registry owns module records, their parent relationships, and the module name
binding index. A binding maps `(module declaration local ID, source name)` to
one or more declaration local IDs, including overloads. Nested modules are
named declarations in their parent module. Source declarations outside explicit
modules belong to the synthetic root module described above; preserve imported
artifact boundaries. The index selects declarations; their records
supply visibility, ownership, readiness, and contracts.

Do not introduce a separate module-binding tree made of `LexicalScope`
objects. `LexicalScope` represents lexical environments: files, invisible
module fragments, declaration parameters, functions, and blocks. A fragment
records its module declaration local ID and refers to registry-owned bindings;
it does not copy the module's declarations. File-local using environments live
in lexical scopes rather than a shared module scope filtered by the current
analyzer's source-file ID. Preserve the existing import extent for repeated
fragments in the same file, sharing their immutable file/module import
environment where required.

For example, `first.sun` defines private `app.secret`, while `second.sun`
defines `app.run`, which calls `secret`:

```text
Compilation session
  Declaration registry
    Module app
      binding "secret" -> secret declaration local ID (private, owner app)
      binding "run"    -> run declaration local ID (public, owner app)
  Lexical scope tree
    first.sun file scope
      app fragment (module local ID -> registry)
        using bindings for this file/module
        secret function scope
          body block
    second.sun file scope
      app fragment (same module local ID -> registry)
        using bindings for this file/module
        run function scope
          body block
```

Lookup of `secret` from `run` starts with local and parameter bindings, then
consults the registry's bindings for `app`. Both declarations belong to `app`,
so private access is allowed even though their files differ. Lookup never
searches the other fragment's body scopes or using bindings. A file-local
`using` from `first.sun` does not become visible in `second.sun`. A child
module can read an outer module's bindings without waiting for the outer task's
bodies. Preserve current shadowing, import precedence, ambiguity diagnostics,
and visibility rules throughout this migration.

`LexicalScopeBindings` is lexical-only and owned by one scope. It groups lexical
name maps, parameter bindings, and frontend declaration views. Module fragments
borrow registry-owned `ModuleLookupMetadata` for variable lookup information
and shared module visibility; source-name bindings live in a separate registry
index. Fragments never share a `LexicalScopeBindings`.
Nominal template identity and binders live on declaration records. Borrowed
syntax and definition scopes live in declaration-keyed session construction data;
neither scope storage type owns template inputs.
Remove module frontend indexes as their remaining lookup paths move to canonical
registry records. This shared frontend storage is an intermediate representation,
not the final owner of type lookup data.

For concrete nominal types, the target lookup path is source name → declaration
local ID → `TypeRegistry` → type. `LexicalScope` owns name traversal, shadowing,
and visibility checks; `TypeRegistry` owns the canonical type contracts and their
frontend views. Remove the additional class, interface, and enum view maps from
both lexical and module storage. Those maps currently retain pointers to views
already owned by `TypeRegistry::nominalTypes_`; changing their keys to declaration
local IDs removes duplicate name indexing but does not complete this cleanup.

Provide non-creating type lookup with explicit readiness requirements before
switching these callers. The current `getClass`, `getInterface`, and `getEnum`
methods can create frontend views, so they cannot directly replace a probe for
an existing binding. Name resolution may identify a reserved declaration without
a ready type contract; reading an existing view must not imply layout readiness,
create a view, or advance declaration preparation. Keep reservation and
construction separate from lookup.

Generic template metadata describes declarations awaiting specialization, not
concrete types. Keep canonical identity and binders in declaration records, and
borrowed syntax and definition environments in analysis construction data keyed
by declaration local ID. Read source constraints directly from retained syntax;
do not introduce generic-info tables in `TypeRegistry`.
Concrete specialized types use the same type-registry lookup as other types.

The session owns one lexical-scope tree and keeps it alive until all tasks and
requested debug dumps finish. Establish file/module fragments, using bindings,
and top-level template definition environments before dispatch, then freeze
their lookup bindings. Workers borrow these scopes for read-only lookup. Keep
definition-scope references in frontend construction data; canonical
declaration records remain free of scope pointers. Use these retained scopes
directly rather than introducing a second definition-environment
representation.

Each task exclusively constructs its body and specialization scopes, but the
session tree owns their storage. Attach new children to shared parents through a
synchronized operation. Initialize each child's parent link before making it
visible in the parent's child list, and never reparent retained scopes. The
parent link represents lexical ancestry, not which task may mutate the child.
A logical-module task may check bodies in several files, while a nested module
is a separate task. No worker reads another task's unfinished child bindings or
traverses its mutable body scopes. Child-list snapshots synchronize topology
only; they do not publish completed scope contents.

For example, A specializes `B.Box<i32>` by attaching a new specialization scope
beneath B's retained definition scope. A alone constructs that specialization's
parameters and body. C reuses the same session-wide declaration local ID and
published contract, waiting only if the contract is still being prepared. A
checks the body; B owns the emitted definition. Neither C nor B accesses A's
unfinished construction data. Body failure fails the compilation, including
callers that reused its contract.

A template discovered inside a body retains its session-owned defining scope;
any lookup environment exposed to another task must first be frozen and safely
published. Never expose mutable bindings merely because the scope is alive.
Freezing bindings does not prohibit synchronized attachment of new child scopes.

Enforce this boundary in scope APIs before enabling workers. Separate read-only
navigation from creation, including file/fragment and declaration parameter
scope lookup. A read must not lazily add children, name bindings, using
bindings, or caches to a shared scope. Prepare shared file/module indexes
before dispatch. Reject mutations of published lookup bindings, permit only one
task to construct each body scope, and synchronize child attachment.
Registry-backed lookup still requires synchronized contract publication;
freezing a scope's bindings does not freeze its registry.

Each task has a private `AnalysisContext` holding its current scope, class,
source location, and analysis flags, plus private expression facts, temporary
syntax, and body construction data. Tasks share session registries and the
specialization service, not the entire mutable `AnalysisState` as it
exists today. Contexts and working data belong to tasks, not operating-system
threads; one worker may execute several tasks over time. Each context is used
by only one task at a time. Body analysis remains synchronous.

The starting lexical environment identifies the module of the code being
analyzed and its using bindings. Preserve that environment's access rules while
probing qualified names or imported modules; finding a candidate in another
module must not grant that module's private privileges. A specialization
retains its definition's file/fragment and parameter environment regardless of
the calling module. Diagnostics still retain source locations, and contract
reads still need session registry access. The current explicit `AccessContext`
parameter is an intermediate compatibility boundary, not a requirement to keep
active-file import filtering after lexical environments carry that information.

Register source-visible module bindings explicitly during declaration
preparation and freeze those bindings before body dispatch. Reserving or
publishing a generated declaration does not automatically expose its name.
Body-local names remain lexical bindings even when their declarations live in
the registry. Any required late synthetic module or source-visible binding must
use a separate synchronized publication path with explicit ownership. Preserve
canonical identities, overload ordering, duplicate-name checks, and imported
binding reuse; module-name indexing does not replace contract readiness checks.

### Debug scope dumps

Traverse the session-owned lexical tree after all workers join, including after
cancellation on error. Keep source mappings and task completion/failure metadata
until the dump finishes. The dumper never inspects unfinished scope contents
while their task is running; copying a child list does not make those contents
safe to inspect concurrently.

Associate scopes with their definition-owner module and preserve file fragments.
A specialization requested by A for B's template appears beneath B's definition
environment even though A performed the analysis. Display analysis responsibility
separately where useful. Walk modules and children in stable source/owner order,
not child-attachment order, worker number, completion order, or local ID allocation
order. Mark failed, cancelled, incomplete, and unstarted work explicitly without
requiring a fully published semantic program.

Scope storage remains in the session tree throughout analysis and rendering;
there is no separate private-root collection to merge into the dump. Render
cross-declaration references as links rather than copying referenced subtrees.
Release the session only after tasks, construction references, and requested
debug output are finished. Live scope-content snapshots are outside this design.

### Shared state and publication

Introduce a compilation session that owns concurrent declaration and type
registries, module name bindings in the declaration registry, specialization
requests, the retained lexical-scope tree, and module results. Each module task
owns its active scope stack, expression facts, temporary syntax, semantic body
construction, borrow-checker state, and LLVM state. Do not make the entire existing
`AnalysisState` shared by placing a mutex around it.

Registry APIs must separate identity reservation, contract publication, and body
publication. For executable declarations the lifecycle is:

`Reserved → Contract ready → Body ready`, with a terminal `Failed` state.

A type has a reserved identity followed by a published complete type description
or failure; imported/foreign declarations need no local body. Recursive type
references may retain reserved handles, but consumers requiring layout must wait
for a complete contract. Never return mutable or half-initialized records to readers.

Published contracts and bodies are immutable and stored separately. Publishing
an analyzed body does not mutate its callable contract. Every entry has stable
storage or an opaque stable handle, and backing-container growth cannot invalidate
readers. Publish with synchronization that makes the completed record visible
before its ready state. Retain records until all tasks using the session finish.

Use short, sharded registry locks for lookup, interning, reservation, and state
transitions. Construct records and perform analysis outside those locks. Do not
hold a registry or specializer lock while requesting another service, analyzing
code, or waiting for a dependency. Concurrent insertion of an equivalent type or
declaration must return the same canonical identity and one publication owner.
A failed publisher wakes all dependents with the same underlying failure.

Declaration and type local IDs belong to the shared compilation session. Body
operation local IDs belong to their owning module/body and require an explicit
owner when referenced elsewhere. These identities must not be conflated. Local
allocation order may vary with scheduling, but persistent IDs, linker symbols,
serialized ordering, diagnostics, and output filenames must not depend on it.
Canonicalize output traversal using existing persistent identities and stable
source order, never raw allocation order.

The published contract layer is incrementally extended with immutable entries.
Workers can read existing entries while other workers safely publish new
declarations and types, without rebuilding a whole-program contract snapshot.

### Driver coordination and completion

`Driver` owns the compilation session and one bounded compilation worker pool.
The session owns registries and module bindings, retained lexical environments,
specialization request records, and module and specialization contexts/results. The driver prepares
contracts, submits module tasks, joins their source and generated work, advances
to native compilation, validates results, links, and invokes debug dumping.
Workers never recursively invoke the driver's whole compilation pipeline.

The pool only executes submitted tasks within `--jobs`, affinity, quotas, and
memory limits, and supports cancellation and joining. It does not suspend body
analysis, manage continuations, or maintain a ready queue of paused callers.
Do not introduce a separate `CompilationScheduler` abstraction or nested pools.

Each module analysis task runs synchronously to completion or failure. Missing
specialization contracts are prepared directly on the requesting thread through
the specializer, outside registry locks. A caller finding an in-progress contract
owned by another thread may wait for publication without holding registry locks;
the producing thread must already be executing contract preparation, not be a
queued job behind waiting module tasks. Contract preparation never waits for a
queued body. Record these waits and detect invalid dependency cycles explicitly.

The task that first requests a required specialization body claims responsibility
for analyzing it. Definition ownership does not determine the executing worker.
For example, module A defines `Box<T>`. B's worker first requests `A.Box<i32>`,
reserves its canonical entry, prepares and publishes its type and member
contracts, and takes responsibility for checking its required bodies. If C then
requests `A.Box<i32>`, it receives the same declaration local ID and published
contracts. C neither repeats body analysis nor waits for B's body checking. If
C arrives before contract publication, it waits only for that contract. A's
ordinary module task can still be running throughout this sequence.

B analyzes the specialization in its own private construction context whose
scopes reference A's definition-site lexical environment. It never mutates A's
body scopes or enters A's mutable module analysis context. The completed definition belongs to A for emission. If B's body
analysis fails after C has reused the contract, the session fails and no final
artifact is published. Contract reuse does not imply body-checking success.

Publish the contract before checking its body. Other requesters can immediately
use that contract without waiting for body completion. Recursive requests reuse
the contract and cannot claim the body a second time. Once B has claimed a
body, later requests from C leave that responsibility with B, whether the body
is pending, being analyzed, or complete. The requesting task may
check the body synchronously after preparation is complete, or retain it in its
own pending work until its current analysis reaches a safe boundary. It must
finish all claimed bodies, including nested discoveries, before completing. Do
not send this work to the defining module's worker or introduce owner-module
body dispatch rounds. At most one task uses any private context at a time.

Bodies discovered during serial contract preparation remain unclaimed until
body analysis is allowed. The driver assigns required unclaimed bodies to initial
worker tasks. An imported body whose contract is available but whose definition
is not needed stays unclaimed; the task that first needs its definition claims
it even if another task originally prepared its contract.

Use synchronized request and body accounting: reserve a request before
construction, record body responsibility before publishing the contract, and
join all producers before testing for completion. Completion requires no
unclaimed required bodies, no pending or active claimed bodies, no active
producers, and no unresolved or failed contract requests. Cancelled or failed
work cannot count as successful completion. A failed task marks its unfinished
body claims failed and cancels the session; another requester cannot mistake
those claims for completed work. `--jobs 1` follows the same algorithm
with inline contract preparation and task-owned body analysis, without waiting
for itself.

Freeze module definition sets only after all recursively discovered bodies and
initializer work finish. This barrier prevents a late specialization request from
adding a definition to an already emitted module. Tasks publish immutable bodies
through the session under their definition owners; preparing or checking a
specialization on another module's worker never mutates that owner's private
analysis context or builder. On error, the driver cancels work,
wakes contract waiters, joins workers, and retains valid contexts for a requested
partial debug dump. No final artifact is published.

Uneven task-owned specialization work and publication waits may leave workers
idle. Measure their cost before proposing work transfer or resumable analysis. A
module-call topological sort is unnecessary because ordinary calls consume ready
contracts. Use dependency ordering for actual contract/layout requirements and
cycle detection for synchronous specialization requests.

## Implementation sequence

Scheduling policy: required specialization bodies belong to the requesting
analysis task, while their generated definitions retain the generic origin's
module ownership. The existing serial per-module queues and bounded drains
below describe serial staging. The next steps are registry-owned module name
bindings and file/fragment lexical environments, followed by private
specialization contexts and independent contract publication. Body work stays
on the requesting task. The explicit-context lookup migration is an intermediate
fix; the registry and lexical-scope design above is the accepted target.

Current progress: phase 1 is in progress. The serial analyzer has timed phases,
body-entry guards, and an explicit queued specialization-body drain. Module
aliases now resolve during declaration preparation, including forward chains,
with cycle diagnostics and definition-site lookup. Explicit source-global types
and bindings with immediately available types are prepared without visiting runtime
initializers; initializer completion remains separate so constant dependency
checks still run. The implementation now replaces the whole-input serial fallback
with pending declaration records and an explicit `evaluateConstants` phase. Inferred
globals and named array dimensions wait while independent signatures are
collected. Constant evaluation requests only the bodies it actually reaches;
completed prerequisite bodies are retained and skipped by ordinary traversal.

Declaration collection includes non-generic interface fields, method signatures,
and inherited contracts. Interfaces and implementing classes that depend on
constant values join the pending work list. `evaluateConstants` drains that
list, including newly discovered dependencies, before ordinary body analysis.
Required body checks are nested work within constant evaluation. The old
`prepareConstructionInputs` phase is removed; imported ABI assertions run last,
after bodies and global initialization decisions, before semantic publication.

Resolved declaration types now populate the canonical declaration records during
`collectDeclarations`. Pending declaration resolution populates those same records
during `evaluateConstants`. There is no separate `ConstructDeclarations` traversal:
body analysis attaches checked bodies and initializers to the existing records.
Scope lookup tables still provide frontend lookup indexes, but completing a
contract also writes its resolved signature, fields, or storage type to the
registry. Regression tests inspect typed records before body analysis and after
pending declaration completion.

Frontend class, interface, and enum definitions are stored inline in their
declaration records. Their `NominalType` views borrow those records rather than
owning separate definitions. Publication retains detached ID-based records and
rejects mutable frontend data. Structural types remain independent type descriptions.

Concrete source classes now complete interface conformance and inherited
default method signatures during collection, or when their pending constants
resolve. Same-module source partial methods join the primary definition before
collection; their signatures and bodies retain their original file using
bindings. Earlier bodies can call later classes' default and partial methods
using the prepared records. Covariant returns resolve the returned class's
declared interface claims without checking its bodies. Partial declarations
must belong to the primary class's logical module. Reopened fragments and
separate files can contribute methods; nested or unrelated modules and
consumers of imported classes cannot. Collection rejects these invalid targets
before merging their methods. Regression coverage includes module ownership,
imported targets, reopened fragments, per-file using bindings, and pending
same-module signatures. Source merging also handles generic primary definitions
before specialization. Local classes retain synchronous body-time extension
checking; there is no pending-extension queue. Moon export retains the
completed primary class and omits the merged partial syntax and its separate
declaration record. Validation: the compiler build, focused regressions, and
the full CTest suite passed; six tests were skipped and two disabled.

Class shape preparation lives in lazily allocated frontend construction data
owned by semantic analysis state, with explicit unprepared, preparing, ready,
and failed states. General publication state remains on registry entries;
class-specific preparation data is excluded from published programs. Scope registration owns nominal
name collisions and permits repeated registration only for the same declaration
local ID. The separate `DeclarationState` bookkeeping object is removed. Shape
readiness remains distinct from complete contracts and checked bodies.

Generic enum uses now include payload annotations in constant dependency
collection, using the template's definition scope and source file. A focused
regression verifies that an unsupported array payload is diagnosed after its
named dimension resolves, rather than failing during initial collection.
Validation: the test target builds and focused regressions pass. Broader CTest
shard validation reports five native-build tests failing with linker
`Bad system call` errors; the other tests in those shards pass.

Deferred preparation tasks are keyed by registered declaration ID in the
analyzer, with an ordered ID queue and stable task storage. The registry uses
one declaration lifecycle: registered, pending, resolving, declared, defining, defined,
and failed. Declared means preparation has completed; Defined means the semantic
definition is complete. Immediate source preparation also marks declarations as
declared, without downgrading definitions completed during preparation. This
serial migration does not yet provide synchronization for workers. Unnamed
`declare` requests receive identities for deferred work without publishing aliases
or introducing names. Callable body-state tracking uses one shared scope guard;
repeated failure reporting preserves the original diagnostic.

Phase 1 remains in progress: complete the usable immutable contract boundary
and extend dependency coverage before concurrent registries and module workers.
Prerequisite scheduling does not itself enable parallel compilation.

Constant dependency collection now follows concrete class annotations through
their registered definition scopes, as it already does for generic classes and
interfaces. A signature using a class with a pending array field stays pending
until the dimension resolves. The regression checks that the signature then
becomes declared without checking its body. The regression fails with the original
traversal and passes with the change. The compiler and standard-library and TLS
test binaries build successfully outside the sandbox; the sandboxed linker still
fails with `Bad system call`. Full CTest validation reports two failures, both
reproduced with the original traversal: imported interface inheritance reports
an invalid declaration-state transition, and the URL-library import fixture
reports a library identity mismatch. Six tests are skipped and two disabled.

Template body validation now leaves declaration lifecycle state unchanged when
semantic record construction is disabled. Previously, validating a retained
imported interface default could try to move an already defined declaration back
to defining. Concrete body construction still records definition failures. A
focused regression checks that template validation preserves its declaration
state without constructing a body, and the existing imported-interface test now
passes for JIT and native execution. Validation: the build and focused tests
pass. Full CTest now reports only the existing URL-library identity mismatch
in shard 20; six tests are skipped and two disabled.

Concrete callable signature construction now marks its declaration declared
when the signature is ready, including generated specializations. The body-entry
guard only advances to defining; it no longer hides missing signature preparation
by marking a declaration declared itself. A focused regression checks readiness
before a queued specialization body runs. The build and focused tests pass;
full CTest still reports only the existing URL-library identity mismatch.

Pending declarations retain syntax, definition scope, and constant dependencies
without storing callbacks. Original failures are retained separately. Repeated
failed requests rethrow the same exception without retrying resolution.
Immediate and deferred resolution share `resolveDeclarationContract`, also used
by interface shape requests. Class registration still precedes member resolution,
and imported class conformance remains in definition analysis.
Class layout, method-signature, and conformance rules now live in `ClassAnalyzer`;
declaration collection and class definition analysis use its
`resolveClassContract` entry point.

The analyzer runs using binding and partial-class merging as separate timed
phases after type registration, before collecting contracts. Imported bundles
follow the same order. Regression coverage verifies rejection of invalid partial
targets during merging, retained failures, and existing module/import behavior.
This remains a serial pipeline; concurrent publication and module workers are
not yet implemented.

Validation: the full build, focused regressions, and full CTest pass, with six
tests skipped and two disabled. The earlier URL-library identity mismatch did
not recur. Native linking required execution outside the sandbox.

Constant dependency collection now follows concrete enum payloads through one
scope-tree lookup shared with the existing type-specific lookups. The result
supplies the registered identity, declaration kind, retained syntax, and
definition scope without requiring a resolved type object. Aliases and type
parameters stop the search at their binding; using bindings retain their source
names, file boundaries, and visibility checks. Regressions cover pending enum
payloads, definition-site constants, reserved identities without type objects,
shadowing, aliases, and using bindings. This extends serial dependency
coverage; the immutable contract boundary and module workers remain unfinished.

Immediate and deferred contract resolution now retain original failures by
declaration identity. Completed and failed tasks leave the pending map, and the
source-order queue is consumed while draining. Forward global reads use the same
resolution path; tasks completed as dependencies are skipped by the drain.
Active tasks remain visible for cycle detection. Repeated requests and drains
rethrow retained failures without retrying partially completed work.

Regressions cover immediate failure retention, failure retention after task
removal, and forward global completion before draining. The full build and CTest
suite pass, with six tests skipped and two disabled. Native linking required
execution outside the sandbox. This remains a serial pipeline; the immutable
contract boundary and module workers are unfinished.

Constant dependency collection uses ordinary name lookup in type-parameter
scopes with registered parameter identities. For example, a field of type `T`
in `Box<T>` no longer inherits array dimensions from an unrelated outer class
named `T`. References to separate definitions use those definitions' scopes,
so genuine constant dependencies remain pending.

Declaration preparation records callable defining scopes before signature lookup.
Generic methods inherit their class instance's bindings and bind their own
parameters; cloned interface defaults retain the interface's lexical context.
Missing registration is rejected instead of capturing the requester's scope.
The semantic-analysis README describes scope ownership and deferred use.

Ordinary and generic function lookup and function and method specialization
results now return declaration IDs. Deferred body jobs use the same identities.
Frontend specialization arguments and declaration construction inputs belong to
analysis state; identity recipes remain registry-owned. Callable records own
completed signatures and captures, with only unfinished work retained in
construction data. Contract preparation is independent of body emission and
published-declaration selection. Canonical type storage survives the output
builder, and publication retains an isolated selection of types and declarations.
These ownership changes do not add synchronized interning or parallel publication.

Regression coverage checks parameter shadowing across declaration kinds,
dependencies through separate definitions, distinct class instance bindings,
private-name lookup in interface defaults, and signature lookup from conflicting
requester scopes. Phase 1 remains in progress: immutable contract publication
and concurrent module contexts are unfinished.

Validation: the full build, twelve focused tests, and full CTest suite pass,
with six tests skipped and two disabled. Native linking required execution
outside the sandbox.

### 1. Collect contracts, then resolve their prerequisites

Split the current analyzer's declaration preparation from body analysis. Register
source and imported names, visibility, generic parameters, callable signatures,
nominal shapes, and required layouts. Resolve specialization contracts reached
through top-level signatures, fields, aliases, and other declaration expressions
to a fixed point. Preserve dependency order for top-level constants and layouts.

Do not invoke function, method, or specialized body analysis during initial collection.
Creating a specialization contract reserves its identity and resolves its shape
and signatures; it schedules the body for the module phase. Refactor current
on-demand paths that conflate signature preparation with body construction.

Keep each declaration explicitly pending, resolving, ready, or failed. Record
what prevents a pending declaration from completing instead of disabling early
preparation for the entire input. For example:

```sun
function size() i64 { return 2; }
const count: i64 = size();
var values: array<i32, count> = [10, 20];
```

The signature of `size` and type of `count` are immediately available. The type
of `values` waits for the value of `count`. Analyze `size` during `evaluateConstants`, evaluate `count`, finish the array type, then analyze the remaining bodies.
An ordinary `var count: i64 = size();` with no value-dependent declaration does
not require `size`'s body during preparation.

Prerequisite bodies can discover further constant or layout dependencies. Resolve
these through the same dependency records until no required work remains. Track
active dependencies and report actual cycles, such as a function needing an array
layout whose size requires evaluating that same function. Ordinary recursive
calls consume ready signatures and must remain valid. Preserve definition-site
scope, file-local using statements, visibility, and source locations for every deferred
operation. Do not retry partially analyzed bodies or catch semantic errors as a
scheduling signal. Construct each prerequisite body once and retain it for later
borrow checking, code generation, and debugging.

Initially the driver-controlled `evaluateConstants` phase runs serially before module
workers. Keep function/method body analysis forbidden during initial collection;
the `EvaluateConstants` phase guard permits only the bodies required by pending
declarations. Ordinary runtime
initializers stay with their owning module unless their expression type or value
is genuinely required by another declaration. Preserve the constant evaluator's
purity, supported-expression, and execution-limit rules. Unsupported compile-time
expressions must produce a specific diagnostic, not silently run at startup when
their value is required for a type.

Add a test seam that records any attempted body analysis during initial collection.
Exercise source, imported, and specialized declarations through it. The milestone
is a complete usable top-level contract layer, not merely concurrent traversal
of the current whole-program analyzer.

### 1a. Move module bindings into the registry and preserve lexical fragments

Complete this migration serially before enabling concurrent body analysis:

1. Add explicit module-name registration and lookup to `DeclarationRegistry`,
   keyed by module declaration local ID and source name. Reuse its module
   identity and ownership records. Cover overload sets, aliases, nominal types,
   globals, nested modules, synthetic root bindings, and imported declarations.
   Repeated registration of the same declaration must not duplicate a binding;
   conflicting names retain existing diagnostics. Reservation alone must not
   expose generated or body-local declarations to module lookup.
2. Route module-level name registration and lookup through that index. Remove
   the corresponding authoritative name tables from module scopes once each
   lookup path is migrated; do not keep two independently mutable copies.
   Keep all name lookup traversal in `LexicalScope`. Scopes borrow the session
   registry at construction and access shared module bindings internally; do not
   introduce a separate name resolver or duplicate module name tables.
   Keep parameters and locals in lexical scope tables. Preserve registry copy,
   snapshot, and publication behavior for every index that is retained there.
   Finish nominal lookup by adding non-creating, readiness-aware `TypeRegistry`
   reads and removing concrete nominal view maps from lexical and module storage.
   Identify templates and their binders through canonical declaration records.
   Retain borrowed syntax and definition scopes in declaration-keyed construction
   data.
   Test that lookup of reserved or missing types does not create views or complete
   contracts, that ready lookups reuse the registry's canonical view, and that
   shadowing, visibility, imported types, and specialization lookup are preserved.
3. Preserve a lexical environment for each source file/module fragment through
   parsing, reopening, using-statement binding, and program assembly. Logical modules remain the
   compilation units; preserving fragments must not duplicate their declarations
   or change source ordering. Introduce invisible file/fragment `LexicalScope`
   records linked to registry module local IDs, with existing file-local import
   semantics and no additional namespace or visibility boundary.
4. Bind declaration preparation and bodies to their retained lexical environment.
   Specializations reference the definition environment, including parameter and
   lifetime bindings. Replace active-file import filtering only after equivalent
   lexical lookup is covered. Retain source information for diagnostics and
   dumps. Keep private access based on the module of the analyzed code while
   searching another module's bindings.
5. Establish the shared lexical lookup environments before dispatch and freeze
   their name and using bindings. Retain all scopes in one session-owned tree.
   Synchronize child attachment and child-list snapshots; each new body or
   specialization scope has one constructing task. Keep file/module indexes
   prepared and read-only during body analysis. Traverse scope contents for
   dumps only after joining workers, sorting by stable source/owner identity.
   Split shared session data from task-private construction data before adding
   workers.

The first implementation slice is the serial registry module-binding API and its
registration/lookup callers. Test cross-file private access, file-local import
isolation, nested and reopened fragments, and definition-site specialization
lookup before replacing the current scope representation.

### 2. Implement concurrent registries and specialization coordination

Introduce explicit APIs for `reserve`, `lookup`, `publishContract`, `publishBody`,
and `publishFailure`, plus type interning, contract readiness waits, and pending
body registration. Express readiness explicitly rather than returning an
unfinished object. Preserve existing persistent identity recipes, scope lookup,
and visibility rules.
Workers may add generated or body-local declarations and types through these
APIs; body-local names remain in their owner's scope, not global module lookup.
Track claimed bodies in the requesting task's pending work, separately from
their definition-owner module local IDs. Do not scan or copy the entire
declaration registry to discover work. Use targeted indexes for lookup. Any
necessary whole-registry traversal must exclude concurrent
insertion or use a snapshot created under synchronization.

Build on `GenericSpecializer`'s existing distinction between preparing signatures
and queuing bodies for `analyzeQueuedSpecializations()`. Keep the body analyzer
recursive and synchronous. Separate the shared request table from private construction
contexts; the service is not one thread or a global lock around all specialization.

Canonical requests include the existing origin, enclosing instance, type arguments,
and variadic arguments. Failed entries rethrow their recorded failure, including
failures that occurred after contract publication. A request follows these rules:

1. If its contract is ready, return the canonical declaration local ID without
   waiting for its body. If the caller needs an unclaimed body, atomically assign
   that body to the requesting task before returning. If another task already
   owns the body, or its analysis is complete, reuse the contract without
   waiting for, taking over, or repeating that analysis.
2. If absent, atomically reserve the entry and become its construction owner.
   Prepare the contract on this same thread in a private context using the
   template's definition-site scope. Release registry locks before construction.
3. Record the requesting task's responsibility for any required body exactly
   once, then publish the completed immutable contract. Check the body in a
   private specialization context after contract preparation has finished, or
   defer it within that task until a safe analysis boundary. During serial
   declaration collection, record required body work without checking it.
4. If another thread owns construction, wait for that entry to become ready or
   failed, releasing locks while waiting. Publication/failure/cancellation wakes
   all waiters. After publication, apply the ready-contract rule above; waiting
   does not give the requester responsibility for an already claimed body.
   Never queue contract preparation behind potentially blocked callers.

Track active contract-construction dependencies, including same-thread recursion
and cross-thread waits. A legal recursive reference can use a reserved identity
where a complete layout is not required; it must not wait on itself. When a
complete contract is required, detect dependency cycles before waiting and preserve
existing cycle diagnostics. Do not expose partial records or reject legal
recursive references solely because another thread owns them. Body-dependent
contracts use the driver prerequisite policy above, never this blocking path.

Nested contract requests execute synchronously under the same rules. Each owns
its temporary syntax and scope state. Mutually recursive calls in specialized
bodies use already-published callable contracts; no caller waits for a callee's
body to finish. Measure cross-thread publication waits before adding more complex
suspension or work-stealing behavior.

Assign source specializations to their generic origin's logical module, regardless
of which caller first requests them. For imported generic origins, create a
synthetic specialization module per imported module identity in this compilation.
Generated methods, lambdas, and cleanup helpers follow their owning declaration.
The specializer records definition ownership and body-analysis responsibility
separately. The requesting task checks each claimed body; its worker assignment
never determines the module that owns the generated definition. The session
accepts immutable body results under that module until discovery closure, then
freezes its definition set. No handoff to that module's analysis task is needed.

A reservation loser reuses the canonical entry and does not start duplicate
contract construction or enqueue another body. Type interning likewise discards
unneeded private candidates. Test publication failure, repeated requests, recursive
requests, and concurrent container growth before enabling module workers.

### 3. Compile module bodies with isolated worker state

Dispatch logical modules after top-level contract preparation. Each task reads
published contracts and builds owned semantic bodies without mutating another
task's syntax, scope bindings, type descriptions, or body records. Newly discovered
specializations are requests to the shared service, not direct calls into another
worker's analyzer. Buffer diagnostics and report them in stable source order.

Build on the registry binding and lexical-fragment migration. Scope entry/exit
changes only the task context. Each new body scope has one writer and is
retained beneath its lexical parent through synchronized child attachment in
the session tree. Module lookup reads registry bindings; using bindings come
from the prepared lexical environment. Specialization scopes attach beneath
their definition environment while their requesting task alone constructs them.
Dump the retained tree after workers join, associating specialization scopes
with their definition-owner module.

Replace the downstream assumption that every consumer needs a complete, immutable
whole-program `SemanticUnit`. Add an immutable module-body view referencing the
session's published contracts; codegen and borrow checking may only request ready
records. Keep the existing whole-unit adapter for legacy/compiler-tooling paths
until separately migrated. This requires changes to builders and consumers, not
concurrent writes into today's `SemanticUnitBuilder`.

Run borrow checking on completed bodies with private loan/move state and coverage
sets. Preserve declaration, initializer, target-assertion, and nested callable
checks. Before native emission, combine coverage and validate that every semantic
operation is accounted for. Publish immutable global initialization summaries,
then resolve program-wide ordering and cycle checks without changing existing
startup/destruction behavior. Any semantic or borrow failure prevents emission.

Keep parsing serial initially: it is only about 0.14 s of the baseline. Parallel
parsing is an optional later optimization with independent parsers and ordered
program assembly, not a prerequisite for module compilation.

### 4. Emit one LLVM module per Sun module

Give each native task a private LLVM context, module, type resolver, function
registry, debug metadata, and target state. Construct these lazily within the
memory budget. Emit only the logical module's definitions and declarations for
referenced definitions owned elsewhere. Types and declaration contracts may be
shared read-only; LLVM objects may not.

Define ownership for globals, aliases, vtables, constants, specializations,
initializers, and generated helpers before emission. Preserve distinct addresses
for distinct constants and globals. Put program-wide startup/shutdown orchestration,
entry wrappers, and exactly-once exception storage in the support module. Emit
module initialization helpers separately and invoke them in the validated global
order, including any finer-grained ordering required by existing semantics.

Feed these LLVM modules directly to the native backend. Do not merge application
IR into one large LLVM module, clone it per partition, or split it by instruction
count. Keep legacy partitioning only in the reference path. While the new mode
is experimental, reject an explicitly supplied `--partition-size` together with
`--parallel-modules`; the implicit legacy default does not apply to module mode.
Document this distinction in CLI help and timing metadata.

Resolve required Moon definitions once with existing reachability and symbol
rules, preserving entry points, exports, initialization, vtables, address-taken
functions, foreign references, and exception helpers. Stage immutable metadata
and bitcode buffers rather than concurrently mutating `LibraryCache` or
`MoonReader`. Use imported module boundaries where the artifact retains them;
otherwise keep its available bitcode module as a separate backend input without
inventing or requiring a new Moon format. Measure imported-unit costs separately.

Retain ThinLTO for optimized builds: summarize each LLVM module once, construct
the global index/import plan, then optimize and emit each module on the shared
pool. This creates a required barrier for cross-module optimization; it does not
require shared mutable LLVM modules. O0 omits ThinLTO. Keep serialization and
summary work explicit, and do not assume eliminating partition cloning removes
the measured ThinLTO planning cost.

Keep source indexing, unwind metadata, native archives, and target flags correct
for every object. Link once after all module tasks and global checks succeed.
Clean partial outputs on failure and publish the executable atomically. Version
the artifact cache policy for this new compilation strategy; worker count stays
out of cache identity. Persistent incremental module caching remains follow-up
work, not an implied benefit already delivered by separate compilation.

### 5. Instrument, integrate, and choose the default from evidence

Implement driver/pool timing with the initial worker infrastructure, before
performance comparisons. Propagate `TimingBinding` and record logical module
identity, requested/effective workers, queue delay, contract publication waits,
inline contract preparation, body analysis, specialization work per task,
registry contention, worker idle time, completion barriers, borrow checking, IR emission,
summary/import planning, and object emission.
Preserve aggregate stage labels and version metadata if needed. Record critical
path, total CPU work, memory, object counts, and module size distribution.

Keep the original path as the reference and introduce `--parallel-modules`, off
by default during development. `--jobs 1` must exercise the new module pipeline
serially. Initially support native executables; keep Moon serialization, JIT,
editor analysis, debug emission, and other output modes on existing paths until
explicitly covered. Reject an explicitly requested unsupported experimental mode
with a useful diagnostic. No language-level module interface change is required.

Update CLI help, build-system documentation, driver and semantic ownership
contracts, and benchmark metadata/readers. Benchmark results must label legacy
instruction partitions versus Sun module units; do not silently compare them as
identical partition layouts. Promote the new mode only after concrete and generic
module compilation and the validation gates pass. Changes to package scheduling,
distributed compilation, LLVM pass tuning, and module grouping/splitting are
separate proposals driven by later measurements.

## Validation and acceptance

### Correctness

Add focused coverage alongside the existing module, semantic-unit, borrow-checker,
native-compilation, and Moon/ABI suites. Each test should prove one behavior:

- Reopened and nested modules across files, file-local using statements, root declarations,
  forward references, mutual calls, and actual type/constant dependency cycles.
- Inner-module lookup of outer types while the outer module's body task is
  unfinished, preserving private-name access rules, shadowing, and per-file using bindings.
- Registry module-binding lookup with overloads, repeated registrations,
  conflicting names, import reuse, and isolated copies/snapshots. Generated
  declaration reservation must not create source-visible module names.
- Private names shared across files in one module, while file-local using bindings
  remain isolated. Preserve same-file reopened-fragment import extent and
  source order when retaining fragments through AST merging.
- Private scope ownership and independent `currentScope_` values, including
  specialization contexts on a different worker from their defining module,
  with no concurrent context use or mutation of shared lexical environments.
  Qualified/imported lookup must retain the starting module's access rights.
- Frozen scopes reject binding, import, and child mutations. Read-only navigation
  never creates file fragments or parameter scopes. Private body and specialization
  construction leaves the defining scope's child collection unchanged.
- Borrowed definition scopes survive task completion until all dependent work
  finishes. Late local template environments are frozen before cross-task use.
- Deterministic combined scope dumps after workers join, covering nested and
  reopened modules, specialization contexts, and links without duplicate nodes.
- Failed/cancelled analysis dumps that mark incomplete or unstarted work and keep
  source/scope references alive until rendering finishes.
- No body analysis during top-level preparation, including specializations in
  signatures and fields; pending contracts use an explicit `evaluateConstants` phase.
  Ordinary initializer calls do not trigger prerequisite body checks.
- Cached specialization contracts return without waiting for bodies; new contracts
  are prepared inline and required bodies are checked by the requesting task,
  including `--jobs 1`. A worker requesting B's specialization can complete it
  while B's ordinary body task is unfinished, without touching B's private context.
- Competing requests claim a required body exactly once, including a body first
  prepared during serial collection or an imported body first needed later.
  Recursive requests reuse contracts without duplicate body analysis.
- The A/B/C case: B prepares A's type specialization while A is still compiling;
  C requests it both before and after contract publication. C reuses the same
  declaration local ID and contracts, with one body analysis by B. Keep B's
  body checking unfinished while verifying that C's ready-contract lookup returns.
- Recursive and imported generics, nested lambdas, generated methods, and
  deterministic persistent IDs regardless of which requester wins reservation.
- Cross-thread publication waits, same-thread recursion, actual contract cycles,
  and failure/cancellation wakeups without registry locks held while waiting.
- Driver completion accounting with late body claims and nested discoveries,
  with one responsible analysis task and one definition-owner module per body.
  A body failure after contract publication cancels the build and prevents emission.
- Concurrent registry growth, canonical type interning, contract visibility,
  publication failures waking dependents, and no observation of partial records.
- Late specialization requests targeting an otherwise completed module; freeze
  and emission occur only after discovery closure, with one definition per owner.
- One LLVM module/object per logical source module, reopened fragments sharing
  one owner, nested modules remaining distinct, and explicit support/import units.
- Cross-module moves, loans, destructors, throwing calls, initializer ordering,
  orphan semantic operations, and errors in more than one worker.
- Imported globals, aliases, vtables, distinct constant addresses, native archives,
  exception identity, stack traces, and exactly-once runtime storage definitions.
- Identical diagnostics and normalized semantic output at 1, 2, 4, and 8 workers;
  identical artifacts across worker counts under the same module strategy.
  Legacy partitions versus Sun modules need ABI/runtime equivalence, not
  identical bytes.
- Cancellation, failed tasks, partial output cleanup, bounded-memory scheduling,
  one worker, more requested workers than tasks, and concurrent specialization
  requests without deadlock. Use ThreadSanitizer for isolated frontend/worker-pool
  tests where supported and repeated shuffled scheduling for determinism checks.

Run the relevant existing tests before broad validation. Build and run CTest
from the Sun repository root according to `AGENTS.md`, using at most half the
available cores. Do not run an unfiltered `sun_tests` directly. This plan itself
only changes documentation and does not require a compiler rebuild.

### Performance

Rebuild a matching compiler and standard library, then finish all compiler builds
and tests before timing. Retain fixed generated inputs and library artifacts.
Compare legacy versus new mode at 1, 2, 4, and 8 workers with fixed affinity, at
O0 and the normal optimized profile. Keep the legacy partition budget fixed and
the new mode at one unit per logical module. Report both unit counts: this
changes optimization boundaries as well as scheduling. Within the new mode,
worker-count comparisons must use exactly the same module layout. Alternate mode
order between rounds; collect one preparation build plus five measured builds for
acceptance. Use one sample and small fixtures during development, reserving the
full 288-build cross-language suite for milestones.

Report elapsed medians/ranges, CPU time, peak memory, semantic task counts,
effective workers, serial contract work, specialization requests/deduplication,
registry contention, contract publication waits, worker idle time, pending
declaration and prerequisite body counts, native-unit counts, preparation time,
executable size, and runtime checks. Include a large module, many tiny modules,
and skewed module sizes to expose the limits of module-level concurrency.
Include small programs, `sun_ui`, `sun_plot`, and the benchmark runner as
real-program checks. For the scope migration, measure many reopened fragments
and many file-local using bindings: count scope allocations, retained memory,
and lookup time. Check that fragments do not copy module declaration tables or
repeatedly search the same module through different lookup paths. Measure
sustained runtime workloads as well as tiny generated checksum programs.

Use these initial engineering gates for promotion to the default; they are
targets to validate, not predictions:

- At least 20% lower eight-worker total time for both optimized baseline and
  optimized generics against a freshly measured legacy build on the same host.
- No repeatable regression above 5% for one-worker or small-program compilation;
  retain serial task execution for workloads where dispatch overhead dominates.
- No peak-memory growth above 25% at the same worker limit, and no executable-size
  growth above 5%, without a separately documented and approved tradeoff.
- No repeatable sustained-runtime regression above 3%; investigate differences
  with additional samples before accepting a changed optimization scope.
- No correctness, ABI, diagnostic determinism, or artifact-determinism failures.

If the timing range overlaps a proposed gain or regression, collect more samples
on an otherwise idle machine. Do not install performance thresholds on variable
hosted CI runners. CI should test correctness at available worker counts and
record them; an eight-worker performance claim requires eight available CPUs.

Deliver each numbered phase as reviewable changes with before/after evidence.
Revisit priorities after the first semantic substage profile: a large serial
import/contract cost needs its own reduction and cannot be fixed merely by
adding body workers. The final deliverable is faster measured module compilation,
not a larger thread count or an unverified claim of eightfold scaling.

### Callable construction ownership migration

Borrowed syntax and defining scopes now live in
`AnalysisState::declarations`, keyed by reserved declaration ID, for all
declaration kinds. Prototype facts, generic lookup entries, and deferred
declaration tasks no longer retain separate defining scopes. Class and interface
preparation use those common entries. Class shape preparation and its
retained failure state also live in module analysis state, outside the registry.
Generated origins, roles, slots, and source kinds have separate registry identity
metadata, which remains available in published units after frontend destruction.

The callable record refactor is implemented: frontend specialization arguments
live in the session's specializer, canonical callable records own completed
signatures and captures, and lookup and deferred bodies carry declaration local
IDs. Unfinished callable inputs remain in construction data until preparation
completes. The duplicate signature containers have been removed.

Callable signature lookup and construction access now use the existing
`isDeclarationDeclared()` predicate before reading a completed signature. Failed
declarations are rejected even when they retain a previously prepared type.
Dependent template inputs still use the frontend construction path. The existing
failed-body regression checks both signature access paths; a separate test
preserves signature access during body construction.

This remains serial preparation. Separating immutable declarations from mutable
body records, synchronized publication, and module workers remain outstanding.

Validation: the full build, five focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Building and native test execution
used access outside the sandbox.

Prepared callable records now retain their qualified source name, visibility,
and forward-declaration status. Completed signature lookup reads these facts
and receiver presence from the canonical record without consulting callable
syntax or construction entries. Functions, methods, lambdas, and intrinsics
populate the name during preparation; dependent templates retain their existing
frontend input path. A regression removes a module function's construction entry
and verifies that its public forward contract remains usable.

This completes another part of the serial contract boundary. Callable bodies
still share declaration records with contracts; separating that mutable storage,
synchronized publication, and module workers remain outstanding.

Validation: the full build, four focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Building and native test execution
used access outside the sandbox.

### Separate method receivers from explicit parameters

Callable records retain the receiver as a separate declaration local ID, and
resolved function types retain its type separately. Parameter and lifetime lists
contain only explicit parameters, including expanded variadic arguments. Prepared
queries use these records without retained syntax; fixed parameters and empty or
nonempty packs keep their existing meaning. Receiver lookup reads the canonical
record rather than a separate construction map.

Signature queries, constructors, interface matching, bound methods, borrow
checking, Moon export, and tooling use this representation. Resolved calls still
store operands in evaluation order, with the direct method receiver first. LLVM
lowering preserves the method ABI, debug parameter numbering, and persistent
function type identity encoding.

Regression coverage checks syntax-independent queries, receiver separation,
constructor and iterator publication, and empty and nonempty variadic packs.
Synchronized publication and module workers remain outstanding.

Validation: the full build, focused regressions, and full CTest suite pass after
cleanup, with six tests skipped and two disabled. Native builds and tests used
access outside the sandbox.

### Separate callable bodies from declaration contracts

Function and lambda records no longer retain executable body roots. The semantic
unit owns a separate table keyed by declaration local ID; body construction
stores roots there after completing the declaration. Borrow checking, ownership
effects, publication validation, and LLVM emission read this table. Interrupted
analysis snapshots expose completed callable roots while hiding unfinished work.
Cloning a declaration contract no longer carries an executable root with it.

Regression coverage checks body lookup, imported bodyless contracts, invalid
lookup identities, and retained snapshot bodies. Existing prerequisite and
specialization tests query the separate storage before ordinary body analysis.
Executable declarations still require valid bodies at publication.

This advances the serial contract boundary. Global initializer storage, mutable
contract completion, synchronized publication, and module workers remain
outstanding.

Review cleanup makes completion inputs read-only, reuses body lookups, and
validates each body root once. The existing recursive-function regression also
covers builder lookup and signature preservation, replacing the redundant
standalone storage test.

Validation: the full build, seven focused checks, and full CTest suite pass after
cleanup, with six tests skipped and two disabled. The build and native tests used
access outside the sandbox.

### Separate global initializers from declaration contracts

Variable records no longer retain executable initializer roots. The semantic
unit stores checked global roots in a separate table keyed by declaration local
ID, including roots later folded by constant evaluation. Borrow checking and
publication validation read this storage; startup ordering and constant results
retain their existing representation. Builder and snapshot queries expose roots
without putting executable operations back into cloned variable contracts.

Regression coverage checks retained roots, contract clones without initializers,
invalid lookup identities, interrupted snapshots, and collection before initializer
analysis. This completes the executable-root separation for callable and variable
contracts. Mutable contract completion, synchronized publication, and module
workers remain outstanding.

Publication validation now follows named phases and delegates operation checks
to helpers for each node kind. Variable completion reads its contract without
an extra copy, and validation reuses declaration identities and class records.
The existing initializer-storage test also checks cloned contracts, replacing
the redundant standalone cloning test. Builder methods document all parameters
and return values.

Validation: the full build, nine focused initializer and publication checks,
and full CTest suite pass after cleanup, with six tests skipped and two disabled.
Builds and native tests used access outside the sandbox.

### Select readiness for declaration reads

The registry exposes one `getDeclarationRecord` API with a
`DeclarationState` argument defaulting to `Registered`. This permits metadata
inspection, including unfinished or failed records. `Declared` accepts declared,
defining, or defined records; `Defined` requires a completed definition. Both
reject failures, and other state requirements are invalid. `getDeclaredRecord` and `getDefinedRecord`
provide shorthand access through the same check. Callers preserve their previous
readiness requirements: callable signature queries use declared records, while
downstream consumers require defined records. The old `getDeclarationContract`
and `get` entry points have been removed.
Dependent template inputs still use their frontend construction data.

Regression coverage exercises readiness transitions, metadata access after
failure, invalid requirements, identity and kind checks, and rejection after a
prepared callable's body fails. This remains a serial access boundary. Mutable
contract completion, synchronized publication, and module workers remain
outstanding.

Validation after review cleanup: the full build, nine focused readiness and
signature tests, and full CTest suite pass, with six tests skipped and two disabled. The build and
native tests used access outside the sandbox.

### Preserve canonical type references during registry growth

Canonical type records now use storage that preserves references when later
contracts reserve or intern more types. Type local IDs and structural interning
retain their existing behavior; published selections and snapshots still copy
their records into isolated storage. The registry and storage guides document
this reference lifetime.

A regression retains an integer contract while interning array types, then
checks its address, contents, persistent ID, and canonical identity. It fails
with the original vector storage because growth relocates the retained record.

This prepares the shared contract boundary but does not synchronize access.
Type completion and persistent ID assignment remain serial; immutable contract
publication, synchronized registries, and module workers remain outstanding.

Validation: the full build, seven focused checks, and full CTest suite pass,
with six tests skipped and two disabled. The regression was also run against
the original storage and failed as expected. Native builds and full CTest used
access outside the sandbox after sandboxed linking failed with `Bad system call`.

### Unify canonical type storage and registration

`TypeRegistry` now owns canonical records, reservation and completion state,
structural interning, persistent type ID derivation, and frontend nominal views.
The separate `TypeTable` is removed. Frontend and published consumers share the
`getTypeRecord` API; completed reads reject unfinished and failed reservations.
The builder delegates type construction to the registry and retains coordination
for identity dependencies involving declaration specializations.

Published units and interrupted snapshots copy the registry's records and
readiness, bind the copy to their own declarations, and omit frontend caches.
Replacing a builder preserves the session's actual type readiness. Clearing
frontend views leaves canonical contracts intact. The stable storage guarantee
from the preceding change is preserved.

Regressions exercise registry use without a builder, delayed structural identity
completion, readiness and failed retries, independent registry copies, and failed
types across builder replacement. This remains serial; synchronized publication
and module workers are still outstanding.

Validation: the full build, twelve focused checks, and full CTest suite pass,
with six tests skipped and two disabled. The focused checks include a late
structural type ID unblocking a declaration specialization. Identity propagation
stops at already resolved types, avoiding repeated derivation during library
construction. Builds and native tests used access outside the sandbox.


Review cleanup removes the builder's redundant type-ID derivation wrapper and
constructs its selected registry directly, without allocating a temporary one.
Persistent-ID propagation no longer returns an unused change flag. Type identity
helpers use descriptive names, and the construction-state documentation explains
its distinction from declaration readiness.

The registry ownership and stable-reference tests are combined into one direct
registry test. The existing display-name interning test retains alias coverage;
separate failure, copy isolation, builder replacement, and cross-registry
specialization tests retain their distinct cases.

Validation after cleanup: the full build, twelve focused checks, and full CTest
suite pass, with six tests skipped and two disabled. Builds and native tests
used access outside the sandbox.

### Index completed type contracts

`TypeRegistry` indexes completed nominal types by declaration local ID and
structural types by description hash. `findType` reads these indexes without
allocating a reservation; interning and publication validation reuse it instead
of scanning all prior records. Full equality resolves structural hash collisions,
including type local IDs from different programs with the same slot index.
Names and persistent IDs do not affect lookup.

Completion rejects duplicate types before modifying a reservation or its
references. Interning reuses existing local IDs and rejects conflicting nominal
layout or member descriptions. Publication retains a defensive uniqueness check.
Unfinished and failed reservations stay outside the indexes. Registry copies own
independent indexes and exclude unselected types from lookup.

Regressions cover collisions, duplicate rejection without redirecting existing
references, delayed identity completion, copy isolation, published selections,
and nominal identity and contract conflicts. The builder regression covers
structural duplicate rejection and recovery; the existing metadata test covers
both display names and supplied persistent IDs.

This removes repeated full-table searches but does not establish an end-to-end
compilation speedup. Immutable declaration contracts, synchronized publication,
and module workers remain outstanding.

Validation after review cleanup: the full build, fifteen focused checks, and
full CTest pass, with six tests skipped and two disabled. Builds and full CTest
used access outside the sandbox.

### Index retained specialization instances

`GenericSpecializer` now indexes retained syntax by its template declaration local
ID. Class and function instance queries visit only that template's instances,
instead of scanning every specialization. Index updates and snapshot queries use
the existing service lock. Reservations without syntax remain absent from the
results; repeated requests reuse the same entry, and failed bodies retain their
syntax for diagnostics. Results preserve declaration local ID ordering.

Regression coverage checks template and syntax-kind filtering, reservations,
independent snapshots, separate generic method owners, generated interface
defaults, and retained syntax after body failure. This advances targeted lookup;
requesting-task body responsibility, immutable contract publication, concurrent
registries, and module workers remain outstanding. No end-to-end speedup has
been measured for this change.

Validation: the full build, six focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Native builds and full CTest used
access outside the sandbox after sandboxed linking failed with `Bad system call`.

Review cleanup shares the indexed traversal and syntax filtering between class
and function queries. The focused index test omits duplicate class construction,
request reuse, and body-deferral checks already covered by existing tests.

### Queue specializations by logical module

`GenericSpecializer` registers each deferred body once under its declaration's
module local ID. Queues hold only declaration local IDs; `SpecializationEntry`
retains syntax, preparation state, failure, and deferred receiver and scheduling
data. Analysis selects one module or all modules, preserving queue order and
leaving other owners' work queued. Queue selection is separate from body analysis.
Claiming or discarding work releases its retained receiver context; failure
clears every queue and preserves the original exception for subsequent requests.

Regression coverage checks cross-module discovery and recursion, repeated module
drains, independent snapshots, reopened fragments, nested modules, root work,
and failure ordering across modules. Existing checks cover classes, methods,
constructors, and imported bodies.

Analysis remains serial under the service lock. Imported specializations retain
their recorded module. These queues implement serial staging; the target policy
assigns required bodies to requesting tasks rather than defining-module workers.
Synthetic imported owners, private construction contexts, concurrent publication,
and module workers remain outstanding. Queue emptiness alone is not a concurrent completion barrier.
No end-to-end speedup has been measured for this change.

### Reserve specialization identities before contract preparation

Nominal specialization requests reserve or reuse a declaration local ID before
argument validation, constraint resolution, and contract preparation. They
inspect that entry's state instead of performing a separate initial lookup.
Class, interface, and enum views exist before constraints can make recursive
requests. Generic methods also reserve before argument-count validation;
function requests already did so. Abstract callable requests and missing
variadic argument packs remain deferred.

Constraint failures retain the reserved request and original diagnostic.
Regressions exercise the same type-resolution request for class, interface,
and enum declarations, checking reservation and failed retries. Existing
recursive-type tests check reuse of the original declaration local ID.

Validation after review cleanup: the full build, ten focused checks, and full
CTest suite pass, with six tests skipped and two disabled. Builds and full CTest
used access outside the sandbox; focused semantic checks passed inside it.

### Own specialization queues while draining

The serial specialization drain takes ownership of the selected pending queues.
New requests enter fresh pending queues; the drain takes those queues in turn
until no selected body is eligible. Unused imported bodies return to pending
work, ahead of newer requests, so later references can make them eligible.
Registration order selects work across modules. Body analysis enters the
definition's scope and restores the caller's context. Failure releases receiver
contexts and retains the original exception for both owned and pending work.

The cross-module failure regression also checks work discovered during the
drain, covering both owned and pending queues. Existing checks cover recursive
discovery, module selection, reopened modules, and imported bodies. Analysis
remains under the service lock; driver dispatch, private contexts, immutable
contract publication, concurrent registries, and module workers remain
outstanding. Queue emptiness is not a concurrent completion
barrier. No end-to-end speedup has been measured.

Validation after review cleanup: the full build, eight focused checks, and
full CTest suite pass, with six tests skipped and two disabled. Focused checks
passed inside the sandbox; the build and full suite used access outside it for
native linking.

### Expose bounded specialization body batches

`analyzeQueuedSpecializationBatch()` checks the selected module's pending bodies,
or all pending modules, and reports how many specializations it processed.
Newly discovered bodies stay queued for the next call, including discoveries in
the same module. The existing serial drain repeats this operation until no
selected work is eligible. Unused imported bodies return to pending work in their
original order.
Failure discards both owned and pending queues and retains the original error.

Regression coverage checks same-module discovery across batches, recursive
contract reuse, failure deferred to the discovered body's batch, module selection,
and failures affecting both owned and newly pending work. A zero result means no
selected work was eligible; it is not a session completion barrier.

This provides a bounded serial drain. Under the revised scheduling policy,
specialization bodies will remain the requesting task's responsibility rather
than becoming driver-dispatched owner-module batches. Analysis still uses the
service lock and shared frontend state. Private construction contexts,
concurrent publication, and module workers remain outstanding. No end-to-end
speedup has been measured.

Review cleanup names the owned queues `currentBatch` and the waiting work
`pendingSpecializations_`. The discovery regression uses two mutually recursive
functions; the separate failure regression checks deferred diagnostics. Both
inspect existing instances without creating the work they expect to find.

Validation after cleanup: the full build, eight focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Focused checks passed inside the
sandbox; the build and full suite used access outside it for compiler-cache
writes and native linking and execution.

### Retain specialization body responsibility with the requester

`SpecializationEntry` now records the requesting analysis context responsible
for a queued body, independently of its definition-owner module. Later requests
reuse the canonical specialization without taking over its body. A drain selects
only that analyzer's bodies or eligible unclaimed bodies; new discoveries retain
the same requesting context. Declaration collection and unused imported contracts
leave bodies unclaimed until needed. Existing serial module filters remain
available without determining which analyzer may check a claimed body.

Additional analyzers in a session reuse its intrinsic declaration local IDs
instead of registering replacements. Regressions use separate requesting
analyzers to check A's type specialization prepared by B and reused by C,
collection-time claims, nested discovery, generated interface defaults, and
shared failures after contract reuse. Reusing an interface also claims eligible
default bodies and rethrows any retained failure from those bodies.

This implements requester responsibility in the existing serial service. The
service lock still covers contract preparation and body analysis; these tests do
not establish that C can read a contract concurrently with B's body checking.
Private specialization contexts, synchronized publication, and module workers
remain outstanding. Contexts and defining scopes must outlive their queued work.

Review cleanup shares intrinsic name binding and queue claiming paths. Cached
requests claim bodies after selecting their contracts. The existing recursive
batch regression also covers collection-time claims, replacing the separate
case while preserving checks for deferred discovery and requester ownership.

Validation after cleanup: the full build, eight focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Focused checks passed inside the
sandbox; the build and full suite used access outside it for native linking
and execution. Compiler caching was disabled for the build.


### Resolve lifetime parameters through lexical scopes

Lifetime names now bind to declaration local IDs in retained declaration parameter
scopes. Annotation validation and semantic construction both use scope-parent
lookup. Signatures and bodies enter the declaration's parameter environment;
nested lambdas can retain an enclosing lifetime in their published contracts.
The context-wide lifetime-name list, receiver-permission flag, push/pop guard,
and specialization drain's ownership-chain reconstruction are removed.

Class and interface members receive an implicit receiver lifetime binding named
`this`. A nested lambda inherits that binding, while a free function requested
from a method does not. Receiver and anonymous lifetimes keep their special
rules, and lifetime binders retain existing duplicate and enclosing-name
rejection. Naming a receiver lifetime does not capture the receiver value.

Nominal specializations register lifetime declaration local IDs before preparing
member signatures and scopes. Member lookups therefore select the instance's
binders rather than the template's. Interface publication reuses those registered
binders instead of allocating them after member preparation. Canonical type and
specialization identity continue to exclude lifetime names.

The investigation's nested-lambda example now emits LLVM successfully. Regression
coverage checks the published enclosing binder local ID, lexical receiver lookup,
sibling isolation, enclosing-name rejection, specialization ownership, and scope
restoration after failures. Earlier deferred-body lifetime tests now exercise
lexical scopes instead of the removed context-wide list.

This completes the lifetime lookup migration in the serial frontend. Retained
parameter scopes still belong to the existing scope tree. Private specialization
contexts, immutable contract publication, synchronized registries, and concurrent
module workers remain outstanding.

Validation: the full build, focused lifetime checks, and full CTest suite
pass, with six tests skipped and two disabled. Existing generic-method scope
and declaration-identity regressions also pass. Focused checks ran inside the
sandbox; the full build and suite used access outside it for native linking
and execution. Compiler caching was disabled for the build.

### Pass the requesting context to scope lookup

Scope lookup and context-dependent registration now receive an explicit
`AccessContext`. Shared scope records no longer retain an analyzer pointer.
Visibility checks, file-local using selection, callable reads, and diagnostics
therefore use the requesting analyzer even when it enters a scope registered by
another analyzer. Lookup helpers preserve that context while traversing lexical
parents, using bindings, and qualified module names.

Regression coverage uses separate analyzers over shared bindings to check
private access in both directions, different source files in one reopened module,
and a deferred specialization body calling a private definition-site helper.
Existing variable-registration tests now supply registered declaration local IDs
and an explicit context rather than relying on unfiltered standalone scopes.

This removes the scope tree's implicit access-context dependency. Scope ownership
and specialization construction remain serial and shared; private specialization
contexts, immutable contract publication, synchronized registries, and module
workers remain outstanding. No end-to-end speedup has been measured.

Validation: the full build, eight focused checks, and full CTest suite pass,
with six tests skipped and two disabled. Focused checks ran inside the sandbox;
the build and full suite used access outside it for native linking and execution.
Compiler caching was disabled for the build.


### Registry-owned module bindings and scope-owned lookup

`DeclarationRegistry` owns explicit bindings from module local ID and source
name to declaration local IDs, preserving candidate order for overloads.
Registration validates identities and ownership, ignores repeated registration
of the same local ID, and leaves language-specific collision checks to scopes.
Reserving a declaration does not bind its name. Distinct parents keep `a.b` and
`c.b` separate; an absent module local ID selects the source root.

Every scope borrows its session registry through a required constructor reference.
The registry must outlive the scope tree. Nominal and alias registration and
lookup use that reference internally. Parent and import traversal, candidate
selection, shadowing, and visibility remain in `LexicalScope`. Requesting access
context and retained analysis facts stay explicit where needed.

Module and root nominal and alias bindings use the registry; lexical names stay
in scope-owned maps. Prepared targets for named and unnamed `declare` requests
live in `AnalysisState`, keyed by declaration local ID. Separate analyzers
reuse these targets; pending aliases resolve in their definition scope with
forward-reference and cycle diagnostics. Preparation also constructs the semantic
record when a builder reuses a target prepared before construction was enabled.
Scope HTML derives alias entries from prepared targets and definition scopes.

Published units and interrupted snapshots copy only bindings whose module and
member records are retained. Tests cover explicit registration, candidate order,
invalid identities and ownership, nested module identity, shared nominal and
alias lookup, collisions, local alias shadowing, publication isolation, and scope
dumps. The shared alias test covers pending-to-prepared identity preservation
without manually populating the prepared-target cache.

Callable and global bindings, module scope navigation, task-private construction
state, and concurrent workers remain outstanding.
Candidate lookup still returns an independent list. Registry borrowing does not
provide synchronization, and no compilation speedup has been measured.

Validation after cleanup: the full build, 23 focused checks, and full CTest suite
pass, with six tests skipped and two disabled. Build and execution checks used
access outside the sandbox for native linking and execution; compiler caching
was disabled.


### Retain lexical module fragments and derive variable access from lexical origin

Each source file now owns an invisible `FileScope`, with module fragments below
it. There is no shared module scope. Fragments of the same module share a local
ID and borrow registry-owned analysis-time symbol tables for functions, globals,
and nominal type views. These frontend tables are not published declaration
records and are excluded from semantic-unit copies. Using bindings, parent links, and
lexical children belong exclusively to their fragment. Same-file reopened
modules reuse the file's fragment, retaining existing import extent.

Declaration preparation retains the defining fragment. Function, class, block,
and parameter scopes preserve that environment through parent links; partial
class members retain their source file without losing enclosing type parameters.
Module navigation uses registry identities, including the parent module local
ID, so `a.b` and `c.b` remain different modules. Imported module aliases bind
the target local ID under their source spelling without changing its canonical
owner, including when a nested module is imported into a different namespace.

Variable lookup accepts a name and optional diagnostic location, without
`AccessContext`. It derives the requesting module from its lexical origin and
keeps it while traversing using bindings and qualified names. The context
wrapper only supplies the diagnostic location. `currentScope()`
exposes the active lexical scope directly; source-file guards select fragments
on namespace entry, and ordinary exit follows the lexical parent. Callable and
type APIs retain their existing context-based contract services.

File nodes do not affect qualified names or module privacy. Literal generated
variadic names such as `args.0` remain lexical bindings. Focused regressions
cover separate file using bindings, renamed variable using bindings, retained
function environments, private variables shared across files, and denial from
an unrelated module. The debug scope tree displays file nodes and aliases at
their definition sites.

This remains serial: creating fragments and mutating registry-owned frontend
views must finish before concurrent readers are introduced. Task-private
construction state and worker scheduling remain outstanding.

Validation: the full build and complete CTest suite pass after this migration
(zero failures, six skipped tests, two disabled tests). Regression coverage
includes conflicting using bindings in primary and partial-class files,
imported module aliases that change namespace depth, cross-file private access,
and independent module fragment parents and using bindings. Parallel execution
remains unimplemented; this validation establishes serial behavior, not a
compilation speedup.

### Retain lexical access origins for callable and type lookup

Callable and type lookup visibility filters now retain the module local ID of
their starting lexical scope. Traversing using bindings, overload candidates,
or qualified names does not replace that origin with the supplied analyzer's
active module. `AccessContext` still supplies callable contracts, syntax, and
diagnostic locations. The filter requires an explicit origin; the former
context-only constructor and unused module/file access methods on
`AccessContext` are removed. `AnalysisContext` retains its module and file
queries for other analysis work.

Renamed callable using bindings now resolve overloads using the binding's
source name, including the alternative-argument matching pass. Separate
retained file fragments continue to select their own using bindings even while
a different file is active.

Regressions exercise a retained fragment with an unrelated active context and
an unrelated fragment with a privileged active context. They cover ordinary and
generic callables, overload lists, nominal and enum lookup, declaration lookup,
and qualified-name resolution. The renamed-import regression checks exact and
alternative argument matching against different overloads. Existing file-import
regressions retain coverage of independent fragment environments.

Task-private construction state, immutable contract publication, synchronized
registries, and concurrent module workers remain outstanding. No compilation
speedup has been measured for this change.

Validation after cleanup: the full build, 17 focused checks, and full CTest suite
pass with zero failures, six skipped tests, and two disabled tests. Focused checks
ran inside the sandbox; the build and full suite used access outside it for native
linking and execution. Compiler caching was disabled for the build.

### Resolve generic function names through registry module bindings

Module and source-root generic functions now register their declaration local IDs
in the existing module binding index. Registration marks the declaration as a
template before contract collection, so lookup can select explicitly bound
function templates without requiring a prepared signature. Generic intrinsics
use the same path. Repeated registration preserves the binding; conflicting
generic declarations retain the existing overload diagnostic.

The shared frontend generic-function name table is removed. Lexical generic
bindings remain private to their scope. Ordinary and qualified generic lookup
use the same scope-local selection helper while retaining lexical visibility
and import traversal. Reserving a generated specialization does not introduce
another source binding, and published units retain the template's binding.

Regressions cover registration before contract collection, reuse across module
fragments, repeated registration, collision preservation,
and publication after specialization. Concrete overload and global bindings,
private construction contexts, synchronized publication, and concurrent workers
remain outstanding. This is a serial lookup migration; no compilation speedup
has been measured.

Review cleanup uses one registration API for source templates and intrinsics,
removing the AST wrappers and assertion-only qualified-name argument. The
fragment regression omits manual reservation setup already covered by the
registry's explicit-binding test. Collision preservation and specialization
publication retain separate regressions.

Validation after cleanup: the full build, 15 focused checks, and full CTest suite pass with
zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; the build and full suite used access outside it for native
linking and execution. Compiler caching was disabled for the build.


### Separate lexical bindings from module frontend storage

`LexicalScope` (formerly `SemanticScopeBase` and its `SemanticScope` alias)
now owns its `LexicalScopeBindings` directly. The implementation and header are
named `lexical_scope.cpp` and `lexical_scope.h`. Enclosing scopes retain module
fragments in that container through `childModules`; those fragments refer to
the registry's canonical module identity. Generic function, nominal, and alias
local-ID maps join type and lifetime parameters in the same container.
Local declaration views use its `DeclarationBindings` tables. Scope copying is
disabled because its lookup references and lexical identity cannot be copied.

Module and source-root fragments borrow separate `ModuleLookupMetadata` from
the registry, including module visibility. These retain the remaining frontend
callable, variable, and nominal views without owning lexical names. The registry
returns a borrowed reference rather than sharing ownership with scope objects;
it must outlive the scope tree. Publication still excludes these frontend tables.

Regression coverage checks lexical subtree inheritance, sibling isolation, and
separate file-owned module fragments with a shared module identity.
Existing import, alias-shadowing, lifetime, and publication tests cover
the surrounding behavior. Concrete module overload and global lookup still use
frontend tables; their canonical binding migration and concurrent workers remain
outstanding.

Review cleanup uses one constructor with optional module views and removes a
redundant scope forward declaration. The existing file-import regression now
checks lexical ownership of module fragments, replacing a separate fixture with
the same fragment/parent/identity assertions. The new lexical regression focuses
on generic-function inheritance and sibling isolation; existing alias,
type-parameter, and lifetime regressions cover the other binding kinds.

Validation after cleanup: the full build, 17 focused checks, and full CTest suite pass with
zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; the build and full suite used access outside it for native
linking and execution. Compiler caching was disabled for the build.


### Resolve concrete function names through registry module bindings

Module and source-root concrete functions now register their declaration local IDs
in the module binding index. Lexical scopes select concrete function candidates
from that index and compare prepared parameter types for exact overload lookup.
Generic templates remain separate candidates under the same source-name index.
Local and member overloads retain a scope-owned `FunctionLookupIndex`; module
frontend storage no longer contains a concrete callable name or signature table.

Replacing a forward declaration with a definition preserves the candidate's
position. Repeated registration and later forward declarations preserve the
selected definition. The registry validates replacements before mutation, while
scopes retain duplicate-definition and foreign-function rules. Qualified
lookup, using bindings, callable-value resolution, and declaration preparation
use the same scope APIs and retain lexical visibility origins.

Regression coverage checks shared module fragments, exact overload selection,
forward replacement order, invalid replacement isolation, and published concrete
bindings alongside template bindings. Global-variable lookup, private construction
contexts, synchronized publication, and concurrent workers remain outstanding.
Module exact-signature lookup now compares the selected name's candidates rather
than using a separate signature hash index. No performance claim is made for this
serial migration.

Review cleanup removes unused lexical index APIs and exposes exact matches as
local IDs instead of container iterators. Overload resolution uses a direct loop,
without a wrapper lambda or empty-list guards. Tests retain the source-level
forward replacement check and registry failure checks while dropping duplicate
success assertions and internal-storage checks. Publication coverage names both
concrete and template bindings.

Validation after cleanup: the full build, ten focused checks, and full CTest
suite pass with
zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; the build and full suite used access outside it for native
linking and execution. Compiler caching was disabled for the build.


### Resolve global variable names through registry module bindings

Module and source-root globals now register their declaration local IDs in the
module binding index. Scope lookup selects prepared variable views by those
local IDs. Local variables and parameters retain lexical name maps. The shared
module frontend storage no longer contains variable name tables, and bare and
qualified global names use one metadata view. Module metadata completion updates
that binding instead of creating a second namespaced copy.

Imported registration, extern redeclaration checks, pending-global discovery,
shadowing checks, symbol queries, and scope dumps use the same scope lookup API.
Published units retain the canonical global bindings and records while excluding
frontend variable views. Existing source-global prerequisite indexes remain in
place for initializer dependency discovery before a binding is prepared.

Regressions cover shared module fragments, prepared globals without analyzed
initializers, duplicate-registration isolation, and published root and module
bindings. Imported-variable and library-boundary fixtures now register their
canonical declaration local IDs and module owners. Private construction contexts,
independent contract publication, synchronized registries, and concurrent workers
remain outstanding. This is a serial name lookup migration; no compilation speedup has been measured.

Review cleanup removes the repeated imported-variable metadata update and stops
rewriting prepared types and constness. Source and extern declarations share one
metadata helper, named for its update operation rather than registration. The
separate fragment and publication tests are folded into existing cross-file,
preparation, and publication regressions; duplicate-registration coverage stays
in the existing module tests.

Validation after cleanup: the full build, seven focused checks, and complete
CTest suite pass
with zero failures, six skipped tests, and two disabled tests. Focused checks
ran inside the sandbox; the build and full suite used access outside it for
native linking and execution. Compiler caching was disabled for the build.


### Resolve nominal frontend views through registry module bindings

Concrete and generic class, interface, and enum views are now keyed by
declaration local ID in both module and lexical storage. Name lookup first
selects the canonical module binding or scope-owned lexical binding, then reads
the prepared view. The duplicate frontend nominal name tables are removed.
Shared module fragments reuse the same views, while local declarations retain
scope-owned storage. Nominal registration preserves collision diagnostics and
repeated-registration behavior. This completes name-index migration only:
concrete view maps still duplicate pointers held by `TypeRegistry`. Removing
those maps through non-creating registry lookup, and moving generic template
metadata out of scope view tables, remain part of phase 1a.

Module symbol queries and access checks use the same scope lookup APIs. Template
lookup by local ID reads the registered definition scope directly, including
closed local scopes, without traversing unrelated scopes or scanning their views.
Frontend views remain private to analysis and excluded from published units.

A regression binds alternate registry names for every concrete and generic
nominal category and checks lookup from an independent fragment, symbol queries,
and symbol presence. Existing tests cover module isolation, lexical shadowing,
visibility, imported types, and templates retained after their local scopes close.

Private construction contexts, independent immutable contract publication,
synchronized registries, and concurrent module workers remain outstanding.
This completes another serial lookup migration; no compilation speedup has been
measured.

Review cleanup removes the recursive template search and its selector callbacks.
Symbol-presence queries resolve nominal names once, and scope-local lookup
comments distinguish candidate selection from visibility checking. The new
regression retains all nominal categories while leaving isolation and privacy
assertions to the existing dedicated tests.

Validation after cleanup: the full build, ten focused regressions, and complete
CTest suite pass with zero failures, six skipped tests, and two disabled tests.
Focused checks ran inside the sandbox; the build and full suite used access
outside it for native linking and execution. Compiler caching was disabled.


### Read concrete nominal views directly from the type registry

Scopes now borrow the session's `TypeRegistry` alongside `DeclarationRegistry`.
Concrete class, interface, and enum lookup resolves the source name to a local
ID, then probes the canonical type view. Concrete view maps are removed from
both lexical and module frontend storage. File fragments, declaration parameter
scopes, and body scopes retain the same registry when they are constructed.
Symbol queries use the same canonical views. Generic class and enum template
identities remain separate from concrete source-name candidates even when a
frontend view has been created while checking a generic signature. Generic
interface views retain their existing use in interface checking.

The new non-creating reads require an explicit readiness level. `Registered`
permits an existing identity view without asserting that its layout is ready;
`Declared` requires a resolved declaration contract. Missing, foreign,
wrong-kind, failed, unready, and uncached views return no result. Probes neither
construct views nor advance preparation. Creating views and preparing contracts
remain separate operations. Clearing frontend views therefore leaves scopes
with no stale copies; reconstruction makes the new canonical view visible.

Regressions cover unprepared and uncached declarations, all concrete nominal
categories, contract readiness and failure, wrong-kind and foreign local IDs,
and scope lookup across cache reset. Existing fragment, visibility, import,
shadowing, and specialization tests exercise the migrated callers.

Generic template metadata remains in declaration-keyed lexical and module
analysis tables. Moving it into session construction data remains outstanding,
as do immutable contract publication, private construction contexts, synchronized
registries, and concurrent module workers. This is a serial ownership cleanup;
no compilation speedup has been measured.

Review cleanup removes the obsolete concrete declaration wrappers and their
repeated registration calls; callers already register names before constructing
views. Remaining template tables are named `GenericTemplateBindings`, and scopes
borrow the type registry as const. Readiness coverage uses one nominal category
for the shared checks, while existing cache-reset tests cover each typed lookup
and scope view replacement.

Validation after cleanup: the full build, seven focused regressions, and complete
CTest suite pass with zero failures, six skipped tests, and two disabled tests.
Focused checks ran inside the sandbox; the build and full suite used access
outside it for native linking and execution. Compiler caching was disabled.


### Resolve nominal templates through declaration records

Generic class, interface, and enum lookup now returns declaration local IDs.
Scopes select lexical or canonical module bindings and classify the selected
record using its kind and type binders. Concrete classes also retain whether
they have generic methods; completing a class record preserves that fact.
Both lexical and module frontend storage no longer own nominal template tables.
The `GenericClassInfo`, `GenericInterfaceInfo`, and `GenericEnumInfo` structs
are removed rather than moved into another shared metadata table.

Specialization, enum inference, symbol queries, and Moon export use the selected
local IDs. Specialization reads borrowed syntax and retained definition scopes
from the existing `AnalysisState::declarations` construction data.
Type-argument arity comes from canonical binders; source constraints come from
the retained syntax. Qualified source names use existing declaration naming facts
without another copied name in a generic view. Publication continues to retain
owned template syntax and environments through its existing `TemplateRecord`.

A focused regression checks a local class template alias in a separate context
sharing the session. The original local name remains hidden while an explicit
alias selects its declaration local ID. Existing tests cover
module-fragment aliases, templates retained after local scopes close, classes
with generic methods, using bindings, visibility, and specialization identity.

Task-private construction contexts, independent immutable contract publication,
synchronized registries, and concurrent module workers remain outstanding.
This is a serial lookup and ownership migration; no compilation speedup has been
measured.

Review cleanup removes repeated class and interface registration and the empty
root-scope constructor. Generic-method lookup selects source syntax once before
preferring a generated specialization. Test setup reads canonical declaration
local IDs directly and retains syntax only when needed. The new regression focuses
on local alias lookup; existing closed-scope and module-fragment tests cover the
other nominal kinds and cross-context specialization.

Validation after cleanup: the full build, seven focused regressions, and complete
CTest suite pass with zero failures, six skipped tests, and two disabled tests.
Focused checks ran inside the sandbox; the build and full suite used access
outside it for native linking and execution. Compiler caching was disabled.


### Retain the lexical tree in the analysis session

`AnalysisState` now owns the lexical root and its retained file, module,
parameter, and body scopes. Cooperating contexts start in the same default file
and navigate the same file/module fragments. Each context still owns its active
scope, class, source file, diagnostic stack, and analysis flags. Declaration
construction inputs therefore retain valid definition and parameter scopes after
the creating context is destroyed. Scope teardown precedes registry teardown.
Module lookup by declaration local ID uses the same session-owned root.

A regression checks definition-site lookup and type parameter bindings after
the creating context exits. The existing separate-file import regression now
enters the shared module through normal context navigation instead of borrowing
another context's scope pointer. Its callable and nominal lookups continue to
select each file's using bindings independently.

This completes a serial scope-lifetime step within phase 1a. Task-private body and
specialization subtrees, isolated frontend construction data, independent contract
publication, synchronized registries, and concurrent workers remain outstanding.
Scope creation still mutates shared parent collections; this change does not
permit concurrent analysis or establish a compilation speedup.

The session and context types are named `AnalysisState` and `AnalysisContext`,
with matching `analysis_state.h/.cpp` and `analysis_context.h/.cpp` files.
Compiler callers, tests, and documentation use these names directly.

Review cleanup skips builtin registration when the shared session already holds
that intrinsic, initializes the active scope directly, and restores include order
after the rename. The lifetime regression focuses on definition-site lookup;
existing scope-guard and file-import tests cover restoration and shared navigation.

Validation after cleanup: the full build and complete CTest suite pass with
zero failures, six skipped tests, and two disabled tests. Native linking and
execution used access outside the sandbox; compiler caching was disabled.


### Separate parameter environment preparation from lookup

`AnalysisState::prepareDeclarationParameterScope` explicitly creates declaration
parameter scopes and populates their lifetime bindings. The const
`getDeclarationParameterScope` operation requires an existing scope and neither
creates children nor rewrites bindings. Signature, class-shape, and interface
preparation use the preparing operation; bodies and semantic lifetime record
construction use the non-creating read.

Generic functions, methods, and interface defaults now prepare parameter
environments before exposing their callable contracts and queueing bodies. These
paths already compute signatures directly and previously relied on body entry to
create the scope. Nominal specializations explicitly populate lifetime bindings
in their retained type-parameter environments.

A regression checks that an early read rejects missing preparation without
changing the lexical tree, then reuses the prepared environment. Deferred-function
coverage checks the parameter environment before body draining. Default-method
collection coverage checks the receiver lifetime before body analysis.

This is a serial step within phase 1a. Non-creating file and module navigation,
scope mutation guards, frozen shared lookup bindings, single-writer body scopes,
independent construction data, synchronized publication, and concurrent workers
remain outstanding. No compilation speedup has been measured.

Review cleanup removes a redundant registry read and an unused default-method
local, and uses the selected default declaration local IDs directly. The new
lookup regression reserves a declaration without parsing syntax; existing
lifetime tests cover binding identity and inheritance.

Validation after cleanup: the full build, 13 focused regressions, and complete
CTest suite pass
with zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; native linking and the full suite used access outside it.
Compiler caching was disabled for the build.


### Separate file and module preparation from navigation

`getOrCreateFileScope()` explicitly retains file, module, and partial-member
environments. `getFileScope()` now requires an existing environment and neither
creates fragments nor registers module names. Nested modules follow their
prepared lexical parent fragments, preserving file-specific using bindings and artifact
boundaries. `getModuleScope()` reads only direct retained module fragments.

`enterOrCreateModuleScope()` creates and enters modules during registration.
`enterModuleScope()` requires an existing fragment; declaration collection,
using binding, partial-class merging, and module body analysis use this read.
Imported module preparation and dependency metadata assignment happen in type
registration; later import traversal reuses the prepared module fragment.

Regressions check missing file and module reads without tree or binding
mutation, nested module selection across files, and partial-member environments
retaining their type parameters. Existing registration, fragment, and import
regressions cover repeated module entry and read prepared file environments. Navigation fixtures
select their source file or retained fragment explicitly before module entry.

This is a serial navigation step within phase 1a. At this step, source-file guards
and scope switches still prepared file environments; the next step below removes
that behavior. Freezing those shared environments, mutation guards, task-private
subtrees and construction data, synchronized publication, and concurrent workers
remain outstanding. No
compilation speedup has been measured.

Review cleanup removes the unnecessary const receiver and casts from file
navigation. Tests omit repeated entry and structural assertions already covered
by registration and fragment regressions.

Validation after cleanup: the full build, nine focused regressions, and complete
CTest suite pass with zero failures, six skipped tests, and two disabled tests.
Focused checks ran inside the sandbox; native linking and the full suite used
access outside it. Compiler caching was disabled for the build.


### Require prepared environments for context navigation

Source-file guards and switches to existing scopes now read prepared file and
module environments. Missing preparation fails without changing the context's
active scope or source file. Session construction prepares the default file;
source and imported type registration explicitly prepare their file environments
before entering them. Declaration definition registration continues to prepare
partial-member environments where needed.

The navigation regression checks failed source-file guard construction. A focused
import-scope regression checks missing preparation, entry, and restoration.
Existing cross-file import, partial-member, and specialization tests cover the
registration paths and definition-site lookup.

This continues the serial navigation work in phase 1a. Frozen scope mutation
guards, single-writer body scopes and construction data, synchronized
publication, and concurrent module workers remain outstanding. No compilation speedup has been
measured.

Review cleanup removes the redundant scope-restoration guard in import
registration, reads each source file local ID once, and consolidates overlapping
guard assertions into the navigation regression.

Validation after cleanup: the full build, eight focused checks, and complete CTest suite pass
with zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; native linking and the full suite used access outside it.
Compiler caching was disabled for the build.


### Retain source-file syntax through analysis

The parser now returns `SourceFileAST`, a distinct file boundary using the block
body API. `Driver::parseSourceFiles()` assembles these nodes without combining
module bodies. Each file retains its original declarations, module fragments,
locations, and statement order. Registration associates reopened fragments with
one module local ID and prepares their file environments. Later analysis reuses
those environments; selecting the current file does not navigate the scope tree.

Generic syntax visitors, serialization and cloning, global discovery, contract
and body analysis, Moon export, editor queries, and test discovery traverse the
file nodes. Generated test runners retain their own file boundary. Test visibility
changes apply to every fragment of a logical module, after validating original
visibility. Source hashing ignores file wrappers, including empty files left
after stripping tests.

Initialization order is separate from syntax ownership. File-list entrypoints
retain the former first-seen module grouping, followed by root globals, through
an initializer traversal. String entrypoints retain source order. The driver
passes this policy to the analysis session; no declarations move between file
nodes to implement it.

Regressions inspect retained file and module syntax with shared module identity,
preserve file nodes through serialization, cloning, and semantic reanalysis,
and check runtime initialization side effects across reopened fragments.
Existing file-import, partial-class, specialization, Moon, test-runner, and editor
tests cover the surrounding behavior.

Imported metadata and partial-member construction still use source file local IDs
and retained definition environments. Scope mutation guards, single-writer body scopes,
private construction data, synchronized publication, and concurrent workers remain
outstanding. This is a serial structural change; no compilation speedup has been
measured.

Validation: the full build, nine focused checks, and complete CTest suite pass
with zero failures, six skipped tests, and two disabled tests. Focused checks ran
inside the sandbox; native linking and the full suite used access outside it.
Compiler caching was disabled for the build.

### Source-file serialization and cleanup

Source files have a dedicated protobuf message containing statements, a source
file local ID, and a source span. Programs always contain a root block; serializing
a single parsed file wraps it as the block's only child. Serialization and
deserialization use separate source-file helpers, with no root-kind flag or
compatibility conversion. Removed experimental fields are not reserved.

Input parsing now appends files directly to the program. Unused canonical-path
storage, temporary file collections, duplicated module visibility state, and
redundant clone assertions were removed. Initializer grouping remains unchanged.
Round-trip coverage checks single-file and multi-file programs, source metadata,
cloning, and semantic reanalysis of the current format.

Test discovery returns whether it found tests and collects results through a
reference. Strip and collect modes share one caller path, without nullable output
state or duplicated traversal calls. Existing tests cover both modes and module
fragment visibility.

Validation: the full build and complete CTest suite passed after the final review,
with zero failures, six skipped tests, and two disabled tests. The earlier five
focused checks also passed for the uniform program root and current-format round
trips.


### Synchronize child retention in the shared session tree

The accepted design keeps all scopes in one session-owned lexical tree. Each
body and specialization scope has one constructing task; shared prepared lookup
bindings will be immutable during worker execution. A requesting task attaches
a specialization beneath the template's definition environment, while the
canonical declaration retains its definition-owner module for code emission.
This replaces the earlier proposal for separately retained task scope roots.

Child collections are private. `retainChild()` synchronizes insertion with a
per-parent mutex and establishes the parent link before releasing the lock.
`getChildrenSnapshot()` copies retained child references under that mutex, so
readers do not hold references into a vector that another task can grow. Scope contents
remain subject to exclusive construction and publication rules; a child-list
snapshot does not authorize reading unfinished bindings. Debug traversal uses
one snapshot per parent and still runs after analysis completes.

Shared definition environments permit synchronized child attachment. Existing
file/module preparation reuses retained environments without rewriting indexes.
File/module index preparation remains serial. Parameter preparation publishes
its borrowed pointer only after successful child retention.

A regression runs separate contexts concurrently beneath one shared parent,
checking child snapshots and parent links. Existing navigation and context
lifetime tests cover nested scopes and session retention. Another regression
rejects reparenting a retained child. Definition-site specialization coverage
checks that a different requesting analyzer attaches the generated environment
beneath its template and preserves definition ownership.

Shared binding/import guards, isolated task construction data, synchronized
registry publication, deterministic concurrent dump ordering, and module workers
remain outstanding. Only child attachment and child-list snapshots are currently
synchronized; this does not enable concurrent semantic analysis or establish a
compilation speedup.

Review cleanup makes the child-list copy explicit in `getChildrenSnapshot()`,
removes redundant null checks and lookup assertions, and simplifies the
concurrency regression. Existing scope lifetime and navigation tests retain
coverage of context destruction and nested environments.

Validation after cleanup: the full build, eight focused checks, and complete CTest suite pass
with zero failures, six skipped tests, and two disabled tests. Focused checks
ran inside the sandbox; native linking and the full suite used access outside
it. Compiler caching was disabled for the build.


### Freeze prepared using bindings before body analysis

Using statements and resolved using bindings are private to each lexical scope.
Context registration delegates to guarded scope APIs, and lookup reads const
bindings. `analyzeBodies()` freezes using bindings across the retained tree
before specialization draining or ordinary body analysis. New using bindings in
those scopes fail without changing storage. Repeated registration of an
identical using binding is read-only, preserving later passes that revisit
using statements.

Freezing requires exclusive access and visits currently retained descendants.
It allows synchronized child attachment; newly constructed body and
specialization scopes can prepare their own using bindings until explicitly
frozen. It does not publish registry contracts or authorize concurrent
scope-content reads.

Regressions check the body-entry boundary, unchanged lookup after rejected
writes, idempotent registration, and independent construction of child using
bindings followed by recursive freezing. Guards for remaining lexical and
module bindings, frozen file/module indexes, isolated construction data,
synchronized registry publication, and module workers remain outstanding. This
is a serial boundary enforcement step within phase 1a; no compilation speedup
has been measured.

Review cleanup removes an unnecessary test module and repeated child-scope
assertions, clarifies freeze diagnostics, and replaces stale pass-number comments
with the API's documented behavior. Using-binding terminology and documentation
wrapping are consistent across the affected scope and formatter code.

Validation: the full build, four focused regressions, and complete CTest suite
pass with zero failures, six skipped tests, and two disabled tests. Focused checks
ran inside the sandbox; native linking and the full suite used access outside it.
Compiler caching was disabled for the build.

### Centralize scope indexes and freeze prepared lookup bindings

`AnalysisState` owns the file-scope index keyed by source-file local ID, the
module-fragment index keyed by module declaration local ID and source-file local
ID, and the qualified-path index. These indexes borrow pointers; the lexical
tree owns scope storage. The root borrows the session so lexical name lookup
can consult its indexes without retaining an analyzer or duplicating tables.
Ordinary scopes no longer own file or module-fragment indexes.

File switching uses exact module/file local IDs. `findModuleFragment()` probes
without creating scopes, and `getModuleFragment()` rejects missing preparation.
Shared declaration lookup explicitly uses `findModuleFragmentForLookup()` when
another file's fragment is acceptable. Module aliases reuse a file's canonical
fragment without reparenting it or adding another owning edge to the tree.

`freezeLookupBindings()` guards using bindings and file/module preparation before
body analysis drains specializations. Existing environments and identical using
bindings remain reusable. The frozen root rejects new session index entries;
new body and specialization scopes can attach children and construct their own
lexical bindings, but cannot own file scopes. Freezing requires exclusive access
and does not publish contents to other tasks or guard all lexical names yet.

Partial-member preparation constructs class and parameter ancestry beneath the
member's file fragment, preserving type and lifetime bindings. Declaration
construction data retains the original preparation scope and selected definition
environment so repeated registration reuses it. Context preparation returns the
scope to enter through `prepareScopeForFile()` without changing the current scope
or source file. Registration explicitly enters that scope with `ScopeSwitchGuard`
and records the file with `SourceFileGuard`. Local declarations enter their source
file before constructing their body scope; preparation reuses an already selected
file, preserving its local scope.
Source-file nodes establish the file once for their declarations and module
bodies. Registration no longer repeats preparation and scope switching for each
expression. Import traversal relies on its source-file guard to restore both
the scope and file, without a second restoration guard. Declaration preparation
does the same when visiting modules. Scope-path lookup shares the lexical
implementation, and module lookup avoids repeated child-list construction.
The redundant pointer accessor `scope()` is removed; `currentScope()` provides
mutable or const references, and callers take its address when retaining a scope.
`createAndEnterScope()` makes child creation explicit; `enterScope(scope)` only
enters an existing scope.

The obsolete semantic `ImportScope` and its lookup branches are removed.
Production imports already use content-hash module scopes, whose identities
continue to separate artifacts. No alternate scope tree or per-scope file cache
is introduced.

Regressions cover exact versus preferred-file lookup, nested fragments, artifact
isolation, canonical alias reuse, frozen preparation, partial-member environments,
and local template aliases. Review cleanup consolidates overlapping lookup tests,
removes repeated root traversal and index writes, and simplifies scope selection.
Other lexical binding guards, private task construction data, synchronized
publication, and concurrent workers remain outstanding. No speedup is claimed.

Validation after review cleanup: the full build, 27 focused regressions, and
complete CTest suite pass with zero failures, six skipped tests, and two disabled
tests. Focused checks ran inside the sandbox; native linking and the full suite
used access outside it. Compiler caching was disabled for the build.


### Freeze explicit parameter environments

`ParameterScope` owns private type and lifetime maps and their guarded
declaration APIs. Ordinary lexical, class, and function scopes have no parameter
storage. Parent-chain lookup and recursive freezing remain on `LexicalScope`.
Declaration construction data and parameter preparation/read APIs use
`ParameterScope*`; `enterTypeParamScope()` returns the created environment.

Type bindings erase caller-relative lifetime names; lifetime bindings retain
their resolved kind and parameter local ID. After `freezeLookupBindings()`, new
or changed bindings fail, while identical bindings remain reusable without
replacing the stored value. New parameter children can prepare their own bindings
beneath frozen parents until they too are frozen.

Class specializations retain a parameter environment beneath the class scope.
Generic bodies create a parameter environment before entering their function
scope. Partial-member preparation copies bindings only for parameter scopes;
scope dumps read those same environments. Regressions cover type and lifetime
lookup, rejected writes, body-entry freezing, recursive child freezing, and
retained specialization and partial-member environments.

Review cleanup removes redundant scope exits already handled by guards, combines
lifetime mutation checks with the body-entry regression, simplifies test scope
selection, and names the generic-body helper for the environment it enters.

This continues phase 1a serially. Guards for remaining lexical and module names,
task-private construction data, synchronized registry publication, and concurrent
module workers remain outstanding. No compilation speedup has been measured.

Validation after review cleanup: the full build, eight focused regressions, and
complete CTest suite pass with zero failures, six skipped tests, and two disabled
tests. Focused checks ran inside the sandbox; native linking and the full suite
used access outside it. Compiler caching was disabled for the build.


### Freeze lexical type and function names

`freezeLookupBindings()` now guards lexical nominal, alias, concrete function,
and generic function names. New names, overload additions, and overload
replacements fail before changing lexical indexes. Identical registrations
reuse the existing declaration local ID without writing. Rejected generic
registrations leave the declaration's template metadata unchanged.

New body and specialization children can construct their own names beneath
frozen definition environments. Recursive freezing includes those children
when invoked again. Regressions cover retained lookup, rejected overload
replacement, generic record preservation, and child construction.

This continues phase 1a serially. Variable bindings and registry-owned module
names still need guards; task-private construction data, synchronized publication,
and concurrent module workers remain outstanding. No speedup is claimed.

Review cleanup simplifies the lexical registration branches, removes a redundant
nominal lookup from the tests, and folds child construction coverage into the
alias regression.

Validation after review cleanup: the full build, four focused regressions, and
complete CTest suite pass with zero failures, six skipped tests, and two disabled tests. Focused
checks ran inside the sandbox; native linking and the full suite used access
outside it. Compiler caching was disabled for the build.


### Freeze variable bindings and use structured lookup names

Variable lookup returns const views through lexical scopes and analysis contexts.
Capture modes and catch-binding metadata are supplied during binding construction.
Frozen scopes reject new variable bindings and module-variable metadata changes
before changing storage. Identical metadata and repeated imported declarations
remain reusable. New body children can construct their own variables until frozen.

Qualified variable lookup accepts a caller-relative `QualifiedName` with an
undotted base name. Selected bindings retain declaration local IDs, which
qualified expression analysis records as its resolved targets. String variable
lookup splits dotted names into a module path and base name; module-path and
callable lookup still have string interfaces. Declaration-name storage is
unchanged.

Regressions cover child construction, body-entry freezing, rejected mutations,
module alias identity, and dotted base-name rejection. Existing import, capture,
catch, and visibility tests cover the surrounding behavior. The unused variable
move flag and redundant lookup and metadata assertions have been removed.

### Bind variadic elements by declaration local ID

Specialized function scopes retain each pack's ordered parameter local IDs and
types. Pack expansion creates reads using those local IDs directly. Generated
parameters use labels such as `_args_0` in records and diagnostics, without
introducing lexical bindings. Sun reserves leading underscores for builtins;
these labels are not source-visible names. Parameter definition scopes remain
retained for construction and diagnostics.

`prepareVariadicPack()` prepares this environment, and `getElementLabel()` names
its generated records. Variable lookup no longer probes dotted strings as literal
local names. A regression rejects source reads of generated labels; existing
variadic tests cover forwarding, empty packs, methods, and imported templates.
The redundant similarly-spelled-local test and obsolete dotted-local test are
removed.

This continues phase 1a serially. Registry-owned module names and frontend
storage still need their own guards; task-private construction data, synchronized
publication, and concurrent module workers remain outstanding. No speedup is
claimed.

Validation after review cleanup: the full build, six focused checks, and complete
CTest suite pass with zero failures, six skipped tests, and two disabled tests.
Focused checks ran inside the sandbox; native linking and the full suite used
access outside it. Compiler caching was disabled for the build.


### Freeze registry-owned module names

`analyzeBodies()` freezes the registry's source-name index before draining
specializations or checking ordinary bodies. Module binding and alias APIs
reject new names, added overload candidates, and replacements before changing
the index. Identical registrations, including self-replacements, remain read-only.
The boundary includes source-root and imported module bindings.

Declaration reservation remains independent: generated declarations can retain
module ownership without becoming source-visible names. Regressions check
unchanged overload order and alias lookup after rejected writes and private
reservation after freezing. The publication regression also checks that full
analysis freezes module names; existing specialization tests cover generated
declarations across that boundary.

This continues phase 1a serially. Module frontend storage and declaration records
still need separate mutation controls; task-private construction data,
synchronized publication, and concurrent workers remain outstanding. No speedup
is claimed.

Review cleanup simplifies the self-replacement path and removes duplicate
freezing assertions and the redundant body-entry regression.

Validation after review cleanup: the full build, seven focused checks, and
complete CTest suite pass with zero failures, six skipped tests, and two disabled
tests. Focused checks ran inside the sandbox; native linking and the full suite
used access outside it. Compiler caching was disabled for the build.


### Freeze registry-owned module lookup metadata

`ModuleLookupMetadata` contains variable lookup information keyed by declaration
local ID and shared module visibility, separate from source-name bindings.
`getModuleLookupMetadata()` returns const metadata without creating storage.
Fragment construction explicitly prepares shared storage so visibility references
remain stable across reopened fragments. Registry APIs own variable registration,
variable metadata updates, and module visibility validation.

The existing body-entry freeze now rejects lookup metadata creation, variable
additions, and changes to variable metadata or shared visibility. Identical
metadata and visibility remain reusable. Lexical guards still protect individual
scopes, while registry guards also cover metadata reached independently of a
frozen fragment. Rejected variable additions do not expose source names.

Regressions cover source-root and module variables, retained visibility,
read-only lookup of unprepared modules, and rejected mutations after freezing.
This continues phase 1a serially; declaration-record mutation controls,
task-private construction data, synchronized publication, and concurrent module
workers remain outstanding. No speedup is claimed.

Review cleanup removes the unused lexical-variable metadata fallback and the
redundant registration check, trims repeated visibility assertions, and uses
lookup-metadata terminology consistently.

Validation after review cleanup: the full build, six focused regressions, and complete CTest suite
pass with zero failures, six skipped tests, and two disabled tests. Focused
checks ran inside the sandbox; native linking and the full suite required access
outside it. Compiler caching was disabled for the build.
