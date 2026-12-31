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
checks bodies, and evaluates constants. It returns read-only `ProgramAnalysisResult`
results. The driver then runs `SemanticUnitBuilder::build` as a separate pass to
construct an immutable [`SemanticUnit`](program/README.md). Interrupted checked
results can produce a partial snapshot for editor queries. Analysis owns all
declaration preparation; construction copies prepared records and adds output
operations and source mappings. The analyzer neither owns nor calls a builder.

## Architecture at a glance

```mermaid
flowchart LR
    Syntax["BlockExprAST"] --> Prepare["SemanticAnalyzer<br/>prepareProgramInterface()"]
    Prepare --> Interface["shared_ptr&lt;const ProgramInterface&gt;"]
    Interface --> Analyze["SemanticAnalyzer<br/>analyzeModule(interface, moduleId)"]
    Analyze --> Finish["finishProgram(interface)"]
    Finish --> Checked["ProgramAnalysisResult"]
    Checked --> Build["Driver invokes SemanticUnitBuilder::build"]
    Build --> Program["SemanticUnit"]
    Prepare -.-> Error["SunError"]
    Analyze -.-> Error["SunError"]
    Finish -.-> Error

    classDef input fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef operation fill:#ffedd5,stroke:#ea580c,stroke-width:2px,color:#431407
    classDef output fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef failure fill:#fee2e2,stroke:#dc2626,color:#7f1d1d
    class Syntax,Interface input
    class Prepare,Analyze,Finish operation
    class Program output
    class Error failure
```

The session owns mutable analysis state and retains each source file's module
fragments. Preparation and body checking run serially; concurrent module analysis
is not yet supported. Declaration and type local IDs connect lookup results to
canonical records, while persistent IDs cross artifact boundaries. Published
units own isolated records and remain usable after frontend state is released.
See the [parallel compilation plan](../../parallel-module-compilation-plan.md)
for the ownership design, migration details, and implementation history.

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
            Analyze["prepareProgramInterface()"] --> Prepare["importMoonLibraries()"]
            Prepare --> Register["registerDeclarations()"]
            Register --> Bind["bindUsingStatements()"]
            Bind --> Merge["mergePartialClasses()"]
            Merge --> Collect["collectDeclarations()"]
            Collect --> Constants["evaluateConstants()"]
            Constants --> Prepared["Return prepared ProgramInterface"]
            Prepared --> Bodies["analyzeModule(interface, moduleId)"]
            Bodies --> Finish["finishProgram(interface)<br/>Drain remaining generated work"]
            Finish --> Assertions["checkLibraryAssertions()"]
            Assertions --> Publish["Return ProgramAnalysisResult to driver"]
        end

        subgraph Session["Shared ProgramInterface via AnalysisContext"]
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
        subgraph Published["Separate construction pass"]
            Checked["ProgramAnalysisResult"] --> Builder["SemanticUnitBuilder::build"]
            Builder --> Unit["SemanticUnit"]
        end
        subgraph Interrupted["Interrupted analysis"]
            direction TB
            Failure["Diagnostic"]
            Failure -.->|retain checked decisions| Partial["Incomplete ProgramAnalysisResult"]
            Partial --> SnapshotBuilder["SemanticUnitBuilder::buildSnapshot"]
            SnapshotBuilder --> Snapshot["SemanticSnapshot"]
        end
    end

    Inputs --> Analysis
    Analysis --> Checked
    Analysis -.-> Interrupted

    classDef input fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407
    classDef output fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef failure fill:#fee2e2,stroke:#dc2626,color:#7f1d1d
    class Source,Libraries,Declarations,Types,Specializer,Prepared input
    class Analyze,Prepare,Register,Bind,Merge,Collect,Constants,Bodies,Assertions,Publish,Builder,SnapshotBuilder operation
    class Checked,Partial,Unit,Snapshot output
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
analysis operations, green marks output, and red marks failure. `ProgramInterface`
is shared and can outlive an analyzer. Each analyzer owns a private `AnalysisContext`
for its checking facts and lexical position.

The driver first calls `SemanticAnalyzer::prepareProgramInterface()`, which
enables retention of checked results, resolves contracts, and prepares the ordered
global initialization plan. It returns `shared_ptr<const ProgramInterface>` after closing preparation.
The driver visits `getSourceModuleIds()` and calls
`analyzeModule(interface, moduleId)` for each logical source module, then calls
`finishProgram(interface)`, followed by driver-owned construction. Reopened fragments share
one task; nested modules have separate tasks. The global module uses the absent
declaration local ID and checks only global declarations. Completion requires all
source tasks, drains late generated work, verifies initialization coverage, and
returns checked results for construction.
The analyzer retains prerequisite checking decisions and queued specializations between
calls and rejects unprepared, foreign, or consumed interfaces. Each stage can
preserve partial results on failure; abandoning preparation discards queued work.
The whole-program convenience method delegates to these entry points. After publication, the driver runs
borrow checking before code generation.

