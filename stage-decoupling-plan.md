# Decouple Sun's compiler stages

Continuation plan and implementation handoff, December 7, 2026.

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
- Use direct replacement. Do not introduce a temporary annotated-AST-to-
  SemanticTree adapter or leave a permanent legacy consumer path.
- Preserve the current Moon wire format and existing bundle readability.
  Translate between separate syntax and semantic metadata at the serialization
  boundary instead of introducing a SemanticTree wire format.
- Keep language semantics, ownership and borrow rules, ABI, initialization
  ordering, diagnostics, and exception traces unchanged.

This applies to native executables, JIT, object and LLVM output, Moon libraries,
and tooling. Keep the existing backend partitioning and scheduling algorithms.

## Current implementation state

Inventory baseline: branch `separate_sun_types_from_llvm_layouts`, commit
`734c4fa4ed1252b7d16c9ad82ddcb2e528490118`. See the inventory’s
[verified branch baseline](stage-decoupling-inventory.md#verified-branch-baseline).

The backend/type boundary, consumer inventory, and initial semantic storage and
builder contracts have been implemented.
`sun::semantic_analysis::program::SemanticProgram` now owns resolved nodes,
declarations, types, source mappings and initialization records.
**The production pipeline does not construct this program yet.** Semantic analysis
still annotates the AST; borrow checking still writes move decisions onto AST
nodes. The full decoupling plan is not complete.

The completed [consumer inventory](stage-decoupling-inventory.md) maps current
fields and consumers to their future owners, including state outside analysis
payloads. Its [access index](stage-decoupling-access-index.md) records source and
test access sites. The next implementation phase is direct semantic production,
using the new storage foundation. The inventory remains the acceptance checklist
for expanding operation/type descriptions while migrating their producers.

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
local lifetime-bound cache keys, not portable identities. Migrating published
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
- Concrete `SyntaxId`, `NodeId`, `TypeId` and `DeclarationId` classes inherit
  program identity and table position from `RecordId`. `ProgramId` is a nonzero
  process-local integer allocated by an atomic counter that rejects exhaustion
  instead of wrapping. Table lookups check both program identity and bounds. Each
  concrete ID defines same-kind equality. The template tags and `StorageIdentity`
  factory are removed. Declaration indices remain session-local; existing
  `PortableDeclarationKey` values and declaration categories are reused without
  changing artifact spelling.
- Node, type and declaration reservations support recursion. Completion copies
  value-owned inputs, exposes only detached builder queries, and rejects repeated
  completion. Failed records cannot publish. Complete types can be interned;
  specialization lookup distinguishes an absent pack from a resolved empty pack.
  Lookup currently finds completed instances; the producer migration must also
  track reserved instances so recursive specialization can reuse their IDs.
- `publish()` validates completion, ownership, operand categories, signatures,
  selected fields/callees/slots, nominal ownership, portable and specialization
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

This is a storage foundation, not a second production pipeline or an AST adapter.
The producer migration must extend its record vocabulary for all inventoried
language cases (including lifetime contracts, iteration protocols, constant
images, full pattern and closure descriptions), validate serialized templates at
that boundary, and preserve existing portable type/specialization equivalence.
Do not infer that the initial record vocabulary already covers every Sun program.
Borrow results, checked handles, failed-analysis tooling snapshots, and resolver
integration remain with their corresponding consumer/driver migrations. The
current pipeline continues to run end to end while those replacements are built.

## Target stage contracts

### Syntax and semantic analysis

- Keep the AST responsible for source syntax, written type annotations,
  documentation, and source locations. Remove resolved types, declaration
  bindings, specialization instances, capture analysis, conversion decisions,
  and move flags from syntax nodes.
- Give syntax nodes session-local identities for source-to-semantic lookup.
  These must not become portable symbol or cache identities.
- Preserve syntax lowering as a separate preparation stage. Semantic analysis
  receives read-only prepared syntax and imported declaration inputs. Generated
  declarations and specialization results belong to its own builder.
- Introduce `SemanticProgram`, containing the SemanticTree, declaration and
  type tables, logical module membership, initialization order, and source
  mappings. Logical modules may span several files.
- Use program-owned storage and typed identifiers for semantic nodes,
  declarations, and types. Build through a mutable builder; publish through
  read-only interfaces with no mutable aliases.
- Reuse existing portable declaration, type, and specialization identity rules.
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

1. **Replace semantic production.** Migrate declaration collection, type
   resolution, body analysis, specialization, captures, global initialization,
   and generated helpers to construct semantic data directly. Include test
   runners and main-result adapters before publication.
2. **Replace downstream consumers.** Port borrow checking and codegen to their
   new inputs and integrate the existing backend type resolver. Keep LLVM
   generation, partitioning, optimization, and linking algorithms unchanged.
3. **Migrate driver, libraries, and tooling.** Replace analyzed-AST results and
   callbacks with explicit syntax/semantic outputs. Update compiler API
   documentation and tests with the implementation.
4. **Remove old coupling.** Delete AST analysis payloads, semantic setters,
   annotation-reset machinery, obsolete serialization hooks, and casts that
   bypass the new read-only contracts. Leave no permanent dual representation
   or legacy consumer path.

Direct replacement is one coordinated migration. Intermediate development
states may not compile, but the delivered change must work end to end. Do not
present the already completed type/backend work as completion of these steps.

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
  `type_registry.h`, and `semantic_pipeline.h`: session ownership, lazy type
  creation, specialization identity, and analysis pass ordering.
- `src/driver/pipeline/analysis.cpp`, `execution.cpp`, and `main_entry.cpp`:
  lowering, import preparation, portable identities, generated entry points,
  borrow checking, metadata callbacks, and emission order.
- `src/borrow_checker/borrow_checker.cpp`: existing move annotations and
  speculative match-move discovery, which must not mutate published input.
- `src/moon_bundling/metadata_extractor.cpp` and `src/serialization/`:
  serialization of generic source and semantic metadata.
- `src/lsp/`: current reads of annotated syntax for editor features.

## Validation and acceptance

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
retain implementation evidence separately. The next chat should begin with
direct semantic production using the storage foundation, completed inventory and
its representation requirements. Do not repeat the
completed LLVM/type separation or start parallel compilation.
