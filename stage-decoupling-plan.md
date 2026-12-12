# Decouple Sun's compiler stages

Continuation plan and implementation handoff, updated December 8, 2026.

## Goal and agreed scope

Replace the annotated-AST pipeline with explicit stage outputs:

**Source → syntax AST → SemanticTree → borrow-check results → checked semantic
program → LLVM**

Semantic analysis constructs the SemanticTree directly, rather than mutating
syntax nodes. Borrow checking and code generation consume semantic data without
mutating it. Semantic types describe the language; LLVM representations and
caches belong to the backend.

The user explicitly chose:

- Implement stage decoupling first. Independent LLVM unit generation, parallel
  frontend analysis, and incremental caching come later.
- Migrate in small working increments. Temporarily allow the existing
  annotated-AST pipeline and migrated semantic paths to coexist, with explicit
  boundaries and removal criteria. New producers construct semantic operations
  directly; do not introduce an annotated-AST-to-SemanticTree adapter or leave
  a permanent legacy consumer path.
- Translate between separate syntax and semantic metadata at the serialization
  boundary instead of introducing a SemanticTree wire format. Use `persistentId`
  terminology directly; backward compatibility is not required for the identity
  API and serialized field renames.
- Keep language semantics, ownership and borrow rules, ABI, initialization
  ordering, diagnostics, and exception traces unchanged.

This applies to native executables, JIT, object and LLVM output, Moon libraries,
and tooling. Keep the existing backend partitioning and scheduling algorithms.

## Current implementation state

