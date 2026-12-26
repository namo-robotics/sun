<!--
Agents: Maintain this README using the following structure:
- Overview (concise)
- Architecture at a glance
- High-level flow of operations
- Core Data Structures

Keep the content concise. Update existing sections instead of appending new ones.
Do not add implementation details or change history unless explicitly requested.
-->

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

## File organization

Each class keeps its out-of-line method definitions in one `.cpp` file alongside
its header. For example, `BodyAnalyzer` is implemented in
[`body_analyzer.cpp`](body_analyzer.cpp), and declaration scheduling and signature
checking are together in [`declaration_analyzer.cpp`](declaration_analyzer.cpp).
Methods are not split into files by language feature or analysis phase.

Subfolders group a main class with its supporting types. `call_analysis` contains
`CallAnalyzer`, overload signatures, and argument conversion helpers;
`class_analysis` contains `ClassAnalyzer` and field-initialization helpers;
`expression_analysis` contains `ExpressionAnalyzer` and expression-property
helpers. `type_analysis`, `constants`, `passes`, and `program` organize the
supporting type rules, constant values, preparation passes, and semantic storage.
The program builder likewise has one implementation file and separate helper
files for construction inputs, state, and ownership effects.

Declaration record classes live in
[`declarations/records`](declarations/records/declaration_record.h), in
`sun::semantic_analysis`. Their supporting enums and contracts live directly in `declarations`.
The `specialization` folder contains the specializer, instance keys, and
specialization metadata.
Registration, checking, and publication share these records. The `program`
namespace owns the resolved graph and storage containers, including `SemanticUnit`,
`SemanticTree`, and `TypeTable`; it does not define a separate declaration hierarchy.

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

Preparation runs serially, before ordinary body analysis:

1. `registerDeclarations()` assigns source identities and names, creates frontend
   type objects, and registers globals, types, and templates in their scopes.
2. `bindImports()` establishes import bindings, then `mergePartialClasses()` joins
   methods to their primary class definitions.
3. `collectDeclarations()` resolves available contracts and records declarations
   waiting for constants. It queues specialization bodies without checking them.
4. `evaluateConstants()` resolves those prerequisites and finishes pending
   contracts. Ordinary bodies follow in `analyzeBodies()`.

Imported bundles use the same registration, binding, merging, and collection
order inside `prepareImports()`. Source and imported variables share binding
checks; only the same imported declaration local ID may be registered repeatedly.

[`DeclarationAnalyzer`](declaration_analyzer.h) tracks dependencies and dispatches
class contracts to `ClassAnalyzer::resolveClassContract()`. That entry point
handles field layout, method signatures, and interface conformance during both
collection and class definition analysis.

Constant dependencies follow class and interface annotations and enum payloads.
`SemanticScope::lookupTypeDeclaration()` finds the nearest type binding and
returns its declaration local ID, kind, syntax, and definition scope without
resolving the contract. Aliases and type parameters stop lookup before outer
bindings; imports preserve source names and file boundaries. Dependencies through
another type use that type's definition scope.

Template lookup uses registered type-parameter scopes. For example, `value: T`
in `Box<T>` does not depend on an outer class named `T`. Method scopes inherit
the enclosing template's bindings. The context's scope tree owns these scopes,
including those retained for deferred array dimensions.

### Definition scopes

`SemanticAnalysisState::declarations` stores borrowed syntax and definition scopes
in `DeclarationConstructionData`, keyed by declaration local ID. All declaration
kinds use these entries. `DeclarationScopeGuard` enters the recorded scope and
source file together and restores both on success or failure.

Module functions register their scopes during registration; class and interface
methods do so before signature preparation. Generated functions record their
construction scope, and local functions register when body analysis reaches them.
`resolveCallableInputs()` requires a registered scope; a missing scope is an
internal error, never a reason to use the requester's context.

For a method on `Box<i32>`, the definition scope binds `T` to `i32`.
Specializing `convert<U>` with `f64` adds a child scope binding `U` to `f64`.
Deferred bodies use the same context. Cloned interface defaults retain the
interface's concrete bindings and private-name access.

Function indexes, module lookup results, specialization results, and deferred
jobs carry declaration local IDs. `FunctionLookupIndex` keeps overload order and
exact signature keys; jobs recover syntax and scopes from the common construction
entries. These scopes remain frontend data and are not published.

### Callable contracts and publication

Declaration records retain callable type IDs, explicit parameter declarations,
lifetime contracts, captures, and source lookup facts: qualified names, visibility,
and forward status.
Methods retain their receiver declaration and type separately from explicit
parameters. Fixed and variadic parameter queries read these records without
retained syntax. An empty resolved pack remains distinct from an unresolved pack
or a callable without a pack.

`CallableInputs` is a temporary view used during checking. Frontend type views
decode canonical types into `TypePtr` rather than storing another signature.
`CallableAnalysisState` holds unfinished inputs by declaration local ID and is
erased when preparation completes. Dependent templates retain these inputs until
specialization. Repeated preparation must preserve the completed contract.

