# Semantic unit storage

`sun::semantic_analysis::program` holds the resolved data produced by semantic
analysis and read by later compiler phases. Declaration records are shared with
registration and checking in [`sun::semantic_analysis`](../declarations/records/declaration_record.h);
this namespace owns their published storage rather than another record hierarchy. The diagram shows the
pipeline: **blue is stored data; orange is work performed by the compiler**.
Production analysis, borrow checking and the existing code generators use this
storage for every supported language feature and compilation mode. Editor
queries read owned complete or interrupted semantic output.

```mermaid
flowchart TD
    Syntax["AST"] --> Analyze
    Imports["Imported declarations"] --> Analyze

    subgraph Analysis["Semantic analysis"]
        Analyze["Resolve declarations and types"]
    end
    Analyze --> Checked["ProgramAnalysisResult"]
    Checked -->|Driver starts construction| Builder["SemanticUnitBuilder"]
    Builder --> Publish["Validate and publish"]

    Publish --> Program
    subgraph Program["SemanticUnit"]
        Tree["SemanticTree"]
        Declarations["DeclarationRegistry"]
        Types["TypeRegistry"]
        Sources["Source mappings"]
        Initialization["Initialization order"]
        Ownership["Ownership effects"]
    end

    Program --> Borrow["Borrow checking"]
    Program --> Codegen["Codegen"]
    Borrow -.->|Driver requires success| Codegen
    Codegen --> LLVM["LLVM IR"]
    Program --> Tooling["Tooling queries"]

    classDef data fill:#dbeafe,stroke:#2563eb,color:#172554;
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407;
    class Syntax,Imports,Builder,Tree,Declarations,Types,Sources,Initialization,Ownership,LLVM data;
    class Analyze,Publish,Borrow,Codegen,Tooling operation;
    style Analysis fill:#fff7ed,stroke:#ea580c,color:#431407;
    style Program fill:#eff6ff,stroke:#2563eb,color:#172554;
```

The driver runs `SemanticAnalyzer` first and receives a read-only
[`ProgramAnalysisResult`](../program_analysis_result.h). It then invokes
[`SemanticUnitBuilder::build`](builder/semantic_unit_builder.cpp) in a
separate pass. The analyzer has no builder. Checked results retain typed source
decisions, declaration dependencies, completed prerequisite bodies, and generated
syntax through the analysis session. The driver retains the original source tree
until construction completes.

The driver uses `ProgramInterfacePreparer` and `ModuleAnalyzer` to coordinate
shared checking operations. The initial `ProgramInterface` is an immutable copy
of prepared contracts; `AnalysisSession` retains mutable frontend storage and
late work. Neither is modified by semantic construction, which owns separate
output records. After `ModuleAnalyzer::analyze()` succeeds,
`AnalysisSession::extractModuleResult(moduleId)` can copy decisions for construction
before the next serial source task. Checking alone does not create unused copies. The production driver still
joins the aggregate before whole-program construction.

Analysis prepares declaration contracts and resolves names, types, lifetime
requirements, captures, overloads, and compatibility decisions. Construction reads
those results and owns private declaration and type copies. It adds semantic
operations, source mappings, and template export environments without modifying
analysis records or calling analysis services. Interrupted checked results can be
constructed into an editor snapshot with `buildSnapshot`.

`checked.extractModuleResult(moduleId)` copies a source module's checking
decisions and expression facts into a `ModuleAnalysisResult`. After the aggregate
result and analyzer are released, `SemanticUnitBuilder::buildModule(moduleResult)` constructs
the unit, combining reopened fragments and keeping nested modules separate.
Bodies, including late specializations, follow declaration module ownership;
initializers retain their prepared order. Dependencies retain private contracts
without bodies or initializers. The driver must retain source syntax; the result
retains the analysis session for generated syntax and frontend types. Extraction
requires completed program analysis or completion of the requested source task.
Before the final join, a result includes only definitions checked so far; later
tasks can request additional specializations owned by that module. Shared
contracts still require serial access. The driver continues to use whole-program `build`.

