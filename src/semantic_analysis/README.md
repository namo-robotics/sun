<!--
Agents: Maintain this README using the following structure:
- Overview (concise)
- Architecture at a glance
- High-level flow of operations
- Core Data Structures

Use at most one succinct paragraph per operation or data structure.
Update existing descriptions; link elsewhere for implementation details and history.
-->

# Semantic analysis

## Overview

`SemanticAnalyzer` resolves names and types, prepares declaration contracts,
checks bodies, and evaluates constants. It turns source and imported syntax into
an immutable [`SemanticUnit`](program/README.md) for borrow checking, code
generation, serialization, and tooling. Interrupted analysis can instead produce
a snapshot of completed records for editor queries.

## Architecture at a glance

```mermaid
flowchart LR
    Syntax["BlockExprAST"] --> Analyze["SemanticAnalyzer<br/>analyzeProgram()"]
    Analyze --> Program["SemanticUnit"]
    Analyze -.-> Error["SunError"]

    classDef input fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef operation fill:#ffedd5,stroke:#ea580c,stroke-width:2px,color:#431407
    classDef output fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef failure fill:#fee2e2,stroke:#dc2626,color:#7f1d1d
    class Syntax input
    class Analyze operation
    class Program output
    class Error failure
```

The analysis session owns mutable scopes, construction inputs, registries, and
generated syntax. Declaration and type local IDs connect lookup results to their
canonical records. Published units own isolated records and remain usable after
frontend state is released. Persistent IDs identify declarations and types across
artifact boundaries.

Preparation and body checking run serially. Specialization requests are
serialized through the specializer. Scope construction and registry mutation
do not yet support concurrent module analysis.

Parsed files retain a distinct `SourceFileAST`, using the block body API without
introducing a runtime block or namespace. Program assembly keeps these nodes and
their original module fragments. Registration prepares each file environment;
later traversals enter it and reuse registry module identities across fragments.
File-list compilation preserves its historical module-first initialization order
through a separate traversal of the retained syntax. String compilation keeps
source order. Neither policy changes AST ownership.

## High-level flow of operations

```mermaid
flowchart TB
    subgraph Inputs["Inputs"]
        direction LR
        Source["Source syntax"]
        Libraries["Moon library contracts"]
    end

    subgraph Analysis["SemanticAnalyzer"]
        direction LR
        subgraph Operations["Operations"]
            direction TB
            Analyze["analyzeProgram()"] --> Prepare["importMoonLibraries()"]
            Prepare --> Register["registerDeclarations()"]
            Register --> Bind["bindUsingStatements()"]
            Bind --> Merge["mergePartialClasses()"]
            Merge --> Collect["collectDeclarations()"]
            Collect --> Constants["evaluateConstants()"]
            Constants --> Bodies["analyzeBodies()"]
            Bodies --> Globals["evaluateGlobalInitializers()"]
            Globals --> Assertions["checkLibraryAssertions()"]
            Assertions --> Publish["SemanticUnitBuilder::<br/>finishProgramConstruction()"]
        end

        subgraph Session["Shared state via AnalysisContext<br/>AnalysisState"]
            direction TB
            Declarations["DeclarationRegistry"]
            Types["TypeRegistry"]
            Specializer["GenericSpecializer"]
            Declarations ~~~ Types ~~~ Specializer
        end
        Operations <-->|read and update| Session
    end

    subgraph Outputs["Outputs"]
        direction LR
        subgraph Published["Successful analysis"]
            Unit["SemanticUnit"]
        end
        subgraph Interrupted["Interrupted analysis"]
            direction TB
            Failure["Diagnostic"]
            Failure -.->|partial output requested| Snapshot["SemanticSnapshot"]
        end
    end

    Inputs --> Analysis
    Analysis --> Published
    Analysis -.-> Interrupted

    classDef input fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407
    classDef output fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef failure fill:#fee2e2,stroke:#dc2626,color:#7f1d1d
    class Source,Libraries,Declarations,Types,Specializer input
    class Analyze,Prepare,Register,Bind,Merge,Collect,Constants,Bodies,Globals,Assertions,Publish operation
    class Unit,Snapshot output
    class Failure failure
    style Inputs fill:#eff6ff,stroke:#2563eb,color:#172554
    style Analysis fill:#fff7ed,stroke:#ea580c,color:#431407
    style Operations fill:#fff7ed,stroke:#ea580c,color:#431407
    style Session fill:#eff6ff,stroke:#2563eb,color:#172554
    style Outputs fill:#f8fafc,stroke:#64748b,color:#334155
    style Published fill:#f0fdf4,stroke:#16a34a,color:#14532d
    style Interrupted fill:#fef2f2,stroke:#dc2626,color:#7f1d1d
```