Prepared signatures are readable in Declared, Defining, and Defined states.
Failed declarations are rejected even if they retain a prepared type. Functions,
methods, lambdas, and intrinsics prepare contracts independently of body emission.
Intrinsics use compiler-owned prototypes because they have no function syntax;
generated syntax belongs to the specializer's instance collections.

Canonical types remain owned by the analysis session. Publication selects the
required declarations and an isolated type table, excluding unused imported
dependencies. Published records remain usable after frontend construction data
is released. Concurrent publication and module workers are not yet implemented.

### Pending declarations and failures

Pending tasks retain unresolved dependencies by declaration local ID; syntax and
scope come from the common construction entry. The drain consumes its source-order
queue and skips declarations already resolved as prerequisites. Completed and
failed tasks leave the pending map. Original exceptions are retained separately,
so later requests rethrow the failure without retrying partially completed work.

### Pipeline diagram

Solid arrows show the normal execution order and data flow. Dashed arrows
show conditional paths, including requests to register generated declarations
through `prepareGenerated()`. Failed checks report a `SunError`.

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
        Declare --> BindImports["bindImports()"]
        BindImports --> MergePartials["mergePartialClasses()"]
        MergePartials --> Resolve["collectDeclarations()"]
        Resolve --> Constants["evaluateConstants()"]
        Constants --> Bodies["analyzeBodies()"]
        Bodies --> GlobalsReady["evaluateGlobalInitializers()"]
        GlobalsReady --> Assertions["checkImportedAssertions()"]
        ImportsReady & Resolve & Constants & Bodies -.-> Generated["prepareGenerated()"]
        Resolve & Constants & Bodies --> Builder["SemanticUnitBuilder"]
        Declare --> Registry["DeclarationRegistry<br/>owned by SemanticAnalysisState"]
        Registry -->|shared declaration IDs| Resolve
        Builder <-->|reserve IDs and read persistent keys| Registry
        Assertions --> Publish
        Builder --> Publish["SemanticUnitBuilder::finishProgramConstruction()"]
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
    class Analyze,ImportsReady,Declare,BindImports,MergePartials,Resolve,Constants,Bodies,GlobalsReady,Assertions,Generated,Builder,Registry,Publish operation
    class Tree,Declarations,Types,Sources,Globals output
    style Program fill:#f0fdf4,stroke:#16a34a,stroke-width:2px,color:#14532d
    class Diagnostics failure
