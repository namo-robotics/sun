# Decouple Sun's compiler stages

Migration and final review complete, updated December 17, 2026.

## Goal and agreed scope

Replace the annotated-AST pipeline with explicit stage outputs:

**Source → syntax AST → SemanticProgram → LLVM**, with read-only borrow
validation required by the driver before code generation.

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
- Preserve the existing semantic-analysis architecture too. Change the output
  of SemanticAnalyzer and its cooperating handlers; do not introduce a separate
  analyzer or evaluator for a language subset. Temporary annotations may remain
  while existing handlers and consumers are migrated. Do not implement a later
  annotated-AST-to-semantic-tree conversion pass.
- Preserve the existing codegen architecture. Migrate CodegenVisitor and its
  cooperating generators to walk semantic nodes, sharing CodegenState, function
  registration, scope handling, the LLVM builder, resolver and debug information.
  Do not grow a parallel SemanticEmitter backend. Temporary AST entry points
  remain only for features whose semantic producers have not migrated.

This applies to native executables, JIT, object and LLVM output, Moon libraries,
and tooling. Keep the existing backend partitioning and scheduling algorithms.

## Current implementation state

The migration and requested boundary corrections are complete.
`SemanticAnalyzer` creates and owns its builder at the start of semantic-program
analysis. Existing handlers construct records during traversal, with temporary
construction state stored directly on the analyzer. `ProgramOutput` is removed.

One `DeclarationId` identifies each declaration across frontend registration,
semantic construction, borrow checking and code generation. Each declaration
table keeps its own storage positions private. Published records preserve the
frontend ID; there is no declaration-ID translation map. IDs allocated in
independent analysis sessions remain distinct, and table lookups reject foreign
identities. Persistent artifact identities retain their existing behavior.

`BorrowChecker::check(const SemanticProgram&)` validates without mutation or
ownership transfer. Codegen consumes `const SemanticProgram&`, with the driver
requiring successful checking before emission.

All compiler and editor paths use the existing semantic producer. Syntax retains
written declarations and persistent import metadata. Frontend analysis facts and
instantiated syntax belong to the analysis session. Published semantic output
owns its operations, declarations, types, sources, constants, and startup order.

The AST analysis payload hierarchy, semantic getters and setters, reset APIs,
legacy borrow checker, backend AST entry points, frontend backend-type overloads,
and version router have been removed. There is no annotated-AST adapter, separate
subset analyzer, separate backend, or fallback compilation path.

The same pipeline covers native executables, JIT, object and LLVM output, Moon
libraries, generated test runners, and editor analysis. Existing language rules,
ABI layouts, diagnostics, native partitioning, and worker scheduling are retained.

## Ownership and stage boundaries

| Owner | Data and responsibility |
| --- | --- |
| Syntax | Written names, type annotations, capture clauses, source positions, and persistent imported declaration metadata |
| Frontend declaration table | Shared declaration and binder identities allocated at registration, indexed by stable source identity |
| SemanticAnalyzer | Direct ownership of SemanticProgramBuilder and temporary construction context |
| ExpressionFacts | Inferred types, selected declarations, computed names, return conversions, match decisions, and global initializer results |
| PrototypeFacts | Resolved signatures, variadic arguments, captures, and specialization bindings |
| SemanticAnalysisState | Frontend tables, nominal type registry, and instantiated class and function syntax |
| SemanticProgram | Validated immutable operations, ownership effects, declarations, types, source mappings, constants, and initialization order |
| SemanticSnapshot | Completed records from interrupted analysis, with optional lookups; cannot enter code generation |
| BorrowChecker | Read-only validation of published operations, ownership effects, and lifetimes |
| CodegenState | LLVM context, target layouts, emission state, and backend caches keyed by semantic IDs |
| Editor document | Original syntax and independently owned complete or interrupted semantic records |

Handlers construct semantic operations directly while resolving source. Moon
serialization combines source/template syntax with selected semantic metadata at
the boundary. The syntax wire format carries persistent identities, never local
session IDs. Reusing source syntax across independent sessions does not reuse
analysis results.

## Verification

Final verification after direct builder ownership and shared declaration IDs passed:

- The default build passed, including the compiler, language server, test
  binaries, Moon libraries, cross-target standard-library bundles, and generated
  library runners (`tmp/shared-declarations-build.log`).
- The full compiler suite reported zero failures across 4,263 enabled entries:
  4,255 passed and eight platform-specific checks were skipped. Two benchmark
  entries remain disabled (`tmp/shared-declarations-suite.log`).
