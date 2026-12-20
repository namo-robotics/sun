# Semantic analysis

`SemanticAnalyzer` resolves declarations and types, checks expressions and
function bodies, and evaluates constants. It receives a `BlockExprAST` containing
the source program and imported library declarations, then uses
`SemanticUnitBuilder` to construct an immutable
[`SemanticUnit`](program/README.md). The same analysis serves executable
compilation, Moon exports, and editor queries.

Temporary analysis facts and declaration identities live in
`SemanticAnalysisState`. The published program owns the resolved declarations,
types, and operations needed by borrow checking and LLVM code generation.
Editor queries use this program, or a snapshot of completed records when analysis
is interrupted, alongside the original syntax for source structure.

## Semantic analysis at a glance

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

## Whole-program order

`registerDeclarations()` assigns source identities and names, creates frontend
type objects, and registers globals, types, and templates in their scopes.
`collectDeclarations()` then resolves their fields, signatures, and conformance.

[`DeclarationAnalyzer`](declaration_analysis/declaration_analyzer.h) collects
imports, class and interface shapes, and signatures after type registration, then checks
bodies and initializers. Collection defers specialization bodies until signatures
are ready. Source and imported variables share binding checks; only the same
imported declaration ID may be registered repeatedly.

Solid arrows show the normal execution order and data flow. Dashed arrows
show conditional paths. Three operations can trigger `prepareGenerated()` on
demand, and analysis can report a `SunError` if a check fails.

```mermaid
flowchart TD
    subgraph Syntax["BlockExprAST"]
        Source["ExprAST[]"]
        subgraph Imports["MoonScopeAST[]"]
            Records["LibraryDeclarationRecord[]"]
            Requirements["DeclarationRequirement[]"]
            Stubs["BlockExprAST"]
        end
    end

    subgraph Analysis["SemanticAnalyzer"]
        Analyze["analyzeProgram()"] --> ImportsReady["prepareImports()"]
        ImportsReady --> Declare["registerDeclarations()"]
        Declare --> Resolve["collectDeclarations()"]
        Resolve --> Constants["evaluateConstants()"]
        Constants --> Bodies["analyzeBodies()"]
        Bodies --> GlobalsReady["evaluateGlobalInitializers()"]
        GlobalsReady --> Assertions["checkImportedAssertions()"]
        ImportsReady & Resolve & Bodies -.-> Generated["prepareGenerated()"]
        Resolve & Bodies --> Builder["SemanticUnitBuilder"]
        Declare --> Registry["DeclarationRegistry<br/>owned by SemanticAnalysisState"]
        Registry -->|shared declaration IDs| Resolve
        Builder <-->|reserve IDs and read persistent keys| Registry
        GlobalsReady --> Publish
        Builder --> Publish["SemanticUnitBuilder::publish()"]
    end

    Syntax --> Analyze
    subgraph Program["SemanticUnit"]
        direction TB
        Tree["SemanticTree"]
        Declarations["DeclarationRegistry (immutable records)"]
        Types["TypeTable"]
        Sources["SourceLocation"]
        Globals["Initialization"]
        Declarations & Types ~~~ Tree
        Tree ~~~ Sources & Globals
    end
    Publish --> Program
    Analysis -.-> Diagnostics["SunError"]

    classDef input fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407
    classDef output fill:#dcfce7,stroke:#16a34a,color:#14532d
    classDef failure fill:#fee2e2,stroke:#dc2626,color:#7f1d1d
    class Source,Records,Requirements,Stubs input
    style Syntax fill:#eff6ff,stroke:#2563eb,stroke-width:2px,color:#172554
    style Imports fill:#f8fafc,stroke:#60a5fa,color:#172554
    class Analyze,ImportsReady,Declare,Resolve,Bodies,GlobalsReady,Generated,Builder,Registry,Publish operation
    class Tree,Declarations,Types,Sources,Globals output
    style Program fill:#f0fdf4,stroke:#16a34a,stroke-width:2px,color:#14532d
    class Diagnostics failure
```

## Declaration registry