```

## Core data structures

The structures below connect name lookup, declaration preparation, checking, and
publication. Frontend state lives for the analysis session; published records own the
data needed by later phases. Tables group related fields and omit namespace prefixes
(including `std::`) where the meaning is clear. Concrete declaration and node variants
are described alongside their headers in [`program`](program/README.md).

### SemanticAnalysisState

[SemanticAnalysisState](semantic_analysis_state.h) owns the mutable data for an analysis
session. Analyzers share it to resolve declarations and retain generated syntax;
published programs own isolated records.

| Field | Type | Purpose |
| --- | --- | --- |
| `declarations` | `unordered_map<DeclarationId, DeclarationConstructionData>` | Syntax and defining context for each declaration. |
| `classConstruction` | `unordered_map<DeclarationId, ClassConstructionData>` | Class shape preparation progress, allocated on demand. |
| `declarationRegistry` | `DeclarationRegistry` | Declaration identities, records, and definition states. |
| `expressions` | `ExpressionFacts` | Types and decisions associated with source expressions. |
| `pendingCallables` | `unordered_map<DeclarationId, CallableAnalysisState>` | Unfinished callable contracts; erased when prepared. |
| `types` | `shared_ptr<TypeRegistry>` | Frontend type views and access to canonical types. |
| `specializer` | `GenericSpecializer` | Synchronized specialization lookup, construction, generated syntax ownership, and deferred bodies. |

### SemanticContext

[SemanticContext](semantic_context.h) holds the active lookup and diagnostic context.
Analyzers enter scopes through guards that restore the enclosing context on success or
failure.

| Field | Type | Purpose |
| --- | --- | --- |
| `state_` | `shared_ptr<SemanticAnalysisState>` | Shared session data. |
| `rootScope_` | `shared_ptr<GlobalScope>` | Root of the owned scope tree. |
| `currentScope_` | `SemanticScope*` | Current lexical scope, borrowed from that tree. |
| `currentClass_` | `shared_ptr<ClassType>` | Class currently being checked. |
| `sourceFileId_` | `SourceFileId` | Active source file for lookup and diagnostics. |
| `locationStack_` | `vector<const SourceLocation*>` | Nested diagnostic locations. |
| `activeLifetimeNames_` | `vector<string>` | Lifetime binders visible in the current context. |
| `allowThisLifetime_` | `bool` | Whether the receiver lifetime is permitted. |
| `collectDeclarationsDepth_` | `size_t` | Nesting of declaration collection. |
| `moonScopeDepth_` | `int` | Nesting of imported library scopes. |

### SemanticScopeBase

[SemanticScopeBase](semantic_scope.h) stores names and lexical relationships. Lookup
walks this tree, respecting imports, visibility, and shadowing. Registering the same
nominal declaration ID again is allowed; a different ID under the same name is a
redefinition.

| Field | Type | Purpose |
| --- | --- | --- |
| `scopeName`, `scopePath` | `string`, `vector<string>` | Scope name and its enclosing path. |
| `parent`, `children` | `SemanticScopeBase*`, `vector<shared_ptr<SemanticScopeBase>>` | Borrowed parent and owned child scopes. |
| `canonicalModules`, `childModules` | `map<string, SemanticScopeBase*>`, `map<string, shared_ptr<SemanticScopeBase>>` | Canonical module lookup and owned module scopes. |
| `functions` | `FunctionLookupIndex` | Ordinary overloads indexed by name and exact signature. |
| `genericFunctions` | `map<string, DeclarationId>` | Generic callable identities; inputs come from session state. |
| `classes`, `interfaces`, `enums` | `map<string, shared_ptr<ClassType>>`, `map<string, shared_ptr<InterfaceType>>`, `map<string, shared_ptr<EnumType>>` | Concrete nominal type views, respectively. |
| `genericClasses`, `genericInterfaces`, `genericEnums` | `map<string, GenericClassInfo>`, `map<string, GenericInterfaceInfo>`, `map<string, GenericEnumInfo>` | Nominal template lookup entries, respectively. |
| `nominalDeclarations_` | `map<string, DeclarationId>` | Authoritative nominal name registrations. |
| `variables`, `namespacedVariables` | `map<string, VariableInfo>` | Local and qualified variable bindings. |
| `typeParameters`, `typeAliases`, `narrowedTypes` | `map<string, TypePtr>` | Generic bindings, aliases, and flow-sensitive type refinements. |
| `typeAliasDeclarations` | `map<string, DeclareTypeAST*>` | Borrowed alias syntax for deferred resolution. |
| `usingImports`, `importBindings` | `vector<UsingImport>`, `vector<ImportBinding>` | Imported names and their lookup boundaries. |
| `accessContext` | `const AccessContext*` | Visibility checks for the requesting module. |
| `isEmbeddedDependency`, `isExternal` | `bool` | Imported dependency and external-scope markers. |
| `catchesExceptions`, `activeExceptionHandler` | `bool` | Exception handling context. |
| `unsafeBlockDepth`, `inUnsafeContext` | `int`, `bool` | Explicit unsafe nesting and inherited permission. |

### VariableInfo

[VariableInfo](semantic_scope.h) describes a variable binding during checking. Scope
lookup returns it for type, mutability, visibility, and ownership checks.

| Field | Type | Purpose |
| --- | --- | --- |
| `type` | `TypePtr` | Frontend type of the binding. |
| `declarationId` | `DeclarationId` | Corresponding declaration record. |
| `qualifiedName`, `visibility` | `QualifiedName`, `Visibility` | Global lookup name and access rules. |
| `isGlobal`, `isFunctionParam`, `isCatchBinding` | `bool` | Binding role. |
| `isMoved`, `isConst` | `bool` | Ownership-transfer state and constness. |
| `captureKind` | `optional<CaptureKind>` | Capture mode, when the binding belongs to a closure. |
| `isCExtern` | `bool` | Whether native code owns the global storage. |

### FunctionLookupIndex

[FunctionLookupIndex](semantic_scope.h) selects callable declaration IDs without
retaining completed signatures. Name lookup preserves overload order; exact-signature
lookup supports registration and replacement of forward declarations.

| Field | Type | Purpose |
| --- | --- | --- |
| `bySignature_` | `unordered_map<CallableSignature, DeclarationId, CallableSignatureHash>` | Exact overload key to selected declaration. |
| `byName_` | `unordered_map<string, vector<DeclarationId>>` | Overloads in registration order for each name. |

### CallableSignature

[CallableSignature](call_analysis/callable_signature.h) is an overload lookup key.
Equality compares semantic parameter types, including nominal declaration identities.

| Field | Type | Purpose |
| --- | --- | --- |
| `name` | `string` | Callable source name. |
| `parameters` | `vector<TypePtr>` | Ordered parameter types used to distinguish overloads. |

### DeclarationRegistry

[DeclarationRegistry](declaration_registry.h) owns declaration records and assigns local
and persistent identities. Registration reserves identities before definitions are
ready; publication creates an isolated registry without frontend associations.

Syntax lookup returns only `DeclarationId`. Registration stores parameter relationships
on the declaration records themselves. Source parameter queries project the fixed
parameters and pack binder from those records, excluding the implicit receiver and
expanded pack elements. Imported identities remain on `SourceDeclaration`; bindings
are isolated by the registry that owns the syntax map.

| Field | Type | Purpose |
| --- | --- | --- |
| `entries_` | `deque<DeclarationEntry>` | Concrete declaration records and explicit definition states; identity-only reservations may have no record. |
| `ids_` | `vector<DeclarationId>` | Handles in allocation order. |
| `declarationIdToEntryIndex_` | `unordered_map<DeclarationId, size_t>` | Private storage position for each handle. |
| `syntaxBindings_` | `unordered_map<ast::SyntaxIdentity, DeclarationId>` | Source syntax mapped directly to its registered declaration ID. |
| `session_` | `shared_ptr<const int>` | Identity token for this analysis session. |
| `modules_` | `map<pair<DeclarationId, string>, DeclarationId>` | Module handle indexed by owner and name; reopened fragments reuse it. |
| `globals_` | `unordered_map<QualifiedName, DeclarationId>` | Source-global variable handles by qualified name; first registration wins. |
| `globalBaseNames_` | `unordered_set<string>` | Unqualified source-global names for quick rejection of absent names. |
| `byPersistentId_` | `map<PersistentDeclarationId, DeclarationId>` | Canonical local handle for each persistent artifact identity. |
| `dependents_` | `map<DeclarationId, set<DeclarationId>>` | Declarations whose identity recipes depend on a given handle. |
| `ownedDeclarations_` | `unordered_map<DeclarationId, vector<DeclarationId>>` | Direct children in allocation order for published units. |
| `maximumLocalId_` | `size_t` | Greatest local ID in a published registry. |

### DeclarationEntry

[DeclarationEntry](declaration_registry.h) is the registry’s private storage slot for a
declaration. An identity reservation can exist before its concrete record; `Declared`
exposes resolved information, while `Defined` marks a complete definition.

| Field | Type | Purpose |
| --- | --- | --- |
| `declaration` | `shared_ptr<DeclarationRecord>` | Concrete class instance, which may still be unfinished. |
| `state` | `DeclarationState` | Registered, Pending, Resolving, Declared, Defining, Defined, or Failed; Declared exposes resolved declaration information, while Defined marks a complete semantic definition. |
| `reservedPersistentId` | `optional<PersistentDeclarationId>` | Artifact identity retained before a record exists; then transferred into that record. |
| `pendingSpecializationIdentity` | `optional<SpecializationIdentity>` | Specialization inputs retained only until a concrete record is created. |

### LibraryDeclarationIdentity

[LibraryDeclarationIdentity](declaration_id.h) carries encoded artifact identities
imported with source stubs. Registration maps these persistent identities to the current
session’s local IDs.

| Field | Type | Purpose |
| --- | --- | --- |
| `persistentId` | `string` | Encoded persistent declaration identity. |
| `parameters` | `vector<string>` | Encoded parameter identities. |
| `typeParameters` | `vector<string>` | Encoded type-parameter identities. |
| `lifetimeParameters` | `vector<string>` | Encoded lifetime-parameter identities. |

### SpecializationIdentity

[SpecializationIdentity](specialization/specialization_identity.h) stores the structural
inputs used to calculate a specialization's persistent ID. It belongs to the declaration
record, or temporarily to an identity-only reservation. Unlike `Specialization`, its
arguments do not depend on a semantic type table.

| Field | Type | Purpose |
| --- | --- | --- |
| `source` | `DeclarationId` | Generic declaration whose persistent identity starts the calculation. |
| `enclosing` | `DeclarationId` | Containing specialization, when it affects the identity. |
| `arguments` | `vector<IdentityType>` | Ordered structural type arguments. |
| `variadic` | `optional<vector<IdentityType>>` | Optional parameter-pack identities; absence differs from an empty pack. |

### IdentityType

[IdentityType](specialization/specialization_identity.h) describes a type argument for persistent identity
derivation. Nominal arguments refer to declarations without expanding their definitions,
allowing recursive types to participate.

| Field | Type | Purpose |
| --- | --- | --- |
| `kind` | `Kind` | Recipe form: unresolved, exact, nominal, reference, pointer, static pointer, array, or function. |
| `exact` | `optional<PersistentTypeId>` | Already known persistent type identity. |
| `declaration` | `DeclarationId` | Nominal declaration referenced by the recipe. |
| `children` | `vector<IdentityType>` | Element type, or callable result followed by parameter types. |
| `dimensions` | `vector<uint64_t>` | Array dimensions. |
| `isMutable` | `bool` | Reference mutability. |
| `canThrow` | `bool` | Whether a callable can throw. |
| `isLambda` | `bool` | Whether a callable is a lambda. |
| `hasRefEnvironment` | `bool` | Whether a lambda carries a reference environment. |
| `requiresUnsafe` | `bool` | Whether invoking the callable requires an unsafe context. |
| `isCVariadic` | `bool` | Whether a callable uses C variadic arguments. |

### DeclarationConstructionData

[DeclarationConstructionData](semantic_analysis_state.h) retains the frontend inputs
needed to resolve a declaration. Deferred work retrieves it by declaration ID so
signatures and bodies use their definition scope rather than the requester’s scope.

| Field | Type | Purpose |
| --- | --- | --- |
| `syntax` | `const ExprAST*` | Borrowed source or instantiated syntax; may be absent. |
| `intrinsicPrototype` | `const PrototypeAST*` | Compiler-owned prototype for an intrinsic without an expression node. |
| `definitionScope` | `SemanticScopeBase*` | Borrowed lexical context, registered before resolution. |

### ClassConstructionData

[ClassConstructionData](semantic_analysis_state.h) tracks preparation of class fields
and explicit method signatures. It is allocated on first preparation; re-entry and
retries after failure are errors. A ready shape does not imply completed conformance
checks or method bodies.

| Field | Type | Purpose |
| --- | --- | --- |
| `shapeState` | `ClassShapePreparationState` | `Unprepared`, `Preparing`, `Ready`, or `Failed`; absence of the construction entry also means unprepared. |

### CallableAnalysisState

[CallableAnalysisState](callable_analysis_state.h) holds unfinished callable inputs
until the canonical contract is prepared. Dependent templates retain these inputs until
specialization; a missing pack differs from a resolved empty pack.

Callable access methods live on `SemanticAnalysisState` and take declaration local
IDs. For example, `getCallableReturnType(id)` reads pending inputs before
preparation and the canonical signature afterward. Setters store pending inputs
or verify agreement with an already prepared signature; there is no separate
access object.

| Field | Type | Purpose |
| --- | --- | --- |
| `parameters` | `optional<vector<TypePtr>>` | Resolved fixed parameter types, when available. |
| `result` | `TypePtr` | Result type, or null while unresolved. |
| `pack` | `optional<vector<TypePtr>>` | Resolved variadic elements, when available. |
| `captures` | `vector<Capture>` | Discovered closure bindings awaiting canonical storage. |

### CallableInputs

[CallableInputs](semantic_scope.h) is a temporary projection used for signature
checking, overload diagnostics, and calls. Completed contracts are read from declaration
records; scopes and caches do not retain this projection.

| Field | Type | Purpose |
| --- | --- | --- |
| `returnType`, `paramTypes` | `TypePtr`, `vector<TypePtr>` | Result and ordered parameter types. |
| `captures` | `vector<Capture>` | Closure bindings used by the current check. |
| `qualifiedName`, `declarationId` | `QualifiedName`, `DeclarationId` | Callable name and identity. |
| `canThrow`, `isCVariadic`, `isCExtern` | `bool` | Throwing effect, C varargs, and foreign-call status. |
| `visibility` | `Visibility` | Source access rule. |
| `isForwardDeclaration` | `bool` | Whether the declaration is a forward promise. |

### Capture

[Capture](capture.h) describes a variable selected from a lambda’s enclosing scope.
Capture checking uses its mode and constness to determine ownership and permitted access
before constructing canonical environment slots.

| Field | Type | Purpose |
| --- | --- | --- |
| `name`, `declarationId` | `string`, `DeclarationId` | Captured binding’s name and identity. |
| `type` | `TypePtr` | Captured value’s frontend type. |
| `kind` | `CaptureKind` | `ByValue`, `Owned`, or `Borrow` capture. |
| `isConst` | `bool` | Whether the binding is read-only inside the lambda. |

### ExpressionFacts

[ExpressionFacts](expression_facts.h) stores checking results outside source syntax.
Analyzers record facts by stable syntax identity; later checks and the builder read
those decisions.

| Field | Type | Purpose |
| --- | --- | --- |
| `facts_` | `unordered_map<SyntaxIdentity, Facts>` | Per-expression inferred types and checking decisions. |

### ExpressionFacts::Facts

[ExpressionFacts::Facts](expression_facts.h) is one expression’s private fact record.
Missing entries use empty defaults; completed checks populate only the fields relevant
to that expression.

| Field | Type | Purpose |
| --- | --- | --- |
| `type`, `name`, `target` | `TypePtr`, `QualifiedName`, `DeclarationId` | Inferred type, resolved name, and selected declaration. |
| `typeArguments` | `vector<TypePtr>` | Concrete generic arguments. |
| `calleeType`, `boundMethod` | `TypePtr`, `bool` | Selected callable type and whether access creates a bound-method closure. |
| `returnTarget` | `TypePtr` | Declared type used when converting a returned value. |
| `globalInitializer` | `shared_ptr<const GlobalInitRecord>` | Constant or startup initialization decision. |
| `variantTag`, `matchedTags` | `int64_t`, `vector<int64_t>` | Enum variants selected by named or typed match patterns. |

### TypeRegistry

[TypeRegistry](type_registry.h) reuses nominal frontend views during analysis. Nominal views borrow definitions from declaration records;
canonical types remain available independently of body emission.

| Field | Type | Purpose |
| --- | --- | --- |
| `declarations_` | `DeclarationRegistry&` | Borrowed declarations used to validate nominal kinds. |
| `nominalTypes_` | `unordered_map<DeclarationId, shared_ptr<sun::types::NominalType>>` | Cached class, interface, and enum views; repeated lookup returns the same object. Definitions belong to declaration records. |
| `canonicalTypes_` | `shared_ptr<program::TypeTable>` | Session’s canonical types, also used to reconstruct frontend type views. |

### SpecializationKey

[SpecializationKey](specialization/specialization_key.h) identifies a concrete generic instance, such as
`Box<i32>`. Lookup compares semantic argument types and reserves an identity before
resolving the instance’s members or body.

| Field | Type | Purpose |
| --- | --- | --- |
| `source` | `DeclarationId` | Generic declaration being specialized. |
| `enclosing` | `DeclarationId` | Enclosing instance, when present. |
| `arguments` | `vector<sun::types::TypePtr>` | Ordered type arguments, compared by semantic equality including nominal identities. |
| `variadic` | `optional<vector<sun::types::TypePtr>>` | Optional variadic pack; absence differs from an empty pack. |

### GenericSpecializer

[GenericSpecializer](specialization/generic_specializer.h) owns generic instances for the session.
For example, simultaneous requests for `Box<i32>` share one declaration and generated
AST. It reserves identities before resolving recursive signatures and retains syntax
until the session ends. Callers pass their analyzer context explicitly.

Requests and deferred body checking are serialized by a recursive mutex. Other threads
wait for the active request; recursive requests on that thread can use reserved
identities. Signature and body failures retain their original exception for later
requests. This protects calls through the service; it does not permit unsynchronized
access to shared scopes, declaration records, type views, or returned mutable ASTs.
Analyzer contexts and their defining scopes must remain alive while deferred work uses
them. This change does not enable parallel body checking.

| Field | Type | Purpose |
| --- | --- | --- |
| `declarations_` | `DeclarationRegistry&` | Session declarations used when reserving instances. |
| `mutex_` | `recursive_mutex` | Serializes lookup and construction while allowing recursive requests. |
| `specializations_` | `unordered_map<SpecializationKey, DeclarationId, SpecializationKeyHash>` | One reserved identity for each template and argument combination. |
| `entries_` | `map<DeclarationId, Entry>` | Source template, optional frontend key, owned AST, signature preparation state (`Reserved`, `Preparing`, or `Ready`), and retained failure for each instance or generated member. |
| `pendingBodies_` | `deque<PendingBody>` | Prepared class and callable bodies awaiting explicit analysis. |

### ConstantValue

[ConstantValue](constants/constant_value.h) holds a typed compile-time value. Constant
evaluation preserves integer widths and floating-point precision; arrays contain
recursively typed element values.

| Field | Type | Purpose |
| --- | --- | --- |
| `type` | `TypePtr` | Sun type of the computed value. |
| `data` | `variant<llvm::APInt, llvm::APFloat, string, Elements>` | Integer bits, floating-point value, string, or array elements; `Elements` is `vector<ConstantValue>`. |

### GlobalInitRecord

[GlobalInitRecord](constants/global_init.h) records whether a global can be initialized
at compile time or needs startup code. Expression facts retain this decision for
declaration checks and semantic construction.

| Field | Type | Purpose |
| --- | --- | --- |
| `kind` | `GlobalInitKind` | `Image` for a computed initial value, or `Startup` for initialization code. |
| `isConst` | `bool` | Whether the source binding is declared constant. |
| `value` | `optional<ConstantValue>` | Computed value, present exactly for `Image`. |
| `reason` | `optional<StartupReason>` | Reason evaluation needs startup code, present exactly for `Startup`. |

### DeclarationRecord

[DeclarationRecord](declarations/records/declaration_record.h) is the abstract base of
canonical declaration records. Registration fills common metadata; the builder completes
the definition and publication validates its references. The concrete subclass fixes
`getKind()`; that method is not a stored field.

| Field | Type | Purpose |
| --- | --- | --- |
| `persistentId` | `optional<PersistentDeclarationId>` | Artifact identity assigned by the registry. |
| `generatedOrigin` | `DeclarationId` | Original declaration used to derive a generated declaration's identity. |
| `generatedRole`, `generatedSlot` | `string`, `uint64_t` | Purpose and position distinguishing generated declarations. |
| `name`, `owner`, `module` | `string`, `DeclarationId`, `DeclarationId` | Source name, containing declaration, and logical module. |
| `bundleHash` | `string` | Owning artifact identity. |
| `definition` | `DefinitionKind` | Data, executable, foreign, imported, or template definition role. |
| `origins` | `vector<SourceOrigin>` | Source locations and instance contexts contributing to the record. |

### TypedDeclarationRecord

[TypedDeclarationRecord](declarations/records/typed_declaration_record.h) shares the
resolved type and lifetime contract of typed declarations, such as variables,
fields, and functions. Untyped module and lifetime-parameter records inherit
directly from `DeclarationRecord`.

| Field | Type | Purpose |
| --- | --- | --- |
| `type` | `TypeId` | Canonical declared type. |
| `lifetimes` | `LifetimeContract` | Lifetimes for this use of the type. |

### GenericDeclarationRecord

[GenericDeclarationRecord](declarations/records/generic_declaration_record.h) extends
`TypedDeclarationRecord` for declaration kinds that can be generic: classes,
interfaces, enums, functions, and lambdas. Registration assigns binder IDs;
specialization retains identity inputs and resolved arguments on each instance.
A nongeneric declaration of one of these kinds leaves the generic metadata empty.

| Field | Type | Purpose |
| --- | --- | --- |
| `specializationIdentity` | `optional<SpecializationIdentity>` | Structural inputs for the persistent ID, usable before semantic types are resolved. |
| `specialization` | `optional<Specialization>` | Generic origin and resolved semantic type IDs for an instance. |
| `typeParameters`, `lifetimeParameters` | `vector<DeclarationId>` | Ordered binders owned by this declaration, allocated during registration before types are resolved. |
| `generic` | `optional<TemplateRecord>` | Retained template syntax and environment, when applicable. |

### CallableDeclarationRecord

[CallableDeclarationRecord](declarations/records/callable_declaration_record.h) extends
`GenericDeclarationRecord` with the authoritative contract for functions and lambdas. Signature
preparation fills the contract before body analysis stores executable roots separately
in the semantic unit. The table lists its additional fields.

| Field | Type | Purpose |
| --- | --- | --- |
| `qualifiedName`, `visibility`, `isForwardDeclaration` | `QualifiedName`, `Visibility`, `bool` | Definition-site lookup facts retained without frontend syntax. |
| `parameters` | `vector<DeclarationId>` | Explicit parameters, including expanded variadic parameters. |
| `fixedParameterCount` | `size_t` | Number of fixed explicit parameters before the expanded pack. |
| `receiver` | `DeclarationId` | Separate implicit receiver declaration for methods. |
| `variadicParameter` | `DeclarationId` | Source pack binder; its concrete expansion is stored in `parameters`. |
| `captures` | `vector<CaptureDescription>` | Canonical environment slots for a lambda. |

Callable and variable records also own `externalSymbol`, their linker name.
Variable records own `sourceKindOverride`: a source Reference can use Variable
storage while retaining its source role for library identity handling. Bindings
retain their own record kind without an override.

### TypeTable

[TypeTable](program/type_table.h) owns canonical language type records addressed by
`TypeId`. The session retains completed types; publication selects and isolates those
required by the output program.

| Field | Type | Purpose |
| --- | --- | --- |
| `programId_` | `ProgramId` | Identity used to reject foreign type IDs. |
| `records_` | `vector<TypeRecord>` | Canonical type descriptions. |
| `retained_` | `vector<bool>` | Whether each type slot is retained in the table. |

### TypeRecord

[TypeRecord](program/type.h) describes a resolved language type using IDs rather than
frontend pointers. Interning compares its structural fields; downstream phases use it
independently of target-specific representations.

| Field | Type | Purpose |
| --- | --- | --- |
| `kind`, `name` | `TypeKind`, `string` | Type form and display name. |
| `persistentId` | `optional<PersistentTypeId>` | Artifact identity assigned from the type description. |
| `bitWidth`, `isSigned` | `unsigned`, `bool` | Numeric precision and signedness. |
| `declaration` | `DeclarationId` | Referenced declaration for a nominal or declared type. |
| `element`, `dimensions` | `TypeId`, `vector<uint64_t>` | Element/referent type and array dimensions; empty dimensions denote an unsized array. |
| `parameters`, `result` | `vector<TypeId>`, `TypeId` | Explicit callable parameter and result types. |
| `receiver` | `TypeId` | Separate method receiver type, absent for free functions and lambdas. |
| `members`, `interfaces` | `vector<DeclarationId>`, `vector<TypeId>` | Member declarations and direct interface parents. |
| `hasRefEnvironment` | `bool` | Whether a lambda depends on its creating frame. |
| `isMutable` | `bool` | Reference mutability. |
| `canThrow`, `requiresUnsafe`, `isCVariadic` | `bool` | Callable effects and foreign varargs. |
| `packed`, `alignment` | `bool`, `optional<uint64_t>` | Declared layout constraints. |

### SemanticNode

[SemanticNode](program/nodes/semantic_node.h) is the base of resolved operations such as
calls, loads, and branches. Concrete nodes store their operands and role-specific data;
the tree owns them and consumers follow node IDs.

| Field | Type | Purpose |
| --- | --- | --- |
| `type` | `TypeId` | Result or storage type. |
| `category` | `ValueCategory` | Whether the node denotes storage, a value, or a statement. |
| `origin` | `SourceOrigin` | Source syntax and specialization context. |
| `kind_` | `const SemanticNodeKind` | Concrete node role, fixed at construction. |

### SourceOrigin

[SourceOrigin](program/source.h) connects a semantic record to source syntax and
generated-instance context. Diagnostics and tooling use it without retaining frontend
AST pointers.

| Field | Type | Purpose |
| --- | --- | --- |
| `syntax` | `SyntaxId` | Entry in the program’s source-location table. |
| `instance` | `DeclarationId` | Specialization or generated instance that produced the record. |
| `generatedRole` | `string` | Purpose of a generated operation or declaration. |

### SemanticTree

[SemanticTree](program/semantic_tree.h) owns resolved operations. The builder allocates
node IDs and supplies concrete nodes; published consumers read the immutable records.

| Field | Type | Purpose |
| --- | --- | --- |
| `programId_` | `ProgramId` | Identity used to validate node IDs. |
| `records_` | `vector<unique_ptr<const SemanticNode>>` | Owned concrete nodes addressed by local IDs. |

### SourceConstructionState

[SourceConstructionState](program/builder/source_construction_state.h) holds the
builder’s temporary source mappings and pending work. It lets handlers reserve
declarations and control-flow targets before completing their contents. This state is
discarded with the builder and is not published.

| Field | Type | Purpose |
| --- | --- | --- |
| `enabled` | `bool` | Whether analysis is supplying concrete operations. |
| `importedRoots`, `completingImports`, `completedImports` | `set<DeclarationId>` | Imported roots and progress constructing their required records. |
| `declarations`, `functions`, `modules` | `set<DeclarationId>` | Declarations selected for construction. |
| `enumTemplates`, `interfaceTemplates`, `classTemplates`, `classDefinitions` | `set<DeclarationId>` | Selected nominal templates and concrete class definitions. |
| `completedInterfaces`, `completedEnums` | `set<DeclarationId>` | Nominal declarations already completed. |
| `classes`, `interfaces`, `enums`, `declarationTypes` | `map<DeclarationId, TypeId>` | Reserved or resolved canonical types for declarations. |
| `interfaceTypes` | `set<size_t>` | Interface type positions tracked during construction. |
| `activeFunctions` | `vector<DeclarationId>` | Stack of callables being constructed. |
| `enumPatterns` | `map<const ExprAST*, MatchArm>` | Resolved enum pattern metadata. |
| `classIndices` | `map<const ExprAST*, ClassIndex>` | Getter, result type, and stored operands for deferred class indexing. |
| `nodes`, `places` | `map<const ExprAST*, SemanticNodeId>` | Constructed expression nodes and storage locations awaiting value loads. |
| `functionValues` | `map<const ExprAST*, DeclarationId>` | Named callees awaiting use as values. |
| `literals` | `map<const ExprAST*, ConstantEvalResult>` | Literal bits and types still subject to contextual conversion. |
| `origins` | `map<const ExprAST*, SourceOrigin>` | Source provenance for constructed expressions. |
| `loops` | `vector<SemanticNodeId>` | Active loop targets. |
| `currentInstance` | `DeclarationId` | Instance currently being constructed. |
| `instanceSources` | `map<tuple<optional<string>, int, optional<int>, int, int, optional<int>, optional<int>>, SyntaxId>` | Source-location keys shared by concrete clones, with instance context stored separately. |

### SemanticUnit

[SemanticUnit](program/semantic_unit.h) is the owned result published for borrow
checking, code generation, serialization, and tooling. It contains isolated
declarations, types, and operations rather than mutable frontend aliases; see the
[storage guide](program/README.md) for construction details.

| Field | Type | Purpose |
| --- | --- | --- |
| `programId_` | `ProgramId` | Identity of the published program. |
| `tree_`, `types_`, `declarations_` | `SemanticTree`, `shared_ptr<TypeTable>`, `DeclarationRegistry` | Resolved operations, selected types, and declaration records. |
| `callableBodies_` | `map<DeclarationId, SemanticNodeId>` | Executable callable roots, separate from declaration contracts. |
| `syntax_` | `vector<SourceLocation>` | Source locations indexed by syntax ID. |
| `sourceValues_` | `vector<SourceValue>` | Source-to-semantic value mappings. |
| `initialization_` | `vector<Initialization>` | Global initialization order and operations. |
| `targetAssertions_` | `vector<SemanticNodeId>` | Assertions requiring target evaluation. |
| `nominalBorrows_` | `vector<pair<TypeId, TypeId>>` | Recorded nominal borrow relationships. |
| `ownershipTransfers_`, `cleanupSuppressions_` | `set<size_t>` | Node positions carrying ownership-transfer or cleanup-suppression decisions. |

### SemanticSnapshot

[SemanticSnapshot](program/semantic_snapshot.h) owns partial semantic output when
analysis is interrupted. Editor queries use its completion states to distinguish usable
records from unfinished reservations.

| Field | Type | Purpose |
| --- | --- | --- |
| `program_` | `unique_ptr<const SemanticUnit>` | Owned partial program. |
| `nodes_`, `types_` | `vector<RecordState>` | Completion state for each node and type slot. |