1. `importMoonLibraries()` validates loaded Moon dependencies and prepares their
   scopes, bindings, types, and declaration contracts.
2. `registerDeclarations()` assigns declaration identities, prepares names, and
   registers globals and nominal types.
3. `bindUsingStatements()` establishes using bindings in source scopes.
4. `mergePartialClasses()` attaches partial methods to their primary classes.
5. `collectDeclarations()` resolves available contracts, records dependencies for
   pending declarations, and queues specialization bodies for later checking.
6. `evaluateConstants()` resolves pending contracts, checks source global
   initializers, and attempts their constant evaluation. Prerequisite bodies are
   checked and retained even when no contract requires the value. The prepared
   interface stores computed values or runtime initialization requirements.
   Preparation validates startup order and retains the ordered initialization
   plan in `ProgramAnalysisResult::globals`. Unresolved declarations are errors.
7. `AnalysisContext::finishDeclarationPreparation()` closes initial preparation
   before `analyzeModule()` drains owned specializations or checks direct bodies. This boundary
   rejects unfinished prerequisites and freezes prepared scopes, module lookup,
   and declaration registration together. Initial preparation cannot restart;
   repeated boundary calls leave late construction unchanged.
8. `checkLibraryAssertions()` checks top-level assertions in imported libraries.
9. `SemanticUnitBuilder::finishProgramConstruction()` validates the semantic
    graph and publishes an isolated unit after remaining original persistent IDs
    have been assigned.

`prepareGenerated()` registers generated declarations on demand. Analysis prepares their contracts; deferred work uses its retained definition
scope and source file to preserve visibility, shadowing, and file-local imports.

## Core Data Structures

### ProgramInterface

[ProgramInterface](program_interface.h) owns the shared declaration and type
registries, retained lexical tree and scope indexes, declaration names, completed
constant decisions, and remaining serial preparation services. Analyzers read it
through `programInterface()`. Mutable whole-interface access is private to
`AnalysisContext` and `SemanticAnalyzer` and rejects calls after preparation.
Checking helpers use individual state operations for late construction and
constant publication. `finishDeclarationPreparation()` validates
prerequisites and freezes prepared lookup bindings and registration metadata;
mutable nominal views and late contracts still prevent concurrent analysis.
The const lookup view is not yet a transitively immutable interface; published
semantic units own independent records.

### AnalysisContext

[AnalysisContext](analysis_context.h) combines one worker's private data with lookup
and traversal operations. Each analyzer owns a noncopyable state, exposed through
`state()`, containing expression facts, active scope and class, source and
diagnostic positions, collection depth, analysis phase, and prerequisite-body
tracking. Guards restore its position on success or failure. It retains the
shared `ProgramInterface` until its private facts are destroyed. Each worker
constructs its local scope bindings; the session tree retains their storage for
definition lookup and debug output after the worker finishes.

### LexicalScope