```mermaid
flowchart TD
    State["SemanticAnalysisState"] -->|owns| Registry["DeclarationRegistry"]
    Registry --> Entries["entries_<br/>Concrete record + definition state"]
    Registry --> Handles["ids_ · declarationIdToEntryIndex_<br/>DeclarationId ↔ storage position"]
    Handles --> Entries
    Registry --> Syntax["syntaxBindings_<br/>SyntaxIdentity → DeclarationIdentity"]
    Registry --> Names["modules_ · globals_ · globalBaseNames_<br/>Module and source-global lookup"]
    Registry --> Persistent["byPersistentId_<br/>PersistentDeclarationId → DeclarationId"]
    Registry --> Generated["generatedDeclarations_<br/>Origin + owner + role + slot → DeclarationId"]
    Registry --> Recipes["derivations_ · dependents_<br/>Identity recipes and waiting declarations"]
    Recipes -->|derive and propagate keys| Persistent
    Registry --> Session["session_<br/>Shared session identity token"]

    classDef owner fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef registry fill:#ffedd5,stroke:#ea580c,color:#431407
    classDef data fill:#dcfce7,stroke:#16a34a,color:#14532d
    class State owner
    class Registry registry
    class Entries,Handles,Syntax,Names,Persistent,Generated,Recipes,Session data
```

### DeclarationRegistry

| Field | Type | Data held |
| --- | --- | --- |
| `entries_` | `std::deque<DeclarationEntry>` | Concrete declaration records and explicit definition states; identity-only reservations may have no record. |
| `ids_` | `std::vector<DeclarationId>` | Handles in allocation order. |
| `declarationIdToEntryIndex_` | `std::unordered_map<DeclarationId, size_t>` | Private storage position for each handle. |
| `syntaxBindings_` | `std::unordered_map<ast::SyntaxIdentity, DeclarationIdentity>` | Declaration and binder identities associated with source syntax. |
| `session_` | `std::shared_ptr<const int>` | Identity token for this analysis session. |
| `modules_` | `std::map<std::pair<DeclarationId, std::string>, DeclarationId>` | Module handle indexed by owner and name; reopened fragments reuse it. |
| `globals_` | `std::unordered_map<QualifiedName, DeclarationId>` | Source-global variable handles by qualified name; first registration wins. |
| `globalBaseNames_` | `std::unordered_set<std::string>` | Unqualified source-global names for quick rejection of absent names. |
| `byPersistentId_` | `std::map<PersistentDeclarationId, DeclarationId>` | Canonical local handle for each persistent artifact identity. |
| `generatedDeclarations_` | `std::map<GeneratedIdentity, DeclarationId>` | Generated handles keyed by an `(origin, owner, role, slot)` tuple. |
| `derivations_` | `std::map<DeclarationId, Derivation>` | Inputs for deriving each declaration’s persistent identity. |
| `dependents_` | `std::map<DeclarationId, std::set<DeclarationId>>` | Declarations whose identity recipes depend on a given handle. |

### DeclarationEntry

| Field | Type | Data held |
| --- | --- | --- |
| `declaration` | `std::shared_ptr<program::DeclarationRecord>` | Concrete class instance, which may still be unfinished. |
| `state` | `DeclarationState` | Registered, Pending, Resolving, Declared, Defining, Defined, or Failed; Declared exposes resolved declaration information, while Defined marks a complete semantic definition. |
| `reservedPersistentId` | `std::optional<PersistentDeclarationId>` | Artifact identity retained before a record exists; then transferred into that record. |

Class shape progress lives in `ClassConstructionData`, owned by the declaration's
frontend `SourceDeclarationData`. It is allocated only when class preparation
starts; absence means `Unprepared`. Other declaration kinds do not allocate it.
A second shape preparation request while the state is `Preparing` reports an
error; only `Ready` allows preparation to be skipped. Looking up an existing
class identity does not require preparing its shape again. A failed preparation
stays `Failed` and cannot be mistaken for a ready shape. `Ready` does not mean interface
conformance or method bodies are complete. Published records do not carry this
frontend preparation state.

Scopes own nominal name registration. Each scope maps a class, interface, or enum
name to its declaration local ID. Re-registering the same local ID during later
passes or repeated imports is allowed; a different local ID under that name is
a redefinition. `SemanticContext` no longer owns separate declaration bookkeeping.

### DeclarationRecord

| Field | Type | Data held |
| --- | --- | --- |
| `getKind()` | `DeclarationKind` | Declaration role fixed by the concrete subclass. |
| `name` | `std::string` | Source name. |
| `owner` | `DeclarationId` | Containing declaration, when present. |
| `module` | `DeclarationId` | Logical module, when present. |
| `specialization` | `std::optional<program::Specialization>` | Resolved generic origin and semantic type local IDs, when present. |
| `bundleHash` | `std::string` | Artifact ownership metadata. |

The abstract `program::DeclarationRecord` and its concrete subclasses are shared
by source registration and semantic construction. Registration fills common
metadata without defining the declaration. `SemanticUnitBuilder::defineDeclaration`
marks its semantic definition ready; publication additionally validates the graph.