Temporary expression mappings and construction traversal state belong to
`SourceConstructionState`; checking facts and lexical position belong to
`AnalysisContext`. Lower-level `build*` operations assemble nodes, conversions,
storage, and closures from resolved inputs. Module scheduling remains serial;
module-local result publication is tracked in the
[parallel compilation plan](../../../parallel-module-compilation-plan.md).

Lambda construction has an explicit lifecycle. `beginLambdaConstruction` receives resolved
captures and returns a `LambdaConstruction` containing their operations and the
environment initialization. After body construction, `finishLambdaConstruction` consumes those
inputs to complete the declaration and build the closure expression. Each lambda
has its own construction value, so nested lambdas do not share capture maps.
The builder preserves declaration IDs assigned by the frontend and allocates
identities only for declarations created directly through its own API. Assigning a local ID before
filling its record allows recursive declarations to refer to each other. Publication
checks that construction is complete, consumes the builder and exposes a
read-only [program](semantic_unit.h). It does not perform borrow checking.

`SemanticUnitBuilder` methods live in
[`builder/semantic_unit_builder.cpp`](builder/semantic_unit_builder.cpp), including
source construction, operations, identity derivation, validation, and publication.
The `builder` folder also contains its supporting types:

| Files | Responsibility |
| --- | --- |
| `source_construction_state.h` | Mutable source traversal and construction state |
| `call_inputs.h`, `expression_inputs.h` | Resolved inputs and construction results |
| `construction_checks.h` | Shared construction-state checks |
| `ownership_effects.h`, `ownership_effects.cpp` | The separate ownership-effects helper |

When editor analysis stops at a diagnostic, `takeSnapshot()` consumes the builder
into a [SemanticSnapshot](semantic_snapshot.h). Its optional lookups expose only
completed records; references to unfinished records return no result. Foreign
program identities still report an error. The snapshot owns source ranges and
records independently of syntax and the analyzer, but cannot release a program
to the borrow checker or code generator. Successful compilation still requires
validated publication.

Syntax, semantic units, and diagnostics share the owned
[`support::SourceLocation`](../../support/source_location.h) source range. Semantic storage
preserves its optional end coordinates without converting to another range type.
`SourceOrigin` associates that range with a semantic instance or generated role.

`sourceValues()` retains the type and selected declaration produced for each
source expression instance. Editor queries use this mapping instead of choosing
an arbitrary load or conversion that happens to share the expression's span.
Declarations retain their own source origins for names, parameters, and fields.

Borrow checking reads that program and validates its ownership and lifetime rules.
Codegen then walks each function's [semantic tree](semantic_tree.h), reads its
resolved declarations, types and ownership effects when emitting
LLVM. Each handler is selected with `switch (node.kind())` and explicitly walks
the operands it needs. `children()` lists structural edges for general traversal;
it does not determine code generation order. Calls refer to callee declarations
without walking their bodies. Tooling uses the same program for semantic queries.

Nodes such as `CallNode`, `ReturnNode` and `BlockNode` describe what the **Sun
program** does. They are stored data, distinct from the orange **compiler
operations** above. They inherit common metadata from
[SemanticNode](nodes/semantic_node.h); typed local IDs connect their named children,
declarations and types. `SemanticNodeId`, `TypeId` and `SyntaxId` inherit from
`RecordId`, which holds a `ProgramId` and a table index. `DeclarationId` is one
shared, process-local identity allocated during declaration registration and
preserved in semantic records. Its numeric value is not a storage position.
Each declaration table maps identities to its own private positions and rejects
identities it does not contain. Allocated identities are never reused; zero means
unassigned.
Each node class and its supporting metadata has a separate header in [nodes/](nodes/),
with concrete implementations under `src/semantic_analysis/program/nodes/`.
Node, type and syntax lookups check both program and table position. Declaration
lookups check table membership. Different ID kinds cannot be passed or compared
interchangeably.