- The generated standard-library runner passed all 528 tests
  (`tmp/shared-declarations-stdlib-tests.log`), and the TLS runner passed all 14 tests
  (`tmp/shared-declarations-tls-tests.log`).
- Regression coverage verifies ownership transfers exist before checking and
  remain unchanged after repeated checks. Explicit destructor cleanup is also
  present before checking and is consumed directly by codegen. Existing native,
  JIT, Moon, moves, match payloads, capture, unsafe storage, cleanup, diagnostics,
  and editor tests passed.
- Declaration regressions verify that a variable retains its frontend ID in
  published records and storage operations, generic instances preserve their
  identities, and independent tables reject foreign IDs. Persistent-ID, import,
  recursive declaration, and loop-move diagnostics passed.
- Final dependency searches found no ProgramOutput, declaration-ID translation
  helper, or borrow-checker types in codegen. Declaration storage no longer treats
  IDs as table positions. `git diff --check` passed.

Ownership effects are completed by semantic construction before immutable
publication. Borrow checking retains its loan, move-validity, initialization,
and lifetime checks but produces no codegen data. Match consumption follows
payload transfers; unsafe stores preserve the distinction between borrowed byte
copies and owned transfers. The driver owns the program throughout validation
and emission.

Concrete Moon class fields, interface fields and method signatures, and enum
payloads export resolved semantic types. Named array sizes remain covered by
regression tests. Source annotations remain unchanged by resolution.

Declaration registration and identity management now live in one
`DeclarationRegistry`, owned by `SemanticAnalysisState` and used by semantic construction.
Each entry holds source information and its optional persistent key. The registry
owns ID allocation, import lookup, specialization inputs and generated-member
identity derivation. No stage translates declaration handles.

The separate frontend `DeclarationTable`, `DeclarationIdentityRegistry`, and
`DeclarationIdentityTable` APIs are removed. Publication copies assigned keys onto
immutable semantic declaration records. The published program's declaration table
only stores semantic records; it has no allocation or identity-assignment machinery.
Programs and interrupted editor snapshots outlive analysis independently. Codegen
requests symbols and artifact metadata directly from the program by declaration ID.

Structural type encodings remain type metadata. Publication refreshes their caches
when frontend registration assigns a previously missing declaration key. Regression
coverage verifies import reuse, owned editor snapshots, publication independence,
nested nominal arguments, shared frontend/builder handles, rejected identity
changes, late assignments reaching type metadata, and registry keys taking
precedence over caller-supplied record metadata.

Implementation, documentation and verification are complete:

- The default build passed, including compiler, language server, generated library
  runners and cross-target bundles (`tmp/declaration-registry-build.log`).
- The full suite passed: 4,263 passing entries, eight platform-specific skips,
  two disabled benchmarks and zero failures (`tmp/declaration-registry-suite.log`).
- The included standard-library runner passed all 528 tests, and TLS passed all
  14 tests (`tmp/declaration-registry-stdlib-tests.log` and
  `tmp/declaration-registry-tls-tests.log`).
- Eight registry regressions cover the ownership and identity behavior described
  above. Existing import, specialization, borrow-checking, codegen and editor
  regressions also passed.
- Final searches found no old frontend declaration-table accessors or separate
  identity classes in source, and no mutable registry dependency in codegen.
  `git diff --check` passed.

There are no remaining implementation or verification tasks for this migration.

Builds and tests run sequentially because they share generated Moon artifacts.
The [access index](stage-decoupling-access-index.md) describes the final ownership
boundaries. The [original inventory](stage-decoupling-inventory.md) remains a
historical record of the starting architecture.

## Deferred work outside this migration

Independent LLVM unit generation, parallel frontend analysis, and incremental
caching remain separate projects. Existing native compilation workers are
preserved. These deferred projects are not requirements for this migration.

## Final review and cleanup

Reviewed the complete local migration by boundary: syntax and frontend facts,
registry and publication, ownership and borrow checking, LLVM emission, Moon
serialization, driver and editor consumers, tests and documentation.

- Fixed rebinding an existing persistent key without changing its bundle owner.
- Allowed imported and generated source records to attach to an identity reserved
  earlier, preserving its declaration handle. Imported modules also enter module
  lookup so reopening them reuses the same handle.
- Fixed ownership publication for borrowed raw-store operands wrapped in blocks
  or evaluation nodes. Borrow checking now uses that published transfer decision
  instead of independently classifying the source.