Solid arrows show execution order and data access; dashed arrows show failure
and optional partial output. Blue marks inputs and shared state, orange marks
analysis operations, green marks output, and red marks failure. The state is
grouped inside the analyzer to show its use via `AnalysisContext`; it is shared
and can outlive the analyzer.

`SemanticAnalyzer::analyzeProgram()` enables construction and calls `runPhase()`
for each phase in order. Those phases invoke the following methods:

1. `importMoonLibraries()` registers declaration records from already loaded Moon
   libraries, validates their dependencies, prepares their scopes and types, calls
   `bindUsingStatements()` and `mergePartialClasses()` for their bodies, and
   collects their contracts.
2. `registerDeclarations()` assigns source declaration local IDs and original
   persistent IDs, prepares names, and registers globals and nominal types.
3. `bindUsingStatements()` establishes using bindings in the source scopes.
4. `mergePartialClasses()` attaches partial methods to their primary classes.
5. `collectDeclarations()` resolves available contracts and records dependencies
   for pending declarations. Specialization bodies are queued for later checking.
6. `evaluateConstants()` calls `resolvePendingDeclarations()` to resolve required
   constants and contracts, analyzing prerequisite bodies as needed. It reports an
   error if declarations remain pending.
7. `analyzeBodies()` drains queued specializations, runs `BodyAnalysisPass`, then
   calls `analyzeQueuedSpecializations()` again for newly discovered work.
8. `evaluateGlobalInitializers()` runs `GlobalInitializerEvaluationPass` and passes
   its decisions to `SemanticUnitBuilder::constructGlobalInitialization()`.
9. `checkLibraryAssertions()` visits Moon library scopes and calls `analyzeExpr()`
   for their top-level assertion calls.
10. The publication phase calls `PersistentDeclarationId::assignOriginals()` for
    remaining original declaration identities, then
    `SemanticUnitBuilder::finishProgramConstruction()` to finish selected records,
    validate the semantic graph, and publish an isolated `SemanticUnit`.

`prepareGenerated()` registers generated declarations on demand during analysis.
The builder constructs records throughout these phases, not only at publication.
Deferred work uses its recorded definition scope and source file, preserving
visibility, shadowing, and file-local using statements.

On failure, `analyzeProgram()` discards queued specializations, calls
`takeConstructionSnapshot()` if partial output was requested, and rethrows the
exception. The driver runs borrow checking before code generation after successful
publication.

## Core Data Structures

### AnalysisState

[AnalysisState](analysis_state.h) owns session-wide declaration
and type registries, the retained lexical tree, expression facts, construction
inputs, and the specializer.
Analyzers share this state; published output retains its own records.

### AnalysisContext

[AnalysisContext](analysis_context.h) tracks one analyzer's active scope, class,
source file, diagnostic stack, and analysis flags. Guards restore that position
on success or failure. Contexts share the session's lexical tree and builtin
bindings. Definition and parameter scopes remain alive after their creating
context is destroyed.