Declaration record classes live in [declarations/records/](../declarations/records/),
with supporting metadata in [declarations/](../declarations/) and
[specialization/](../specialization/). Each type has its
own header. [DeclarationRecord](../declarations/records/declaration_record.h)
holds common identity, provenance and definition metadata. Concrete classes fix
their declaration kind; a variable cannot be changed into a function by assigning
an enum value.

| Record base or concrete type | Additional data |
| --- | --- |
| `DeclarationRecord` | Common identity, provenance and definition metadata |
| `TypedDeclarationRecord` | Canonical type and lifetime contract |
| `GenericDeclarationRecord` | Generic binders, retained template and specialization metadata |
| `CallableDeclarationRecord` | Qualified source name, visibility, forward-declaration status, ordered parameters, closure captures and linker symbol |
| `EnumDeclarationRecord` | Declared integer representation |
| `VariantDeclarationRecord` | Enum tag and payload types |
| `ModuleDeclarationRecord`, `LifetimeParameterDeclarationRecord` | Common metadata only |

For example, `FunctionDeclarationRecord` inherits callable data through
`GenericDeclarationRecord` and `TypedDeclarationRecord`, while
`FieldDeclarationRecord` inherits from `TypedDeclarationRecord`. Class, enum and
interface records also inherit from `GenericDeclarationRecord`. Shared consumers
read optional data through base accessors, which return empty values when the
fields do not apply. Mutations use the corresponding concrete or shared base type.
`declarations().getDefinedRecord<FunctionDeclarationRecord>(id)` checks the
concrete kind and returns a read-only reference. The builder's `getDeclaration(id)`
returns an owned clone without aliases to stored data.