Inventory baseline: branch `separate_sun_types_from_llvm_layouts`, commit
`734c4fa4ed1252b7d16c9ad82ddcb2e528490118`. See the inventory’s
[verified branch baseline](stage-decoupling-inventory.md#verified-branch-baseline).

The backend/type boundary, consumer inventory, semantic storage and builder
contracts, and producer representation phase have been implemented.
`sun::semantic_analysis::program::SemanticProgram` now owns resolved nodes,
declarations, types, source mappings and initialization records.
**The production pipeline does not construct this program yet.** Semantic analysis
still annotates the AST; borrow checking still writes move decisions onto AST
nodes. The full decoupling plan is not complete.

The completed [consumer inventory](stage-decoupling-inventory.md) maps current
fields and consumers to their future owners, including state outside analysis
payloads. Its [access index](stage-decoupling-access-index.md) records source and
test access sites. The next implementation phase migrates production analysis
and its consumers together in working increments. The storage now supports recursive specialization
reservations and the inventoried lifetime, iteration, constant, pattern and
closure descriptions. The inventory remains the acceptance checklist for expanding
operation/type descriptions while migrating their producers.

Completed runtime work to preserve:

- Removed LLVM construction methods and cached LLVM pointers from semantic
  types in `include/types/`, including classes, enums, static pointers, arrays,
  functions, lambdas, and interfaces.
- Centralized type lowering in `sun::codegen::LLVMTypeResolver`. It owns caches
  for one LLVM context and a snapshot of the target data layout. Semantic
  descriptions must remain alive and unchanged while cached.
- Migrated codegen callers, including aggregate access/copying, intrinsics,
  thread signatures, and debug metadata. Field-access helpers reuse the active
  resolver instead of constructing a resolver for each access.
- Debug metadata has its own resolver in the same LLVM context.
- Builtin LLVM layouts now live in
  `include/codegen/llvm_value_layouts.h`, as
  `sun::codegen::LLVMValueLayouts`. Accessors are `getOwnedInterfaceType()`,
  `getBorrowedInterfaceType()`, `getArrayViewType()`, and `getSliceType()`.
- Builtin bitcode names live in `include/codegen/llvm_struct_names.h`, under
  `sun::codegen::builtin`. Existing names and layouts were retained.
- ABI validation shares these codegen helpers. Backend-independent compatibility
  contracts remain under `sun::abi`.
- Added context-isolation tests and a compile-time semantic-header boundary
  check in `tests/tooling/backend/`. The header check deliberately skips the
  test precompiled header using `TARGET_DIRECTORY sun_tests`.
- Documented the current boundary in `include/driver/README.md`.

Do not recreate the intermediate `include/abi/storage_types.h` or
`include/abi/struct_names.h` files. They were moved to codegen at the user's
request. Do not introduce `sun::codegen::llvm`: it would shadow the LLVM
library's `llvm` namespace in existing codegen code. The user accepted keeping
`sun::codegen` with LLVM-specific type names.

The resolver currently keys caches by semantic object addresses. These are
local lifetime-bound cache keys, not persistent identities. Migrating published
semantic data to program-owned identifiers remains part of the work below.
Likewise, removing LLVM caches did not make all semantic objects deeply
immutable or remove all transitive LLVM utility dependencies from the frontend.

Implementation changes may be staged or unstaged in the working tree. Inspect
the current status and preserve staged and unstaged work; do not assume any
particular commit exists. No commit was made by the implementing agent.

An earlier investigation incorrectly claimed function emission mutated analyzed
captures. Inspection showed it already reads captures computed by analysis;
mutable signatures, casts, and stale comments led to that mistaken inference.
Audit actual mutations rather than relying on those comments.

## Semantic storage implementation

- `include/semantic_analysis/program/semantic_program.h` owns explicit
  `SemanticTree`, `DeclarationTable` and `TypeTable` components. The tree provides checked node lookup and ordered
  structural children; function body roots remain on declarations. Calls and
  loop exits do not treat their resolved targets as children.
- `semantic_node.h` defines a polymorphic `SemanticNode` base and concrete
  subclasses with named operands. The tree owns `unique_ptr<const SemanticNode>` objects;
  the builder clones inputs to prevent retained mutable aliases.
  Consumers switch on `SemanticNodeKind` and explicitly walk named operands;
  there is no visitor dispatch.
- `semantic_program_builder.h` separates construction from the published API.
  Record descriptions, IDs, source origins and initialization records have their
  own headers; see the [storage overview](include/semantic_analysis/program/README.md).
  Implementations
  separate source queries, tree traversal, builder mutations and publication
  validation. They have no executable AST pointers, mutable type pointers or
  LLVM representations.
- Concrete `SyntaxId`, `SemanticNodeId`, `TypeId` and `DeclarationId` classes inherit
  program identity and table position from `RecordId`. `ProgramId` is a nonzero
  process-local integer allocated by an atomic counter that rejects exhaustion
  instead of wrapping. Table lookups check both program identity and bounds. Each
  concrete ID defines same-kind equality. The template tags and `StorageIdentity`
  factory are removed. Declaration indices remain session-local; existing
  `PersistentDeclarationId` values and declaration categories are reused without
  changing artifact spelling.
- Node, type and declaration reservations support recursion. Completion copies
  value-owned inputs, exposes only detached builder queries, and rejects repeated
  completion. Failed records cannot publish. Complete types can be interned;
  specialization lookup distinguishes an absent pack from a resolved empty pack.
  `reserveSpecialization()` registers the key before body construction and reuses
  reserved, completed and failed instances. Completion cannot change the reserved
  key; failed instances retain their identity and cannot be restarted.
- `publish()` validates completion, ownership, operand categories, signatures,
  selected fields/callees/slots, nominal ownership, persistent and specialization
  uniqueness, evaluation cycles, source origins and ordered initializer
  dependencies. It transfers storage into `unique_ptr<const SemanticProgram>`
  and disables further builder use. Publication is not borrow-check success.
- Source mappings retain operation instance contexts and generated roles;
  reopened module fragments share one logical declaration. Templates retain
  owned serialized syntax in the existing Moon AST format and declaration
  environments. Executable bodies contain only resolved operations and IDs.
- Focused tests in `tests/tooling/frontend/test_semantic_program.cpp` exercise
  these contracts and tree traversal. Each semantic header is compiled on its own
  without the test precompiled header; compile-time checks enforce read-only
  component access and non-copyable storage.

### Producer representation phase

- Types now describe numeric precision and signedness, characters, static and
  null pointers, slices, modules, type parameters, unsized arrays, lambda
  environment requirements and implemented interfaces. Display names do not
  split structural identity. Publication rejects structural type cycles while
  preserving recursive nominal declarations.
- Declaration-local lifetime contracts retain resolved lifetime parameter IDs,
  nested callable positions and class lifetime arguments separately from type
  identity. Callable parameter declarations and ordered capture environments
  use program-owned IDs.
- Structured iteration retains the selected factory (absent for direct
  iterators), next method, iterator/result types, result variants and loop
  binding. Patterns retain explicit kinds, selected variant sets, negative
  tags, payload projections, typed bindings and wildcards. Closure construction
  validates ordered captures against the selected function's environment.
- Exact constant evaluation results retain scalar bits, string bytes and typed nested
  arrays without LLVM values or host floating-point conversion. Global records
  distinguish evaluated values, including imported values, from ordered startup operations
  and retain evaluation refusal reasons and source origins.
- Calls can retain indirect callable operands and initialization effects;
  construction retains selected enum variants or selected fields in source
  evaluation order. Capture slots preserve constness, and owned captures retain
  the existing frame-bound lifetime restriction.
- Retained templates are parsed and decoded using the existing Moon schema.
  Publication rejects malformed bytes, mismatched declaration kinds, unknown
  nested syntax nodes and missing required expression operands. Templates retain
  the AST representation at the serialization boundary.
- `PersistentDeclarationId` and `PersistentTypeId` replace portable-key terminology
  throughout compiler APIs, imports and serialization fields. The `persistentId`
  field stores the assigned identity. Declaration collection assigns original
  IDs; construction assigns derived IDs as soon as their inputs are available.
  Dependency notifications wake waiting types, instances and generated members.
  Repeated preparation of a generated declaration reuses its local identity for
  the same origin, owner and role. Regeneration after import also reuses the
  imported declaration when the persistent ID and ownership metadata match.
  Published queries only read stored IDs; there is no `IdentityEncoder` traversal.
  Original IDs still depend on artifact hashes and source ordinals, so they are
  not promised to survive arbitrary source edits. Tests compare structural
  encodings with legacy type encodings.

This remains a storage foundation, not a second production pipeline or an AST
adapter. The producer migration must exercise and extend operation descriptions
for each executable increment, using the inventory as its acceptance checklist.
Borrow results, checked handles, failed-analysis tooling snapshots, and resolver
integration remain with their corresponding consumer/driver migrations. The
current pipeline continues to run end to end while those replacements are built.

## Target stage contracts

These describe the final architecture. Each migrated path must satisfy its
applicable contracts; unmigrated paths may retain their existing annotations
temporarily under the migration rules below.

### Syntax and semantic analysis

- Keep the AST responsible for source syntax, written type annotations,
  documentation, and source locations. Remove resolved types, declaration
  bindings, specialization instances, capture analysis, conversion decisions,
  and move flags from syntax nodes.
- Give syntax nodes session-local identities for source-to-semantic lookup.
  These must not become persistent symbol or cache identities.
- Preserve syntax lowering as a separate preparation stage. Semantic analysis
  receives read-only prepared syntax and imported declaration inputs. Generated
  declarations and specialization results belong to its own builder.
- Introduce `SemanticProgram`, containing the SemanticTree, declaration and
  type tables, logical module membership, initialization order, and source
  mappings. Logical modules may span several files.
- Use program-owned storage and typed identifiers for semantic nodes,
  declarations, and types. Build through a mutable builder; publish through
  read-only interfaces with no mutable aliases.
- Reuse existing persistent declaration, type, and specialization identity rules.
  Preserve external symbol spelling and the source-order conventions used to
  derive artifact identities.

### SemanticTree

- Represent resolved operations, rather than copying the AST node hierarchy
  with annotations attached. Include declaration references, constants, storage
  locations, loads, field/index access, assignments, conversions, calls,
  construction, closures, structured control flow, returns, and exceptions.
- Distinguish assignable storage from computed values. Record selected fields,
  methods, constructors, interface dispatch slots, callable signatures, and
  argument conversions explicitly.
- Preserve evaluation order, short-circuiting, unsafe boundaries, and source
  spans. Generated operations retain their originating source span.
- Keep structured blocks, loops, matches, and exception handlers for this
  milestone. Do not introduce a new control-flow intermediate representation.
- Store concrete generic instances in the existing declaration and type tables,
  with their bodies in the SemanticTree, once under their existing specialization
  identities. Reserve declaration identifiers before completing bodies so
  recursive declarations can refer to each other.
- Generic declaration records retain immutable template syntax and its declaration
  environment for specialization and Moon export. Concrete declaration records
  retain their generic origin and arguments. No separate published template or
  specialization store is required; the builder may use a lookup cache to reuse
  instances. Executable semantic bodies must not require downstream AST traversal
  or semantic name lookup.
- Support multiple semantic instances mapping to one generic source node.

### Borrow checking

- Read `SemanticProgram` and return diagnostics or immutable
  `BorrowCheckResults`. Keep temporary loan and lifetime state inside the
  checker.
- Key ownership-transfer and cleanup-suppression decisions by semantic node
  identifiers. Replace AST `setMoved()` mutations.
- Introduce `CheckedSemanticProgram`, pairing the semantic program with
  successful checking results. Only successful checking can construct this
  handle; normal code-generation entry points require it.
- Preserve existing cleanup behavior and safety rules. Do not combine this
  migration with a new lifetime algorithm or wholesale cleanup-lowering
  redesign.

### Semantic types and backend consumers

- Finish integrating the completed LLVM/type separation with published
  semantic identifiers and immutable program access.
- Semantic types retain language-level structure, nominal identities, fields,
  signatures, lifetime contracts, packing, and alignment requirements.
- Keep machine representations and caches local to each code-generation
  context. No cache may return LLVM objects belonging to another context.
- If semantic constant evaluation requires target size or alignment, use an
  explicit target-layout query service returning plain size/alignment/offset
  data. LLVM implementation details stay behind that service.
- Make codegen consume resolved semantic operations and borrow results only.
  It must not instantiate generics, perform overload resolution, mutate types,
  or recover missing analysis by reading syntax.

## Remaining implementation order

1. **Migrate language features through the pipeline.** For each increment,
   construct semantic data directly from prepared syntax, check it through
   separate borrow results, and generate code from a checked semantic program.
   Introduce the borrow-results and checked-handle contracts with the first
   executable increment and integrate the existing backend type resolver.
   Start with a bounded set of complete programs, such as scalar functions,
   locals, calls, and returns, then expand coverage according to dependencies.
   Cover declaration collection, type resolution, body analysis, generics,
   captures, control flow, initialization, and generated helpers across these
   increments. Include required test runners and main-result adapters before
   publication. Keep LLVM generation, partitioning, optimization, and linking
   algorithms unchanged.
2. **Finish driver, library, and tooling migration.** Make the driver changes
   needed to exercise each executable increment as it lands. Migrate Moon
   import/export and tooling alongside the features they depend on, then
   replace all remaining analyzed-AST results and callbacks with explicit
   syntax/semantic outputs. Update compiler API documentation and tests with
   each implementation change.
3. **Finish removing old coupling.** Delete obsolete paths as their replacements
   cover all callers. Remove remaining AST analysis payloads, semantic setters,
   annotation-reset machinery, obsolete serialization hooks, temporary routing,
   and casts that bypass the new read-only contracts. Leave no permanent dual
   representation or legacy consumer path.

### Rules for incremental delivery

- Every delivered increment must build and preserve the existing compiler's
  supported behavior. Storage-only increments are allowed before executable
  migration; executable increments must work through analysis, borrow checking,
  and code generation for their declared scope.
- Before each executable increment, record its supported language features,
  compilation modes, dependencies, temporary boundary, and the coverage needed
  to remove the corresponding old path. Use the consumer inventory to track
  migrated and remaining callers.
- New producers resolve prepared syntax directly into semantic operations.
  Do not translate annotated executable ASTs into the SemanticTree, reconstruct
  executable ASTs from semantic operations, or make migrated consumers recover
  missing information from AST annotations.
- If a program needs an unmigrated feature or compilation mode, select the
  existing pipeline before semantic analysis. Initially route whole compilation
  requests rather than mixing representations within an executable body.
  Never retry a semantic-analysis, borrow-checking, or code-generation failure
  through the old pipeline; migration must not hide diagnostics or safety errors.
- Published semantic programs must be complete for the selected compilation
  request. Do not weaken publication validation or publish unfinished records
  to accommodate migration. Semantic codegen requires successful borrow checking.
- Temporary coexistence is a delivery mechanism, not the target architecture.
  Remove the old implementation for each path once all its callers and supported
  modes have migrated; document any remaining caller that prevents deletion.

The December 8 incremental approach replaces the earlier requirement to deliver
all stages in one coordinated change. The final contracts and compatibility
requirements are unchanged. Do not present storage work or the already completed
type/backend separation as completion of production migration.

### Moon and tooling compatibility

Serialize source/template syntax and semantic metadata from their separate
owners using the current wire format. Decode imported metadata into semantic
import records instead of annotating syntax. Keep native archives and bitcode
behavior unchanged; do not add a new persistent cache.

Retain syntax for formatting and source navigation. Use source mappings and
semantic queries for hover, references, definitions, and completion. Failed
analysis may expose explicitly incomplete tooling information, but cannot
produce a checked program or reach codegen.

## Useful starting points

- `include/ast/analysis.h` and `include/ast/expr_ast.h`: current semantic
  payloads, lazy allocation, identity access, and move flags on syntax nodes.
- `include/semantic_analysis/analysis_results.h`, `declaration_table.h`,
  `type_registry.h`, and `semantic_analyzer.h`: session ownership, lazy type
  creation, specialization identity, and analysis pass ordering.
- `src/driver/pipeline/analysis.cpp`, `execution.cpp`, and `main_entry.cpp`:
  lowering, import preparation, persistent identities, generated entry points,
  borrow checking, metadata callbacks, and emission order.
- `src/borrow_checker/borrow_checker.cpp`: existing move annotations and
  speculative match-move discovery, which must not mutate published input.
- `src/moon_bundling/metadata_extractor.cpp` and `src/serialization/`:
  serialization of generic source and semantic metadata.
- `src/lsp/`: current reads of annotated syntax for editor features.

## Validation and acceptance

For each implementation increment, run focused checks and the full compiler
suite. For executable increments, exercise the new path explicitly and verify
that unsupported requests still select the existing pipeline without changing
behavior. Test the routing boundary and prove that failures on the new path do
not fall back. Apply the checks below to migrated coverage as it lands, then
repeat them across all supported modes before removing the final old path.
Record coverage and remaining limitations with each increment.

- Verify semantic analysis leaves its input syntax unchanged, borrow checking
  leaves semantic data unchanged, and codegen leaves semantic and borrow results
  unchanged.
- Retain context-isolation tests, including overlapping LLVM contexts,
  destruction/recreation, concurrent lowering, nested aggregates, and different
  target layouts. Extend them for the new semantic identifiers.
- Exercise recursion, forward declarations, overloads, generic reuse, nested
  specializations, captures, conversions, constant evaluation, initialization
  order, interface dispatch, foreign calls, and exceptions.
- Preserve accepted and rejected ownership/lifetime cases, diagnostic locations,
  move behavior, destructor counts, early returns, loop exits, and exceptional
  cleanup.
- Test native executables, JIT, object/LLVM output, Moon production/import,
  existing Moon fixtures, cross-target layout checks, debug information, and
  exception traces. Report unavailable platform coverage explicitly.
- Test editor features, generic-instance source mapping, and useful diagnostics
  after incomplete or failed analysis.
- Run focused tests, then the full compiler suite. Measure performance only
  after builds/tests finish. Compare fixed-source baseline/generics and real
  projects before and after the migration, recording stage timings, wall time,
  and peak memory. Investigate repeatable regressions; no parallel-compilation
  speedup is claimed for this refactor.

Completion requires a syntax-only AST, a published read-only semantic program,
separate borrow results, semantic types without LLVM representations, and no
codegen dependency on AST annotations.

### Validation already recorded

- Persistent-ID assignment and terminology: build and all 110 focused identity,
  storage and Moon regression checks passed. Full CTest reported zero failures
  out of 3,969 enabled entries (eight skipped), with two disabled benchmarks.
  Coverage includes assignment before body completion, dependency notifications,
  stored-only reads, identity cycles, generated binder reuse, and regeneration
  of imported default methods. The interface inheritance and Moon JSON
  regressions found during the first full run were fixed and passed the final
  full run. Changed-line formatting, renamed references, local documentation
  links and whitespace checks passed. Logs: `../../build/persistent-id-build.log`,
  `../../build/persistent-id-focused.log` and `../../build/persistent-id-tests.log`.
  Native linking and test execution required sandbox escalation. No performance
  improvement is claimed; unavailable platform coverage is unchanged.

- Producer representation phase: compiler build and all 77 focused storage
  tests passed, including recursive reservations, absent/empty packs, persistent
  encodings, lifetime references, iteration, patterns, captures, construction,
  constant evaluation results and retained-template validation. Independent semantic header
  compilation, scoped C++ formatting, Markdown links and whitespace checks passed.
  Full CTest reported zero failures out of 3,955 enabled entries (eight skipped),
  with two disabled benchmarks. Logs: `../../build/semantic-representation-build.log`,
  `../../build/semantic-representation-focused.log` and
  `../../build/semantic-representation-tests.log`. Native linking and full-suite
  execution required sandbox escalation. Cross-target execution/linking, QEMU
  static linking, macOS dSYM and LLDB coverage remain unavailable. This is
  storage-only validation; no production migration or performance gain is claimed.

- Semantic storage review: build and all 42 focused tests passed. Regression
  tests first reproduced invalid constructor ownership, closure signatures and
  specialization kinds against the staged implementation. Validation now rejects
  those cases and self-specialization; valid constructor and closure cases pass.
  Full CTest reported zero failures out of 3,915 enabled entries (eight skipped),
  with two disabled benchmarks. Independent header checks, scoped formatting,
  document links and whitespace checks passed. Logs:
  `../../build/semantic-review-regressions.log` (expected failures before fixes),
  `../../build/semantic-review-build.log`,
  `../../build/semantic-review-focused.log`, and
  `../../build/semantic-review-tests.log`.
- Unavailable platform coverage includes cross-target execution/linking, QEMU
  static linking, macOS dSYM collection and LLDB stepping. Native test linking
  required sandbox escalation. The storage API is not yet used by the production
  pipeline; these results do not establish end-to-end migration correctness.

- Consumer inventory: audited analysis payloads, additional syntax-held semantic
  state, mutable registry/back references, driver ordering, serialization, and
  tooling. Documentation-only phase; no new runtime test or performance claims.
  Field coverage and local document links were checked.

- Backend/type decoupling: compiler build succeeded; CTest reported zero
  failures out of 3,873 tests, with eight skips and two disabled lexer benchmarks.
- After moving helpers into codegen and renaming accessors: build succeeded;
  all 232 selected type-lowering, ABI, and module tests passed.
- Local logs are under the workspace `build/` directory, two levels above this
  repository: `decoupling-build.log`, `decoupling-tests.log`,
  `layout-naming-build.log`, and `layout-naming-tests.log`.
- After review and cleanup: build succeeded; the full CTest run again reported
  zero failures out of 3,873 tests, with eight skips and two disabled benchmarks.
  Logs: `../../build/type-cleanup-build.log` and
  `../../build/type-cleanup-tests.log`. The concurrency test now synchronizes
  worker startup; enum payloads and class fields share storage lowering.
- No comparative performance measurements were completed for this refactor.

## Workspace and execution constraints

Read workspace and compiler `AGENTS.md` instructions before continuing. Run
compiler commands from this repository root, not the outer workspace root.
Limit builds and tests to at most half the available cores, with at least one:

```sh
cmake --build build -j"$(($(nproc) > 1 ? $(nproc) / 2 : 1))"
SUN_PATH="$PWD" ctest --test-dir build \
  -j"$(($(nproc) > 1 ? $(nproc) / 2 : 1))" --output-on-failure
```

Use the outer workspace `tmp/` for temporary inputs and `build/` for validation
logs. Only read-only Git commands are authorized; do not stage, commit, reset,
switch branches, or create PRs without an explicit request. Preserve local
changes in every checkout.

In this environment, the default ccache directory was not writable inside the
sandbox; builds used `CCACHE_DISABLE=1`. Native linking also needed an approved
sandbox escalation. If those limitations recur, use the tool approval mechanism
or a writable cache directory rather than changing source behavior. A header
was edited externally during one build; rebuilding against the updated working
tree resolved the resulting precompiled-header failure.

Remove completed action items from the remaining-work list as they land, and
retain implementation evidence separately. The next implementation should select
the first bounded executable increment under the migration rules above, using
the completed representation foundation and consumer inventory. Do not repeat
the completed LLVM/type separation or start parallel compilation.