Construction remains serial. The [parallel compilation plan](../../parallel-module-compilation-plan.md#scope-ownership-and-name-lookup)
keeps one session-owned scope tree, with immutable shared lookup bindings and
one constructing task per body or specialization scope. A specialization scope
is retained beneath the template's definition environment even when another
module's task checks it. Scope ancestry does not grant another task write access.

Child collections are private. `retainChild()` synchronizes attachment with a
per-parent mutex and establishes the parent link before releasing the lock.
`getChildrenSnapshot()` returns a snapshot of retained child references. This
protects collection access, not mutable child contents; debug dumps run after
analysis finishes. Existing file and module preparation calls reuse retained
scopes without rewriting structural indexes. File/module preparation remains
serial. Before body analysis drains specializations, `freezeLookupBindings()`
freezes using bindings throughout the retained tree. The frozen root also guards
the session's file and module indexes.
Using statement and binding storage is private; lookup receives const bindings,
and registration rejects new entries after freezing. Repeated registration of an
identical using binding remains a read-only operation. Freezing requires exclusive
access to scope contents; it is not a concurrent publication operation. New child
scopes can still construct their own using bindings until explicitly frozen.

Existing file and module environments remain reusable, while new file fragments
and module metadata preparation are rejected in frozen scopes. Module creation
checks the root's freeze state before registering names or updating shared
fragment indexes, including when called from a newly attached body scope. The
session also rejects new file-index entries after its root is frozen. New body
and specialization children can still construct their own lexical bindings.
`ParameterScope` owns private type and lifetime maps and guarded mutation APIs;
`LexicalScope` traverses parameter environments for lookup and recursive freezing.
Declaration construction data retains a `ParameterScope*`. Frozen parameters
reject new or changed bindings but allow identical bindings to be reused. Type
bindings erase caller-relative lifetime names; lifetime bindings retain their
kind and parameter local ID. Class specializations and generic bodies create
explicit parameter environments beneath their definition scopes. Partial-member
preparation copies bindings only when recreating parameter environments. New
parameter children remain mutable until explicitly frozen.
This boundary does not freeze registry bindings or other lexical names.

Guards for other lookup bindings, task-private construction data, and synchronized
registry publication are still required before enabling body workers.

### LexicalScope

[LexicalScope](lexical_scope.h) represents lexical names and relationships,
including modules, invisible file environments, and generic bindings. Each scope
borrows its session's `DeclarationRegistry`; the session must outlive the tree.
`AnalysisState` indexes `FileScope` pointers by source-file local ID. The session
root owns them through the lexical tree; ordinary scopes have no file map.
`prepareFileScope()` and `getFileScope()` explicitly select these root-owned files.
Each file scope retains its own module fragments, including the content-hash
modules that separate imported artifacts. There is no separate `ImportScope`.
`prepareModuleFragment()` and `getModuleFragment()` select the same logical module
in a specific file, preserving its enclosing fragments and artifact boundary.
The session also owns the module-fragment index keyed by module declaration
local ID and source-file local ID, and the explicit qualified-path index.
`getModuleFragment()` and `findModuleFragment()` require an exact pair;
`findModuleFragmentForLookup()` explicitly allows another file's fragment when
reading shared module declarations. Neither read creates scopes or bindings.
Scopes reach these indexes through their session-owned root; the root retains a
borrowed session reference rather than owning another copy of the indexes.
Aliases select the same fragment for a module/file pair without changing its
lexical parent or adding another owning edge to the tree.

Partial-member preparation constructs class and parameter ancestry beneath the
member's file fragment, copying its type and lifetime bindings. Declaration
construction data retains the resulting definition scope and its original
preparation scope, so repeated registration reuses that environment. Bodies and
specializations enter the recorded definition environment directly.
Each scope owns a lexical-only `LexicalScopeBindings`: variable bindings,
declaration views, generic, nominal and alias names, type parameters, and
lifetime bindings. Separate private collections retain child scopes.
`getDeclaredModuleChildren()` exposes the fragments declared in that lexical
scope; each fragment retains its parent and canonical module local ID. Scopes
cannot be copied because their lookup references belong to that environment.
Fragments of the same logical module share a module local ID and borrow the
registry's `ModuleFrontendBindings` for variable views.
Concrete and generic function, nominal type, and global-variable names use
canonical module bindings. Prepared global views are keyed by declaration local
ID; locals and parameters stay in lexical name maps. Lexical overloads remain in
their scope's `FunctionLookupIndex`. Concrete nominal lookup selects the local ID
from module or lexical bindings, then reads the canonical view from the borrowed
`TypeRegistry`. Its non-creating reads distinguish identity lookup from resolved
declaration contracts; scopes retain no concrete nominal view maps.

Generic nominal lookup returns declaration local IDs, selected using the
record's kind and type binders. Concrete classes with generic methods retain
that fact on the class record. There are no separate `Generic*Info` views or
template tables. Specialization reads borrowed syntax and retained definition
scopes from `AnalysisState::declarations`, whose `DeclarationConstructionData`
already owns those references. Source constraints come from that syntax, and
source names use the existing declaration naming facts. These frontend inputs
stay outside published declaration records. Symbol queries use the same scope
lookup APIs. Module storage contains no lexical name maps, using bindings,
parents, or children and is excluded from published units. Canonical module
names continue to use the registry's module-name index. Definitions and
function scopes retain their defining fragment, including when another analyzer
performs deferred work. Partial-class members retain their source file while
preserving the enclosing class and parameter environment.

`currentScope().lookupVariable(name)` derives the requesting module and file from
its starting scope. It keeps that origin while following using bindings or resolving a
qualified name. A use-site location is optional for diagnostics; the context's
`lookupVariable` wrapper supplies it. Internal variadic names such as `args.0`
remain literal lexical bindings. Callable and type APIs still use `AccessContext`
for contract, syntax, and diagnostic services; their visibility filters retain
the lexical lookup origin independently of that context. Renamed callable using bindings
select overloads using the source name in their retained using binding.

`AnalysisContext::currentScope()` returns the active lexical scope by reference,
with const access through a const context. Source-file guards select an already
prepared file or module fragment at namespace entry. Scope switches likewise
require existing file scopes when entering the global scope. Failed navigation
leaves the active scope and source file unchanged.

Type registration calls `prepareScopeForFile()` to obtain the existing or newly
prepared scope, then explicitly enters it with `ScopeSwitchGuard`.
`SourceFileGuard` records the source-file local ID after that entry. Preparation
itself never changes the current scope or file; an already selected file,
including local declaration scopes, is reused. Session construction prepares the
default file. Registration selects the file at each source-file node, rather
than for every declaration. Module bodies inherit the enclosing file.

`createAndEnterScope()` creates a child scope and makes it current;
`enterScope(scope)` enters an existing scope. Ordinary scope exit follows the
parent link. File nodes do not contribute
to qualified names or private access rules. Module navigation resolves shared
module identities through the registry and selects a retained fragment, while
name lookup reads that module's shared bindings. It never searches another
fragment's using bindings or body scopes. Scopes do not retain an analyzer, and name
lookup remains in scopes.

Declaration parameter scopes bind lifetime names to their declaration local IDs
before signature or body checking. `prepareDeclarationParameterScope()` creates
the environment and populates its bindings; `getDeclarationParameterScope()`
requires an existing environment and leaves its bindings unchanged. Generated
callables prepare their environments before exposing contracts or queueing bodies.
Nested lambdas inherit enclosing bindings; siblings and unrelated requesters
cannot see them. Class and interface members
have an implicit receiver lifetime binding named `this`, separate from the
receiver value. User declarations cannot redeclare that reserved name. Semantic
construction uses the same lexical lookup, preserving selected local IDs in
`LifetimeUse` without making lifetimes part of canonical type identity.

| Supporting type | Purpose |
| --- | --- |
| [VariableInfo](lexical_scope.h) | A variable binding's type, declaration local ID, mutability, and access rules. |
| [FunctionLookupIndex](lexical_scope.h) | Lexical callable declaration local IDs indexed by name and overload signature. |
| [CallableSignature](call_analysis/callable_signature.h) | Parameter types used to distinguish overloads. |

### DeclarationRegistry

[DeclarationRegistry](declaration_registry.h) owns canonical declaration records,
local and persistent identities, and declaration readiness. It connects syntax,
reopened modules, and imported identities to their registered declarations.
Explicit module-name bindings map a module local ID and source name to candidate
declaration local IDs. Nominal, alias, function, and global-variable registration
and lookup use this index for module and root names; lexical names stay in scopes.
Prepared alias targets live in `AnalysisState`, keyed by declaration
local ID, so separate analyzers reuse the same result. Concrete callable lookup
selects the name's registry candidates and compares prepared parameter types in
the lexical scope. Replacing a forward declaration preserves its overload
position. Global-variable lookup selects prepared views by declaration local ID
from the same index. Bare and qualified names share one metadata view, and scope
dumps copy those views for display. Frontend views remain excluded from published
units; publication retains the canonical global bindings and records.
Generic callable registration marks the declaration as a template before
contract preparation; generic lookup selects explicitly bound function templates.
Reserving a record, including a specialization, does not introduce a source-visible
name. Publication and interrupted snapshots retain independent bindings only for
records present in their selection.

`DeclarationState` distinguishes a usable contract (`Declared`) from a completed
definition (`Defined`). A function's signature remains readable while its body is
being checked (`Defining`); failed declarations are rejected by ready-contract
queries.

### TypeRegistry

[TypeRegistry](type_registry.h) owns canonical type records, reservation and
completion state, structural interning, persistent type IDs, and frontend nominal
views. Equal descriptions, such as `array<i32, 4>`, share a type local ID.
Nominal lookup maps a declaration local ID directly to its type local ID.
Structural lookup uses a separate hash index and checks complete descriptions
to resolve collisions. `findType` selects the index without reserving a new
local ID; interning and publication's duplicate checks use the same lookup.
Interning rejects conflicting descriptions for an existing nominal declaration.
Completion rejects a second type local ID for an existing nominal declaration
or structural description, leaving the rejected reservation unchanged.

Type references remain valid as the registry grows. Published units and snapshots
receive isolated registry copies without frontend caches. The builder coordinates
identity dependencies involving both types and declaration specializations.

### DeclarationRecord

[DeclarationRecord](declarations/records/declaration_record.h) is the common base
for canonical declarations. Records retain identity, ownership, provenance, and
definition metadata. Concrete record kinds describe functions, variables, classes,
interfaces, enums, and their members.

| Record family | Contract |
| --- | --- |
| [TypedDeclarationRecord](declarations/records/typed_declaration_record.h) | Canonical type and lifetime requirements. |
| [GenericDeclarationRecord](declarations/records/generic_declaration_record.h) | Generic binders, template information, and specialization identity. |
| [CallableDeclarationRecord](declarations/records/callable_declaration_record.h) | Callable signature, explicit parameters, separate method receiver, captures, and source lookup facts. |

Callable bodies and global initializer operations are stored separately from
these declaration contracts.

### TypeRecord

[TypeRecord](program/type.h) describes a resolved language type using local IDs
rather than frontend pointers. It records structural relationships, callable
effects, and layout requirements independently of LLVM representations.

### Construction and checking data

These structures support analysis and are not retained as mutable aliases in
published output.

| Type | Purpose |
| --- | --- |
| [DeclarationConstructionData](analysis_state.h) | Syntax and definition context used by immediate and deferred declaration work. |
| [ClassConstructionData](analysis_state.h) | Readiness of class fields and method signatures. |
| [CallableAnalysisState](callable_analysis_state.h) | Unfinished callable inputs until a canonical contract is prepared. |
| [CallableInputs](lexical_scope.h) | Temporary signature view used for checking calls and overloads. |
| [Capture](capture.h) | A lambda's selected enclosing binding and capture mode. |
| [ExpressionFacts](expression_facts.h) | Checked types, selected declarations, and other decisions associated with syntax. |
| [SourceConstructionState](program/builder/source_construction_state.h) | Temporary source mappings and pending operation construction. |

[RecordState](program/record_state.h) tracks whether a type or operation is
reserved, complete, or failed. It describes construction readiness; declaration
contracts use the richer `DeclarationState` lifecycle described above.

### GenericSpecializer

[GenericSpecializer](specialization/generic_specializer.h) owns generated syntax
and reuses concrete instances requested with the same template and arguments.
Requests reserve or reuse their declaration local ID before checking argument
counts, constraints, or recursive contracts. Nominal requests inspect that
entry's preparation state to reuse an active or ready instance. Validation
failures stay attached to the reserved request and are rethrown on reuse.
Callables without concrete arguments or supplied variadic packs remain deferred.

Specialization queues group declaration local IDs by their definition's module.
Each `SpecializationEntry` retains syntax, preparation state, failure, receiver
context, and the requester responsible for its body. Later requesters reuse the
contract without taking over body analysis. Collection-time bodies and unused
imported bodies remain unclaimed until needed. Requesting contexts and defining
scopes must outlive deferred work.

A drain checks only its analyzer's bodies and eligible unclaimed bodies, using
the definition's lexical parameter scope. Lifetime lookup follows scope parents;
it does not inherit the requester's binders or reconstruct a context-wide name
list. An optional module filter selects definition ownership;
it does not change analysis responsibility. `analyzeQueuedSpecializationBatch()`
processes one pending batch in registration order. Newly discovered bodies wait
for the next batch; other requesters' bodies and unused imported bodies remain
pending. `analyzeQueuedSpecializations()` repeats until no selected work is
eligible. Module queries include all pending requesters, and queue emptiness
alone is not a completion barrier. Failure discards owned and pending work
across requesters.

The service lock still serializes contract requests and body analysis. Private
specialization contexts and concurrent publication are required before C can read
a contract while B checks its body. Imported definitions retain their recorded
module; synthetic import owners and worker dispatch are not implemented.

Instance queries use a template-declaration index of retained syntax instead of
scanning every specialization. They return independent maps under the service
lock, omit reservations without syntax, and preserve declaration local ID order.
Retained syntax remains available for diagnostics after body analysis fails.

| Supporting type | Purpose |
| --- | --- |
| [SpecializationKey](specialization/specialization_key.h) | Template, enclosing instance, and semantic arguments used to find an instance. |
| [SpecializationIdentity](specialization/specialization_identity.h) | Structural inputs used to derive a specialization's persistent ID. |
| [IdentityType](specialization/specialization_identity.h) | A type argument's identity description, including references to nominal declarations. |
| [LibraryDeclarationIdentity](declaration_id.h) | Imported persistent identities mapped to the current session's local IDs. |

### Constants and initialization

[ConstantValue](constants/constant_value.h) represents a typed compile-time value.
[GlobalInitRecord](constants/global_init.h) records whether a global has a computed
initial value or requires startup code. Initialization order is retained in the
published unit.

### SemanticTree

[SemanticTree](program/semantic_tree.h) owns resolved operations addressed by node
local IDs. Each [SemanticNode](program/nodes/semantic_node.h) describes an operation
such as a call, load, or branch. [SourceOrigin](program/source.h) associates records
with source locations and generated-instance context.

### SemanticUnit

[SemanticUnit](program/semantic_unit.h) is the immutable result consumed by later
compiler phases. It owns selected declaration and type registries, operations,
callable bodies, global initializers, source mappings, and ownership information.
See the [semantic storage guide](program/README.md) for their contracts.

### SemanticSnapshot

[SemanticSnapshot](program/semantic_snapshot.h) owns partial results after analysis
is interrupted. Its queries distinguish completed records from unfinished or
failed work. It supports editor queries but cannot be passed to borrow checking
or code generation as a completed unit.