`sourceDeclarations_` stores `SourceDeclarationData` separately: borrowed AST
pointers, frontend specialization arguments, generated identity inputs, and
class construction data.
These inputs can refer to source declarations outside the published selection;
they remain in the analysis session rather than becoming semantic references in
the unit. Published units own isolated records in another instance of
`DeclarationRegistry`, with no frontend associations or mutable aliases.

During analysis, class, interface, and enum declaration records store their
mutable definitions inline. Their `NominalType` views borrow the defining records;
identity comes from a declaration rather than from matching member shapes.
Clearing the type cache does not discard definitions, and retained type views
cannot keep declarations alive. Record cloning drops frontend definitions and
retains resolved ID-based metadata, so published records share no mutable data.

### DeclarationIdentity

| Field | Type | Data held |
| --- | --- | --- |
| `imported` | `std::optional<LibraryDeclarationIdentity>` | Persistent identities retained from imported syntax. |
| `id` | `DeclarationId` | Local declaration handle. |
| `session` | `std::weak_ptr<const int>` | Session identity without extending its lifetime. |
| `parameters` | `std::vector<DeclarationId>` | Ordered parameter handles. |
| `variadicParameters` | `std::vector<DeclarationId>` | Handles of expanded variadic parameters. |
| `typeParameters` | `std::vector<DeclarationId>` | Ordered type-parameter handles. |
| `lifetimeParameters` | `std::vector<DeclarationId>` | Ordered lifetime-parameter handles. |

### LibraryDeclarationIdentity

| Field | Type | Data held |
| --- | --- | --- |
| `persistentId` | `std::string` | Encoded persistent declaration identity. |
| `parameters` | `std::vector<std::string>` | Encoded parameter identities. |
| `typeParameters` | `std::vector<std::string>` | Encoded type-parameter identities. |
| `lifetimeParameters` | `std::vector<std::string>` | Encoded lifetime-parameter identities. |

### Derivation

| Field | Type | Data held |
| --- | --- | --- |
| `specialization` | `bool` | Whether the recipe describes a specialization. |
| `enclosing` | `DeclarationId` | Enclosing instance or generated member’s owner. |
| `arguments` | `std::vector<IdentityType>` | Ordered structural type arguments. |
| `variadic` | `std::optional<std::vector<IdentityType>>` | Optional parameter-pack recipes; absence differs from an empty pack. |
| `role` | `std::string` | Generated declaration discriminator. |
| `slot` | `uint64_t` | Position within the generated role. |

### IdentityType

| Field | Type | Data held |
| --- | --- | --- |
| `kind` | `Kind` | Recipe form: unresolved, exact, nominal, reference, pointer, static pointer, array, or function. |
| `exact` | `std::optional<PersistentTypeId>` | Already known persistent type identity. |
| `declaration` | `DeclarationId` | Nominal declaration referenced by the recipe. |
| `children` | `std::vector<IdentityType>` | Element type, or callable result followed by parameter types. |
| `dimensions` | `std::vector<uint64_t>` | Array dimensions. |
| `isMutable` | `bool` | Reference mutability. |
| `canThrow` | `bool` | Whether a callable can throw. |
| `isLambda` | `bool` | Whether a callable is a lambda. |
| `hasRefEnvironment` | `bool` | Whether a lambda carries a reference environment. |
| `requiresUnsafe` | `bool` | Whether invoking the callable requires an unsafe context. |
| `isCVariadic` | `bool` | Whether a callable uses C variadic arguments. |

## Type registry

```mermaid
flowchart TD
    State["SemanticAnalysisState"] -->|shared ownership| Registry["TypeRegistry"]
    State -->|owns| Declarations["DeclarationRegistry"]
    Registry -->|declarations_: borrowed reference| Declarations
    Registry --> Nominal["nominalTypes_<br/>DeclarationId → shared NominalType"]
    Nominal --> Class["ClassType"]
    Nominal --> Interface["InterfaceType"]
    Nominal --> Enum["EnumType"]
    Class & Interface & Enum -.->|borrow defining records| Declarations
    Registry --> Instances["specializations_<br/>SpecializationKey → DeclarationId"]
    Key["SpecializationKey<br/>source · enclosing · arguments · variadic"] -->|lookup key| Instances
    Instances -->|instance identity| Declarations

    classDef owner fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef registry fill:#ffedd5,stroke:#ea580c,color:#431407
    classDef data fill:#dcfce7,stroke:#16a34a,color:#14532d
    class State owner
    class Registry,Declarations registry
    class Nominal,Class,Interface,Enum,Instances,Key data
```

### TypeRegistry

