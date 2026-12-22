# Callable declaration ownership

| Information | Owner |
| --- | --- |
| Callable type, effects, and concrete pack parameters | Canonical type referenced by the callable declaration |
| Parameter identities and lifetime contracts | Callable and parameter declaration records |
| Capture identities, types, and modes | Callable capture descriptions |
| Ordinary and generic name lookup | Scope indexes containing declaration IDs |
| Overload signature keys | `FunctionLookupIndex`; values are declaration IDs |
| Function and method specialization results | Declaration IDs |
| Generated syntax | Analysis state's instantiated syntax collections |
| Syntax and defining scopes | Common declaration construction entries keyed by ID |
| Unfinished signature and capture resolution | `CallableAnalysisState`, erased when the contract is prepared |
| Nominal shape preparation | Analysis state's class construction data |
| Specialization identity recipes and provenance | Declaration registry identity metadata |
| Deferred body jobs | Declaration IDs and their receiver context |

`CallableInputs` is a temporary projection used during resolution or an individual
check. No scope, specialization cache, or declaration entry retains it. Builder
entry points take declaration IDs and read registered inputs themselves.
Callable access methods on `SemanticAnalysisState` read completed records directly and reject attempts
to change a prepared signature. Generic signatures that still require substitution
remain unfinished construction inputs rather than fabricated concrete contracts.

The removed stores are `FunctionInfo`, `GenericFunctionInfo`,
`SpecializedFunctionInfo`, `PrototypeSignature`, `PrototypeFacts`, and
`FunctionTable`. The registry no longer owns `SourceDeclarationData`, and the
signature-copy helper has been removed.

Canonical types are shared with the owning analysis session, including after a
program is published. Contract preparation runs without body emission for ordinary
functions, methods, lambdas, and intrinsics. Publication selects required
identities separately, so preparing unused imports does not emit their generic
dependencies. Published types and declarations own isolated data.

Validation covers lexical definition scopes, class and method type bindings,
interface defaults, overload and forward matching, foreign calls, intrinsics,
variadic packs, captures, specialization identity, imported dependency selection,
preparation without body emission, immutable completed signatures, and reading
contracts after frontend construction data is released. Parallel scheduling and
synchronized registry publication remain outside this refactor.