The session and published unit use the same [declaration registry](../README.md#declarationrecord).
`getDeclarationRecord(id, requiredState)` defaults to `Registered`, allowing
unfinished or failed metadata. `getDeclaredRecord` accepts `Declared`, `Defining`,
or `Defined`; `getDefinedRecord` requires `Defined`. Both helpers reject failures
and delegate to the common getter, which rejects other requested states. These
checks remain serial. Reference and catch bindings retain their source kind for
library compatibility.

The session's `TypeRegistry` owns canonical records, reservation and completion
state, structural interning, persistent type IDs, and frontend nominal views.
The builder delegates type operations to it and coordinates dependencies involving
declaration specializations. `getTypeRecord` requires completed records by default;
`getTypeState` exposes readiness. Snapshots read that same readiness from their
isolated registry rather than retaining a separate type-state vector.
`findType` looks up completed nominal types by declaration local ID. Other types
use a separate structural hash index followed by full equality checks. Names
and persistent IDs do not affect lookup. Interning and duplicate validation
reuse these indexes. Completion rejects a second type local ID for an existing
nominal declaration or structural description before changing the reservation.
References to a rejected reservation keep their original local ID; callers that
want to reuse a completed type use interning instead. Nominal interning also
rejects conflicting descriptions. Registry copies own their indexes;
lookup ignores types excluded from a published selection.

Canonical type storage preserves record references as later declarations reserve
and complete more types. Type local IDs still identify indexed slots; published
selections and snapshots retain isolated registry copies bound to their own
declarations, without frontend caches. Stable references do not provide
synchronization: reservation, completion, and persistent ID assignment remain
serial operations.

Lifetime contracts retain declaration local IDs selected through lexical scope
lookup. Declaration parameter scopes supply named binders and the implicit member
receiver lifetime; a nested lambda can refer to an enclosing binder. Construction
uses those same retained scopes instead of a separate owner-only name search.
Nominal specializations register their binders before preparing member scopes.
Published contracts retain neither the scopes nor a context-wide list of names,
and lifetime uses remain separate from canonical type identity.

Callable body roots belong to the semantic unit's `callableBodies_` table, keyed
by declaration local ID. `finishFunctionConstruction` and
`finishLambdaConstruction` complete declarations and store their roots there.
Cloning a callable contract does not copy an executable root. The builder and
published unit expose `getCallableBody`; a prepared or imported callable without
a local body returns an absent local ID. Unknown and non-callable declarations
are rejected. Snapshots expose only completed callable roots. Publication still
requires bodies for executable declarations and validates every retained root.
Global initializer roots likewise belong to the separate `globalInitializers_`
table. `getGlobalInitializer` preserves checked roots even after constant folding;
variable contracts contain no executable roots. Snapshots expose completed roots
and publication validates their blocks and global ownership. This separation
does not yet make publication or construction safe for concurrent workers.

The builder copies selected definitions into the unit's own registry. Unused
source registrations stay outside it; imported contracts and templates need no
executable body. Publication validates the graph and builds the ownership index,
which supplies children in allocation order to borrow checking and codegen.
Published units and editor snapshots outlive analysis without retaining borrowed
syntax or mutable record aliases. Copying a declaration alone does not transfer
its type or node local IDs between units.

`SyntaxId`, `SemanticNodeId` and `TypeId` address records in one semantic unit.
`DeclarationId` stays the same across frontend lookup, semantic construction,
borrow checking and code generation. It is not serialized into Moon artifacts.
`PersistentTypeId` and `PersistentDeclarationId` are **persistent IDs**: they
identify types and declarations across compilations of the same artifact.

The producer representation API includes:

- [Integer operations](nodes/integer_binary_node.h) with selected arithmetic,
  bitwise, division, remainder or shift operations and ordered operands of one
  resolved integer type. Division and remainder retain explicit signedness and
  use the shared backend checks for zero divisors and signed overflow.
  Unary negation and complement lower to subtraction and XOR with generated
  constants that retain source origins.
  Publication requires matching operand and result types; producers insert
  explicit `ConvertNode` records before combining different widths.

- [Floating operations](nodes/floating_node.h) with selected arithmetic and
  negation. Exact constant bits preserve precision and signed zero. Comparison
  records explicitly distinguish ordered equality from unordered relational
  predicates. Conversion records select precision changes and signed or unsigned
  integer conversions before emission.

- Fixed-array construction with explicit scalar or nested-array operands and
  storage projections for each selected dimension. Publication validates the
  shape at every level. Assignment evaluates its destination once; reads of the
  same storage operation inside its value reuse that address. An optional
  `AssignNode::resultValue` aliases the stored value before conversion. For
  example, an indexed i8 store can yield its original i64 operand. Publication
  rejects unrelated result expressions, and checking and codegen evaluate the
  shared operand once. Index projections can also read the inline storage of an
  evaluated array value. Published semantic effects identify ownership transfers,
  including transfers from conditional and exhaustive match arms and through
  unsafe value scopes; array emission does not infer moves or perform semantic analysis. Global
  arrays retain nested image constants or ordered startup operations from the
  existing evaluator, including ordinary and generic call results.

- Numeric precision, unsized arrays, lambda environment requirements and nominal
  interface membership in [type records](type.h). Display names are diagnostic
  metadata. Lifetime names and resolved uses live on [declarations](../declaration.h)
  so they do not split type or specialization identity.
- `reserveSpecialization(key)` to reuse an instance before its body is complete.
  Lookup also returns failed instances, whose state can be inspected but cannot
  be reset. Completing an instance must retain its reserved key.
- `IterateNode` with an optional selected factory, a selected next method and
  resolved result variants. `MatchArm` distinguishes value, variant, typed and
  wildcard patterns; payload positions refer to binding declarations and retain
  their own source origins. Variant tags are signed and stored on declarations.
- Ordered function capture descriptions, checked against `ClosureNode` operands
  and capture modes. Indirect call operands precede arguments in tree traversal;
  field construction operands retain source evaluation order, and enum
  construction identifies its selected variant. Capture slots retain constness.
- [Constant evaluation results](constant_eval_result.h) containing exact scalar bits, byte strings
  and typed nested array elements. A [global initialization](initialization.h)
  has either a constant evaluation result or a runtime operation. Startup refusal reasons retain
  their source origins. Results do not encode target layout or contain LLVM data.
- `SemanticUnit` exposes immutable declaration identity metadata through its
  declaration records. Codegen requests `linkerSymbol(id, role)`,
  `instanceSymbol(origin, instance, role)`, or `artifactIdentity(id)` directly on
  the program, with the same declaration handles used by analysis.
  The registry handles source keys, import reuse and delayed specialization or
  generated-member derivation. It retains owned structural type recipes rather
  than frontend type pointers.
- `persistentId()` overloads for declarations and types. These read stored persistent IDs;
  they never traverse or encode records. Original persistent IDs can be passed to
  `reserveDeclaration()` or assigned with `bindPersistentId()`. Primitive persistent IDs
  are assigned when types complete; instance persistent IDs are assigned at reservation
  when their inputs are known. Dependency notifications assign waiting persistent
  IDs as soon as an input becomes available, without waiting for function bodies or
  publication. Local IDs never appear in the persistent encoding. The
  registry also reuses generated declarations by origin, owner and role,
  including declarations already restored from a bundle.

Publication validates retained Moon template syntax at this storage boundary,
including required expression operands and nested node kinds. Templates remain
owned bytes; executable semantic records never retain the decoded AST. Serialized
identity fields use `persistent_id` and `declaration_persistent_id`. These checks
do not replace semantic analysis of a template's concrete specializations.

See the [stage-decoupling plan](../../../stage-decoupling-plan.md) for the
stage boundaries and verification results.

Persistent IDs identify entities across compilations of the same artifact. They
are not promised to remain unchanged after source edits: original declaration
IDs include the artifact hash and source ordinal. `DeclarationId` and `TypeId`
remain local handles for fast lookup and program-ownership checks. A local-only
record can lack a persistent ID when its original artifact identity is unknown;
requesting that ID reports an error instead of assigning one during the read.

Scalar matches retain selected comparison operations on each value arm. Boolean
coverage is recorded explicitly and publication verifies both literal values
before consumers omit the unmatched path. A match binds its discriminant's node
ID to the value evaluated once on entry; tests may
refer to that saved value through explicit conversions. Nested matches have
independent bindings. Foreign functions retain a bodyless `Foreign` definition,
external symbol and unsafe callable signature. Target ABI lowering remains in
the existing backend C emitter.

Local reference bindings use selected borrow conversions and `DereferenceNode`
storage. Ordinary reference parameters preserve caller addresses through the
existing function generator. `MaterializeNode` retains storage for temporary
call results and array arguments for the duration of a borrowed call. Primitive
literal arguments retain the existing diagnostic. The checker reuses the
existing loan state and diagnostic builder, keeps source declaration identities
distinct under shadowing, and releases local loans at scope exit. Conditional
storage branches select one address at runtime and retain every possible source
loan while checking. Inferred reference returns retain all borrowed call-input
origins, reject local storage escaping a function, and distinguish immediate
reads from references retained beyond a temporary argument's lifetime. Unsafe
blocks and match arms retain origins and reject references to expired locals.
Named lifetimes use declaration identities and type-use contracts, separate
from interned type identity. Array views use `ArrayToView` conversions,
`ArrayQueryNode` shape reads and ordered runtime coordinates on `IndexNode`.
They retain their source loans across parameters, returns and local aliases.
Callable environments and aggregate holders remain outside this temporary
consumer boundary.

Safe named function values use `FunctionValueNode`, retaining the selected
function declaration rather than a source name. Indirect `CallNode` operations
retain their signature and evaluate the callable before arguments. Function
pointer storage is resource-free; reference results retain borrowed argument
origins through the same checking rules as direct calls. Callable signatures
also retain nested lifetime contracts.

Enums without payloads retain a nominal type and an explicit integer
representation on `EnumDeclarationRecord`. `EnumToInteger` exposes that
representation before ordinary numeric conversions. Finite match coverage is
validated from actual Boolean constants or the enum's complete set of variant
tags before codegen omits the final failed-test edge.

Payload enums retain variant argument types, selected constructions and typed
match bindings. Concrete generic instances preserve their template identities
and source origins. The existing enum layout builder owns LLVM storage and
payload field offsets. Nested resource-free payloads move as inline aggregates;
arrays containing enums and unsafe raw initialization use the same storage.
The checker discovers payload transfers before deciding whether a match consumes
its input. Borrowed bindings refer to the original payload storage, while a
consuming match owns a separate input copy. Reference payloads retain external
storage origins through construction, calls, moves and control-flow joins. Their
loans and scope bounds prevent moving a live referent or retaining a local
reference beyond its lifetime.

`TypeQueryNode` keeps size and alignment dependent on the backend's target.
Static string constants own their exact bytes, including embedded zeroes, and
`StaticPointerQueryNode` selects length or raw address extraction. Explicit
pointer conversions retain null and static-to-raw argument behavior. Scalar
`RawMemoryNode` accesses preserve pointer/index/value order and require an unsafe
boundary in the semantic checker before LLVM emission.

`AddressOf` retains the address of published storage. Unsafe
`RawPointerAsReference` conversions keep named-pointer lifetime anchors separate
from tracked loans, so a local pointer cannot grant an escaping reference.
Implicit raw-pointer call arguments retain the parameter type selected by
existing overload resolution. `TypeTestNode` retains its checked operand and
resolved Boolean result; emission does not evaluate that operand.

`IntrinsicNode` retains a selected stage-independent intrinsic identity and
explicitly converted operands. Existing intrinsic generators accept evaluated
LLVM operands from the semantic consumer. Bit, memory, print, atomic, file, and
network operations use this shared lowering. Publication verifies each selected operand and result representation;
the checker enforces the shared unsafe rule and argument conversion contract.
Atomic widths and acquire/release operations remain explicit. File and socket
results retain the existing native helper behavior, including failure statuses.

Target predicates retain validated literal names and resolve against the backend
compilation target. Constant branches emit only their selected arm. SIMD and
matrix kernels retain their existing scalar calling convention and CPU guards.
Target alignment queries feed explicit allocation operations; constant alignment
uses the existing allocation helper directly. Raw resource-free initialization
publishes a store, with an exact zero representation when no value is supplied.
Destruction of a resource-free element evaluates its pointer and performs no drop.

Class methods publish a separate receiver declaration and receiver type.
Their parameter and lifetime lists contain only explicit parameters. Calls retain the selected
method declaration and converted receiver; construction retains its selected
initializer. `MethodResultView` preserves representation while applying a const
method's receiver-dependent result permissions. Publication checks the method
contract, and borrow checking permits the inverse view only at that method's
return boundary.

Class records retain selected destructor identities. The existing scope manager
tracks semantic allocations with ownership flags and cleanup emission. Returns, loop exits and ordinary scope
exits release remaining owners. Aggregate transfers suppress source cleanup;
conditional and block results retain their new owners. Raw memory destruction
is explicit and requires an unsafe boundary. Enum matches distinguish borrowed
payload storage from consumed payloads and release ignored owning payloads.

Class index analysis retains selected getters and their receiver/index storage
without emitting an unused getter for a write. `EvaluateNode` binds intermediate
values or storage in source order, performs its selected operation, then yields
its selected result. Its bindings are local to the node. Indexed assignment
uses the setter directly; compound assignment reuses the same receiver and
index buffer across getter and setter calls.

Constructor field analysis reports first writes directly through
`resolveFieldInitialization` before publication. Owned field projections retain
independent initialization and move state; whole-object use requires all fields
to remain initialized. Cleanup flags identify field storage by its base and
projection, so separately emitted addresses share ownership decisions. Restoring
a field restores its nested ownership flags without reviving unrelated fields.
Class fields containing enums retain their payload reference origins through
moves and returns. Unsafe methods retain their call safety contract independently
of their ABI; operations in their bodies still require explicit unsafe blocks.

Packed and explicitly aligned classes share the existing ABI layout helper.
Memory accesses use alignment proved for their actual addresses, including
aggregate transfers and nested cleanup. Generic class and method templates
retain source syntax; concrete instances retain specialization identities,
selected constructors and separate receiver declarations. Class nominal members
describe stored fields; method ownership is recorded on the callable declarations.
Class records are finalized after extension analysis so their selected destructor
includes methods added by partial definitions.

Named class and interface lifetime binders belong to their declaration records;
receiver lifetime uses have their own kind. Variadic Sun specializations publish
fixed and expanded parameters in call order. C variadic signatures retain their
variadic flag and calls publish explicit trailing argument promotions.

Interface method requirements use contract declarations. Class records map
requirements to selected concrete implementations; interface members describe
dynamic method slots and interface fields are recorded separately. Generic
requirements retain template source while concrete instances publish selected
contracts. Borrowed interface values retain their object and vtable together in
storage and across returns. The backend owns the view layout and vtable globals.

For-in loops publish selected protocol calls, hidden storage for temporary
containers and factory results, payload matches, and explicit loop exits. These
use the same call, block, match and loop consumers as ordinary source operations.
The binding is scoped to the yielded-value arm, and iteration stops on any
result other than Some, preserving the existing protocol behavior.

Lambda declarations publish their parameters, body and ordered captures before
consumers run. Closure values carry explicit capture operations and a lexical
environment anchor when they allocate captured storage. The checker retains
borrow origins, rejects escaping environments and enforces named callback
lifetimes at stores and calls. Owned captures transfer into the environment;
the creator and callable body share cleanup flags across replacements. An
invocation must restore owned captures before returning so later calls retain
valid storage. LLVM closure layouts and forwarding functions remain backend data.

Bound method closures retain their selected receiver directly and use a backend
forwarding function with the existing closure calling convention. Temporary
capture loans belong to the call evaluating them, so nested later arguments
cannot release earlier receiver loans. Captured class fields share their
creator's ownership flags alongside the captured root.

Exception declarations publish their bounded-payload role and immediate family
parent. Throws carry explicit payload operations and selected rethrow bindings;
protected blocks carry ordered typed or anonymous handlers. Ownership checking
joins states at exceptional edges and rejects use of consumed caught values.
The existing exception generator consumes these records for native unwinding,
concrete family rethrows and the throwing-entrypoint reporting boundary.
Constructor fields have unwind-only ownership until construction succeeds.
Call and aggregate operands retain ownership until every operand succeeds;
proven transfers omit redundant cleanup on dominated control-flow paths.

Trace intrinsics retain the selected direct catch binding. The checker ties
borrowed frame arrays to that handler's lifetime and rejects moved or escaped
catch storage. Reporting and trace extraction use the existing exception
generator without reading analyzed syntax.

Thread intrinsics publish their selected callable or result type and converted
operands. The existing thread generator consumes evaluated values and cleanup
callbacks, retaining the established context layout, allocation-failure cleanup
and worker trampoline. Joining transfers the worker result into checked caller
storage. Compound results built from callbacks retain their captured-frame
origins even when their declared fields hide the callback behind a raw handle.

Foreign callable values preserve the selected unsafe signature. Backend wrappers
use the existing C ABI emitter for indirect calls, including argument attributes
and result marshalling. Borrowed C array views retain the existing view layout.

Owned interface values retain allocation, receiver, table and cleanup pointers
in their existing backend layout. Borrowing selects the embedded two-pointer
view; upcasting transfers ownership while replacing only the dispatch table.
The ordinary scope manager invokes the stored cleanup function exactly once.

Method signatures publish a semantic receiver separately from their explicit
parameter types. Resolved call operands remain in evaluation order, with the
receiver first; validation maps these operands to receiver and parameter types. LLVM entrypoints retain
the established method closure convention: calls package the function and
receiver, and method bodies extract the receiver once. Constructors, destructors,
bound methods and interface dispatch share that convention with imported code.

Imported declarations retain exact persistent identities and external symbols.
Imported globals have no consumer-owned initializer; dependency startup ordering
remains with the driver. Foreign globals retain their native symbol and require
an unsafe access boundary. Both consumers share the existing C global emitter.
Compatible nominal borrows between library revisions retain directed type-pair
authorizations in the published program. Ordinary borrow checks still enforce
mutability, initialization and lifetime constraints on the original storage.

Exception declarations retain the target-independent field signature used by the
existing runtime ABI. The backend combines it with the selected target size and
alignment, preserving identity for compound payloads raised by imported code.

Generated test runners use the same published function bodies as ordinary source.
Checked integer-to-enum decoding retains the target type and both result variant
identities. The backend compares values before narrowing, preserving signed and
unsigned limits. Raw fixed-array storage uses the same explicit memory and
ownership operations as other aggregates.

Module-level C layout and target assertions are explicit semantic roots in
`targetAssertions()`. Publication requires literal operands and a concrete class
for layout checks. The borrow checker visits these roots; the existing intrinsic
generator verifies their requirements against the selected backend target before
emitting executable bodies. Moon library assertions retain these checks in consumers.

Class conformance is completed on `ClassDeclarationRecord`, alongside selected
interface method bindings. Interface type records retain only their parent
interface. This keeps recursive type reservation independent from class
conformance that becomes available later during declaration analysis.

Class identity may be referenced before its storage shape resolves. Ordered class
fields therefore live on `ClassDeclarationRecord`, alongside completed interface
conformance. Semantic consumers use `nominalMembers` to read class fields, enum
variants, or interface method slots from their published owner.

During frontend analysis, class, interface, and enum records store their mutable
definitions inline. Their nominal type views only borrow those records. Record
cloning removes frontend data, and publication rejects retained mutable
definitions. Published metadata remains independent of the analysis session.

Typed match arms retain their selected variants and reference type. Concrete
class patterns and enum payload patterns share checked binding identities;
interface borrows preserve their existing view representation. Index getter calls
record their indexing protocol so returned borrows follow the receiver rather
than the temporary buffer of index values.

The driver retains the constructed semantic unit and prepared library syntax
metadata separately. Definition-scope binding finishes during analysis; metadata
extraction follows construction. The library writer receives neither the analyzer
nor an annotated AST. Concrete signatures and constants are serialized from
semantic records; retained templates use the existing Moon syntax format.

Constant evaluation can request prerequisite body analysis before all declarations
are ready. Those checked decisions remain in `ProgramAnalysisResult` and are reused by
the separate construction traversal. Neither prerequisite checking nor constant
evaluation requires constructing a semantic tree.

Ownership transfers and explicit destructor cleanup are completed by
`SemanticUnitBuilder` before publication. These effects describe execution,
including whether moving an enum payload consumes its match input. They are
available before borrow checking and remain unchanged afterward.
`BorrowChecker::check(const SemanticUnit&)` validates moves, loans and
lifetimes. The driver requires successful checking before calling codegen, which
consumes only `const SemanticUnit&` and owns its LLVM state separately.

Analysis stage entry points return `AnalysisOutcome`: `result` contains successful
output, while `error` and `partial` carry a compiler diagnostic and incomplete
checked decisions on failure. `hasSucceeded()` distinguishes the paths. The
driver passes the legacy whole-program outcome to
`SemanticUnitBuilder::constructProgram`, which owns snapshot recovery and returns
a constructed outcome. The driver has no snapshot-recovery lambda. No analysis entry point takes a partial-result
output parameter. Command-line compilation uses `takeResult()` to propagate the
retained diagnostic at its existing exception boundary. Invalid lifecycle calls
and unexpected implementation exceptions can still throw directly.