| Field | Type | Data held |
| --- | --- | --- |
| `declarations_` | `DeclarationRegistry&` | Borrowed declarations used to validate nominal kinds and allocate specialization identities. |
| `nominalTypes_` | `std::unordered_map<DeclarationId, std::shared_ptr<sun::types::NominalType>>` | Cached class, interface, and enum views; repeated lookup returns the same object. Definitions belong to declaration records. |
| `specializations_` | `std::unordered_map<SpecializationKey, DeclarationId, SpecializationKeyHash>` | Instance handles reserved before their members or bodies are resolved. |

### SpecializationKey

| Field | Type | Data held |
| --- | --- | --- |
| `source` | `DeclarationId` | Generic declaration being specialized. |
| `enclosing` | `DeclarationId` | Enclosing instance, when present. |
| `arguments` | `std::vector<sun::types::TypePtr>` | Ordered type arguments, compared by semantic equality including nominal identities. |
| `variadic` | `std::optional<std::vector<sun::types::TypePtr>>` | Optional variadic pack; absence differs from an empty pack. |

## Preparation profiling and body-phase checks

The serial analyzer records separate timing scopes for import preparation,
source declaration registration, declaration collection, constant evaluation,
body analysis, global initializer evaluation, imported ABI assertions, and
program publication. Specialization body drains
have nested timing scopes. The existing `semantic analysis` aggregate is
unchanged; nested durations must not be added to it.

Callable body entry checks `SemanticAnalysisPhase` and throws a compiler error
unless the phase permits ordinary or prerequisite bodies. Direct helper
calls outside whole-program analysis remain supported. Declaration collection
forbids body entry even for these direct calls. The check runs before entering
function, lambda, or specialized-method body scopes. Normal analysis cleanup
restores the phase and discards queued specialization bodies after failure.

Import preparation retains unspecialized template syntax without rechecking its
body. Signatures and other declaration information are still prepared. Empty
compiled stubs have no bodies to check. Concrete specializations clone retained
syntax and analyze it afresh during the body phase.

Module aliases are reserved during type registration. Declaration collection
first binds imports throughout the module tree, then resolves aliases in their
definition scopes, including forward alias chains and specializations requested
only by `declare` statements. A recursive alias dependency reports its chain.
Body traversal reuses the resolved target when constructing the alias record;
local aliases retain their lexical declaration order.

Explicitly typed source globals whose types are immediately available receive
their scope binding during collection, without checking their runtime initializer. Prepared types are kept
separate from initializer-completion facts. Lookup still analyzes an unfinished
initializer when needed, preserving constant dependencies and cycle diagnostics.
Collection queues declarations with named array dimensions and inferred globals
instead of disabling early preparation for the whole input. Pending work retains
its definition scope and source syntax. After independent signatures are ready,
`EvaluateConstants` completes these declarations. An alias or layout
needed by a prerequisite can recursively complete another pending declaration;
active contract dependencies detect cycles.

When a required constant calls a plain source function, the constant evaluator
requests that function's checked body within `EvaluateConstants`. This is
part of constant evaluation, not a separate pipeline phase.
Evaluation can discover further callees and recursive calls. Each prerequisite
body is constructed once and skipped during ordinary body traversal. An ordinary
runtime initializer call does not request prerequisite bodies just because it is
a call. Constant evaluation retains its existing purity rules, supported forms,
and execution limits; unsupported required constants remain diagnostics.

The `semantic evaluate constants` timing scope records pending work and
required evaluation. Nested `semantic analyze prerequisite bodies` scopes identify
the bodies actually checked for those values.

Collection populates the canonical declaration records as each contract resolves.
For example, a function record has its signature and parameters before its body
is checked, and an explicitly typed global has its storage type before its
initializer is checked. Pending callbacks populate those same records during
constant evaluation. There is no separate declaration-construction traversal.
Body analysis attaches checked bodies and initializers; publication retains an
immutable copy. Scope tables remain lookup indexes
alongside these records.

Collection also resolves every non-generic interface, including unused ones.
Interfaces with constant-dependent fields, method signatures, or inherited
contracts remain pending; classes implementing them retain those dependencies.
Concrete source classes also validate conformance and publish inherited default
method signatures during collection or pending completion. Same-module source
partial methods are attached before collection, preserving their file imports.
Partial declarations must belong to the primary class's logical module, including
reopened fragments and declarations in different files. Collection rejects
cross-module and imported targets before adding methods to their contracts.
Method bodies remain deferred.
There is no construction-input preparation phase. Imported ABI assertions run
after body analysis and global initializer evaluation, just before publication.

These phases do not publish immutable contracts or enable module workers. Source
bodies still share one context and builder, and initializer analysis can request
another global's initializer synchronously. Completing the contract boundary and
dependency coverage for other body-dependent declarations remains phase 1 work.
Concurrent registries, private module contexts, and direct per-module native
emission remain prerequisites for the parallel module pipeline.