[LexicalScope](lexical_scope.h) owns lexical names, file-local using bindings,
and child scopes; module fragments refer to registry-owned module names. Lookup
preserves the originating scope's visibility and import rules while reading
canonical declaration and type records. `ParameterScope` holds type and lifetime
bindings. Qualified variable lookup takes a caller-relative `QualifiedName`;
selected bindings carry declaration local IDs retained by expression facts.
Variable lookup returns read-only views; capture and catch metadata
are set when bindings are constructed. Prepared lexical bindings are frozen
before body analysis, and child attachment is synchronized. Registry-owned
module names are frozen at the same boundary; these protections do not yet
permit concurrent analysis. See the [scope ownership design](../../parallel-module-compilation-plan.md#scope-ownership-and-name-lookup)
for preparation, navigation, and remaining mutation boundaries.

| Supporting type | Purpose |
| --- | --- |
| [VariableInfo](lexical_scope.h) | A variable binding's type, declaration local ID, mutability, and access rules. |
| [FunctionLookupIndex](lexical_scope.h) | Lexical callable declaration local IDs indexed by name and overload signature. |
| [CallableSignature](call_analysis/callable_signature.h) | Parameter types used to distinguish overloads. |

### DeclarationRegistry

[DeclarationRegistry](declaration_registry.h) owns canonical declarations,
local and persistent identities, module-name bindings, and declaration readiness.
It connects source syntax, reopened modules, and imported identities to their
records. `DeclarationState` distinguishes a usable contract from a completed
definition, allowing signature reads during body checking. Reserving an identity
does not expose a source name; publication retains only selected records and
their bindings. Body entry freezes module-name additions and replacements while
allowing identical name registration and private declaration reservation.
`ModuleLookupMetadata` holds variable lookup information keyed by declaration
local ID and the module's shared visibility; source-name bindings live in a
separate index. Reads do not create storage and expose only const metadata.
Preparation and updates use registry APIs guarded by the same freeze boundary.
Declaration records still require separate mutation controls.
Named function, function template, and intrinsic preparation assemble private
function records before copying completed contents and exposing readiness.
Parameter preparation, lambda and nominal contracts, and publication still
require serial access.

### TypeRegistry

[TypeRegistry](type_registry.h) owns canonical type records, structural interning,
persistent type IDs, and frontend nominal views. Equal structural descriptions
share a type local ID; nominal types are indexed by declaration local ID.
Non-creating reads distinguish reserved identities from completed contracts,
and type references remain valid as storage grows. Published copies exclude
frontend caches.

### DeclarationRecord

[DeclarationRecord](declarations/records/declaration_record.h) is the common base
for canonical declarations, retaining identity, ownership, provenance, and
definition metadata. Concrete kinds describe functions, variables, nominal types,
and their members. Callable bodies and global initializer operations are stored
separately from declaration contracts.

| Record family | Contract |
| --- | --- |
| [TypedDeclarationRecord](declarations/records/typed_declaration_record.h) | Canonical type and lifetime requirements. |
| [GenericDeclarationRecord](declarations/records/generic_declaration_record.h) | Generic binders, template information, and specialization identity. |
| [CallableDeclarationRecord](declarations/records/callable_declaration_record.h) | Callable signature, explicit parameters, separate method receiver, captures, and source lookup facts. |

### TypeRecord

[TypeRecord](program/type.h) describes a resolved language type using local IDs
rather than frontend pointers. It records structural relationships, callable
effects, and layout requirements independently of LLVM representations.

### Construction and checking data

These structures support analysis and are not retained as mutable aliases in
published output.

| Type | Purpose |
| --- | --- |
| [DeclarationConstructionData](program_interface.h) | Syntax and definition context used by immediate and deferred declaration work. |
| [ClassConstructionData](program_interface.h) | Readiness of class fields and method signatures. |
| [CallableAnalysisState](callable_analysis_state.h) | Unfinished callable inputs until a canonical contract is prepared. |
| [CallableInputs](lexical_scope.h) | Temporary signature view used for checking calls and overloads. |
| [Capture](capture.h) | A lambda's selected enclosing binding and capture mode. |
| [DeclarationNames](declaration_names.h) | Session-owned source and generated declaration names, independent of body facts. |
| [ExpressionFacts](expression_facts.h) | Context-owned checked types, resolved reference names, selected declarations, and other body-checking decisions associated with syntax. |
| [ProgramAnalysisResult](program_analysis_result.h) | Read-only handoff retaining typed decisions, checked prerequisite bodies, and the prepared interface for separate construction. |
| [ModuleAnalysisResult](program_analysis_result.h) | Independently retained decisions for one source module, extracted after the final analysis join; source syntax remains borrowed and frontend contracts remain shared. |
| [SourceConstructionState](program/builder/source_construction_state.h) | Temporary source mappings and pending operation construction. |

[RecordState](program/record_state.h) tracks whether a type or operation is
reserved, complete, or failed. It describes construction readiness; declaration
contracts use the richer `DeclarationState` lifecycle described above.

### GenericSpecializer

[GenericSpecializer](specialization/generic_specializer.h) owns generated syntax
and reuses instances for the same template and arguments. Requests reserve an
identity before contract preparation and retain failures for later requests.
Queued bodies keep their definition scope, module owner, and responsible
requester; draining checks eligible work in registration order. The service lock
still serializes requests and body analysis. See the
[specialization coordination plan](../../parallel-module-compilation-plan.md#2-implement-concurrent-registries-and-specialization-coordination)
for ownership and completion details.

| Supporting type | Purpose |
| --- | --- |
| [SpecializationKey](specialization/specialization_key.h) | Template, enclosing instance, and semantic arguments used to find an instance. |
| [SpecializationIdentity](specialization/specialization_identity.h) | Structural inputs used to derive a specialization's persistent ID. |
| [IdentityType](specialization/specialization_identity.h) | A type argument's identity description, including references to nominal declarations. |
| [LibraryDeclarationIdentity](declaration_id.h) | Imported persistent identities mapped to the current session's local IDs. |

### Constants and initialization

[ConstantValue](constants/constant_value.h) represents a typed compile-time value.
[GlobalInitRecord](constants/global_init.h) records whether a global has a computed
initial value or requires startup code. Completed decisions are retained by
`ProgramInterface`, keyed by declaration local ID, independently of expression facts.
Cache publication remains serial. Initialization order is retained in the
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