- Split direct semantic-construction methods into types, declarations,
  expressions, calls and control flow, keeping the same analyzer and builder.
- Removed unused helpers and includes, simplified serializer access and test
  setup, and corrected obsolete architecture documentation and comments.
- Added five focused regression tests; all passed. The full suite caught a
  missing transfer guard in the raw-store cleanup, which was corrected before
  final verification.

Final verification passed:

- The default build completed successfully
  (`tmp/migration-review-final-build.log`).
- The complete suite finished with 4,268 passing entries, eight platform-specific
  skips, two disabled benchmarks and zero failures
  (`tmp/migration-review-final-suite.log`). This includes all five new regressions.
- The standard-library runner passed all 528 tests, and TLS passed all 14 tests
  (`tmp/migration-review-stdlib-tests.log` and
  `tmp/migration-review-tls-tests.log`).
- Source audits found no removed frontend table or identity APIs, no checked
  program wrapper, and no AST or analysis-session dependencies in codegen or
  borrow checking. `git diff --check` passed.

No migration review or verification tasks remain.

## Production analysis entry point

Removed the test-only analysis entry point. Production and test callers now use
the same `analyzeProgram()`, returning an owned `SemanticProgram` after semantic
construction, validation and publication. Tests that inspected an intermediate callback now check completed
source/import identities or an actual deferred-body error.

The build and full suite passed: 4,268 passing entries, eight platform-specific
skips, two disabled benchmarks and zero failures
(`tmp/production-analysis-build.log` and `tmp/production-analysis-suite.log`).

## Encapsulated construction state

`SemanticAnalysisState` groups the builder, unfinished semantic records,
syntax mappings and traversal stacks in its `construction` member. Replacing
that group after publication or a diagnostic replaces the manual field-by-field
reset list. The builder borrows the registry owned by the same state.

The build and full suite passed: 4,268 passing entries, eight platform-specific
skips, two disabled benchmarks and zero failures
(`tmp/semantic-analysis-state-build.log` and
`tmp/semantic-analysis-state-suite.log`).

## Unified analysis working state

Removed `AnalysisResults` and consolidated its registry, frontend types,
expression facts, prototype facts and instantiated syntax into
`SemanticAnalysisState`. Its `construction` group owns the builder and temporary
semantic mappings. The analyzer borrows that group from the same state shared
with its context; it no longer owns a separate construction state.

Publication and errors clear construction data while preserving frontend facts
for library export and session inspection. Updated editor lifetime tests verify
cleanup on both paths before querying independently owned output after the
frontend is destroyed. Codegen and borrow checking retain no state dependency.

The build and full suite passed: 4,268 passing entries, eight platform-specific
skips, two disabled benchmarks and zero failures
(`tmp/consolidated-analysis-state-build.log` and
`tmp/consolidated-analysis-state-suite.log`). `git diff --check` passed.

## Direct persistent identity assignment

Removed the declaration-ready callback from the analyzer and declaration identity
pass. `prepareDeclarations()` receives the artifact hash and directly assigns
persistent IDs after registration, before naming and global registration. The
execution order is unchanged, and the preparation test now checks the pass output
directly.

The build and full suite passed: 4,268 passing entries, eight platform-specific
skips, two disabled benchmarks and zero failures
(`tmp/direct-identity-assignment-build.log` and
`tmp/direct-identity-assignment-suite.log`).

## Imported contracts completed on first use

Import preparation registers frontend lookup information without emitting all
imported semantic records. First use of a type, function or global constructs its
contract and required dependencies. Active recursive requests reuse reservations;
completed requests reuse their records. Unused declarations and unused imported
specialization bodies stay outside the semantic program.

Class conformance metadata is constructed when its interface implementations are
resolved. Specializations track unfinished frontend signatures explicitly so
recursive lookup cannot complete dispatch metadata prematurely. Imported ABI
assertions remain mandatory uses and retain their required type records.

Removed the final nominal-definition discovery sweep from `analyzeProgram()`.
Imported completion lives in `construction/imports.cpp`; publication seals source
records and validates completeness without discovering more nominal definitions.

Five regressions cover first-use interface completion, recursive contracts,
inherited class contracts, generic interfaces, and unused imported specialization
bodies. The default build passed, including standard-library and TLS bundles
(`tmp/lazy-import-build.log`). The full suite passed: 4,273 passing entries, eight
platform-specific skips, two disabled benchmarks and zero failures
(`tmp/lazy-import-suite.log`). `git diff --check` passed.
