# Stage decoupling: consumer inventory

Audited December 7, 2026 against the working tree. This completes the consumer
inventory phase of the [plan](stage-decoupling-plan.md). This snapshot predates
semantic storage; the plan records its current implementation status.

The [access index](stage-decoupling-access-index.md) records matching files and
line numbers for each field/access family across first-party headers,
implementations, and tests. It includes producers, readers, serialization,
reset paths, and wrapper methods. Shared method names can also match semantic
types; use the ownership tables below to interpret those matches. Paths below
are relative to this repository.

## Verified branch baseline

This inventory was rechecked against branch `separate_sun_types_from_llvm_layouts` at
commit `734c4fa4ed1252b7d16c9ad82ddcb2e528490118` (`codegen: Separate LLVM layouts
from semantic types`). The compiler source and tests had no staged or unstaged
changes at verification; the migration documents were local additions. The access
index was regenerated from this checkout, including updated source line numbers.

The branch already includes these boundaries, which the remaining migration must
preserve:

- Semantic types no longer construct or cache LLVM representations.
  [LLVMTypeResolver](include/codegen/llvm_type_resolver.h) owns context-local
  caches and a target-layout snapshot. Its current keys are semantic object
  addresses; program/type IDs are still future work.
- Builtin layouts and names live in
  [llvm_value_layouts.h](include/codegen/llvm_value_layouts.h) and
  [llvm_struct_names.h](include/codegen/llvm_struct_names.h), under codegen.
  [ABI payload validation](src/abi/payload_requirements.cpp) shares these helpers.
  Do not reintroduce the old ABI storage/name headers or semantic LLVM caches.
- [Type-lowering tests](tests/tooling/backend/test_type_lowering.cpp) cover
  independent and concurrent contexts, target layouts, aggregate storage and
  builtin layouts. The [semantic-header check](tests/tooling/backend/semantic_type_headers.cpp)
  compiles without the test precompiled header. These are existing tests to retain,
  not new test results from this inventory verification.
- [Native compilation](src/driver/parallel_compilation/native_compilation.cpp)
  already partitions emitted LLVM and compiles units with workers. Preserve this
  backend behavior. Deferring parallel frontend analysis and independent LLVM
  generation does not mean removing existing native-compilation parallelism.

The AST payloads, mutable type registry and downstream AST consumers described
below remain present on this branch. The branch does not yet provide SemanticTree,
immutable semantic publication or separate borrow results.

## Ownership vocabulary

- **Syntax** retains written names, annotations, capture clauses, documentation,
  visibility, source positions and source-file context. Prepared syntax has its
  own session-local identity, separate from declaration identity.
- **Declarations** are program-owned records for modules, functions, variables,
  parameters, fields, variants, aliases and generated declarations. They retain
  persistent identity, artifact provenance, symbol spelling and source mappings.
- **Types** are program-owned language descriptions addressed by typed IDs.
  Recursive nominal types are reserved before their members are completed.
- **Operations** are resolved SemanticTree nodes: values, storage, calls,
  conversions, construction, closures and structured control flow.
- **Builder** owns unfinished records, name lookup, specialization environments,
  temporary analysis state and generated operations. Publication consumes it.
- **Borrow results** own transfer and cleanup-suppression decisions indexed by
  semantic node ID. Loan state and speculative decisions stay in the checker.
- **Import/export records** connect semantic declarations and retained template
  syntax to the existing Moon schema. They are not annotations on syntax.

## Fields in `include/ast/analysis.h`

Every data member is accounted for below. The access-index section named after
the field lists its current access sites. Repeated field names share an index
section; their owners are distinguished here. Semantic analysis writes these
fields unless a different producer is specified.

| Current field | Current production and consumption | Replacement owner and obligation |
| --- | --- | --- |
| `ExprAnalysis::declaration` | Declaration identity/import passes; naming, scopes, specialization, constant evaluation, emission, export and tooling through AST identity access | Declarations plus source mapping. Preserve parameter identities, session checking and persistent ownership links; functions and prototypes denote one declaration. |
| `ExprAnalysis::targetDeclaration` | Expression/call/member resolution; codegen symbol selection and constant evaluator declaration lookup | Explicit declaration operand on references, storage and calls. Do not recover the selected declaration from a written name. |
| `ExprAnalysis::resolvedType` | Type/body analysis and generated nodes; nearly all codegen and borrow visitors, constants, hover and export | Type ID on each typed operation/declaration. Written annotations remain syntax. |
| `ExprAnalysis::moved` | Borrow checker writes, including speculative match traversal; cleanup, assignment, calls, arrays, returns and matching read | Borrow results keyed by operation ID. Discovery must not modify published operations or final decisions. |
| `ReturnAnalysis::targetType` | Return analysis; return emission | Explicit conversion to the declared return type in the return operation. |
| `StructLiteralAnalysis::fields` | Expression analyzer fills IDs in source order; class emission and in-place variable initialization read | Construction operands identify selected fields and preserve source evaluation order. |
| `PrototypeAnalysis::captures` | Signature analysis and generic substitution; borrow checker and lambda emission read | Closure descriptor with captured declaration, type, capture mode and stable environment order. Preserve written capture lists separately. |
| `PrototypeAnalysis::declaration` | Same identity API as function/lambda node | Canonical function declaration; no duplicate identity for the prototype. |
| `PrototypeAnalysis::qualifiedName` | Naming and specialization; symbols, diagnostics, metadata and tooling | Declaration display/lookup name; external symbol identity remains separately defined. |
| `PrototypeAnalysis::resolvedParamTypes`, `resolvedParamTypesSet` | Signature resolution; calls, borrow checking, constant execution, emission, hover and metadata | Completed callable signature with ordered parameter IDs/types. An empty parameter list is a valid resolved signature. |
| `PrototypeAnalysis::resolvedReturnType` | Signature/body resolution; calls, returns, codegen, hover and metadata | Callable signature return type, distinct from source return annotation. |
| `PrototypeAnalysis::resolvedVariadicTypes`, `resolvedVariadicTypesSet` | Generic specialization; signature and parameter consumers, emission | Concrete pack types and parameter identities. Preserve unresolved versus resolved-empty distinction in the builder and specialization key. |
| `PrototypeAnalysis::typeBindings` | Generic specialization; specialized analysis and hover rendering | Specialization environment; published source-query substitution metadata where tooling needs it. |
| `FunctionAnalysis::specializations` | Generic specializer owns cloned bodies; body-analysis pass, borrow traversal and emission enumerate | Concrete declaration records retain specialization identity, generic origin and arguments; bodies live in the SemanticTree. Generic declarations retain immutable template syntax and context. |
| `ClassAnalysis::qualifiedName` | Naming/type registration; class emission, diagnostics, export/tooling | Declaration name. |
| `ClassAnalysis::specializations` | Generic specializer and specialization pass; borrow traversal, codegen and export | Concrete declarations and types in the existing tables, including generated specialized members; bodies live in the SemanticTree. |
| `InterfaceAnalysis::qualifiedName` | Naming/type registration; interface/type consumers and metadata | Declaration name. |
| `ForInAnalysis::resolvedLoopVarType` | Control-flow analysis; borrow checker, loops and hover | Loop binding declaration/type. |
| `ForInAnalysis::iteratorFactory`, `iteratorNext`, `iteratorResultType` | `analysis_control_flow.cpp` selects protocol; `codegen/loops/loops.cpp` reads it through `forInAnalysis()` | Resolved structured iteration operation with selected protocol declarations and result type. Preserve direct-iterator case without a factory. |
| `MemberAccessAnalysis::resolvedTypeArgs` | Generic member resolution; specialization and emission | Resolved type arguments on selected operation/specialization, not mutable syntax annotations. |
| `MemberAccessAnalysis::resolvedVariadicArgTypes` | Member call analysis and specialization selection | Builder specialization key; concrete call signature after selection. |
| `MemberAccessAnalysis::qualifiedName` | Member/module resolution, also member-assignment wrapper; emission | Selected declaration on operation; printable name belongs to declaration. |
| `MemberAccessAnalysis::isBoundMethodRef` | Member analysis; method-reference emission | Explicit bound-method closure operation, with receiver and selected method. |
| `MemberAccessAnalysis::fieldWrite` | Field-initialization walk; member assignment emission | Assignment operation distinguishes replacing a live value from starting its lifetime. This is a semantic initialization proof, not a borrow-check move flag. |
| `CallAnalysis::initializedFields` | Field-initialization analysis records constructor-helper effects and reads them during checking | Builder effect summary; retain declaration IDs in the semantic call/effect record if later validation needs them. |
| `CallAnalysis::argConversions` | Call analysis; argument emission | Ordered explicit argument conversion operations. Preserve evaluation order and ownership behavior. |
| `GenericCallAnalysis::resolvedTypeArgs` | Generic call analysis; intrinsics, constant evaluation, generic emission and hover | Type arguments on resolved call/intrinsic and concrete declaration record. |
| `GenericCallAnalysis::genericFunctionAST` | Generic resolution; codegen distinguishes function from class construction | Replace pointer discriminator with explicit call versus construction operation and selected declaration. No executable AST back reference. |
| `GenericCallAnalysis::resolvedCalleeType` | Generic call analysis; call-result resolution, borrow checker and emission | Selected callable signature ID on call. |
| `GenericCallAnalysis::argConversions` | Generic call analysis; argument emission | Same conversion representation as ordinary calls. |
| `DeclareTypeAnalysis::resolvedDeclaredType` | Alias resolution; declaration consumers and hover | Alias declaration's target type ID. |
| `VariableAnalysis::qualifiedName` | Naming/variable resolution; variable/reference/assignment wrappers, codegen and tooling | Declaration name plus selected storage declaration on uses. |
| `VariableAnalysis::globalInit` | Constant evaluator and imported constant adoption; startup validation, array-size resolution, global emission and Moon extraction | Program global-initialization table, with constant value or runtime initializer and ordered startup records. Cloned syntax must no longer share this record. |

## Semantic state outside the analysis structs

| Current storage | Evidence and consumers | Replacement |
| --- | --- | --- |
| `ExprAST::moduleDeclaration_` | Import resolution, naming and type lookup; serializer/deserializer | Import environment and resolved module reference. Keep original spelling for diagnostics and navigation. |
| `precompiled_`, `skipCodegen_`, `symbolPrefix_` | Imports, duplicate suppression, codegen and wire common fields | Declaration artifact provenance and emission policy. Preserve bundle isolation and duplicate behavior. |
| `DeclarationIdentity` members | `declaration_id.h`: imported identity, session, declaration ID, fixed/variadic/type/lifetime parameter IDs; identity pass and serialization | Program declaration ownership; imported persistent identity in import records. Local IDs never become artifact keys. |
| Class/interface field and enum variant `declaration` members | Identity allocation, member selection, type registration and serialization | Member declarations, indexed by source slot. |
| `EnumDefinitionAST::specializations_`, enum/module `qualifiedName` | Generic enum analysis, naming, emission and reset | Concrete declarations and types in the existing tables, and declaration names. Logical module identity can cover multiple syntax fragments/files. |
| `ClassDefinitionAST::compiledSpecializations_` | Import/export, generic class analysis and emission; mutable method access clears it | Artifact availability records keyed by the existing persistent specialization encoding. Do not confuse compiled availability with semantic instantiation. |
| `PatternBinding::resolvedType`, `declaration` | Enum/control-flow analysis; borrow checking, enum/match emission, hover and identity reset | Semantic binding declarations with source spans and payload projection operations. |
| `MatchArm::resolvedVariantTag`, `matchedVariantTags` | Enum/control-flow analysis, expression properties, borrow checking and enum emission | Resolved arm pattern data. Preserve negative tags, multiple covered variants and arm order. `bindingType` remains written syntax. |
| `ArrayDimension::size` when named | `type_resolver.cpp` writes through a const annotation; serializers read dimensions | Resolved array type extent. Numeric literal extent remains syntax; named extent resolution must not overwrite syntax. |
| `TypeAnnotation::declarationPersistentId`, constraint/interface persistent keys | Deserialization, generic cloning, type resolution, serialization | Imported type-reference records/environment. Export combines these with source annotations at the wire boundary. |
| `VariableCreationAST::importedConstant_` | Deserializer sets; declaration collection adopts its resolved type | Semantic import record, then typed constant/global-init record. |
| `FunctionAST::fieldInitializerCount_`, `synthesizedConstructor_` | Field-initializer preparation, specialization, initialization checking, serialization | Generated constructor declaration/body provenance and initialization metadata. Keep generated operations out of input syntax. |
| Prototype capture clauses, link name and written signature | Parser, serialization, lowering and import preparation; extern link names can be rewritten by driver | Source clauses stay syntax; computed capture descriptors, bound native symbol and concrete signature belong to declarations. |
| `ast::Capture` | Type, declaration ID, capture mode and source information used by analysis, borrow checking and closure emission | Semantic closure metadata; move semantic fields/types out of AST headers. |
| `TypeParameter::toSunType()` | Syntax helper constructs a semantic type from a declaration table | Builder type-resolution helper; source type parameter remains a syntax description. |
| Mutable bodies, fields, methods, signatures and type arguments | Lowering, partial/extension handling, field initialization, specialization and generated main/test helpers | Preparation may rewrite owned syntax before analysis. Semantic production creates builder-owned declarations/operations from read-only prepared syntax. |

`ExprAST::isLvalue()` and `isTemporary()` are also semantic shortcuts currently
based on syntax kind. Their consumers need explicit storage/value category and
value-lifetime behavior in operations. Simply copying those predicates to a new
node enum would retain the coupling.

## Consumers that need more than renamed accessors

### Semantic production and constant evaluation

`semantic_analyzer.h` orders imports, identities, names, registration, bodies,
specialization bodies and global initialization. Its `prepareGenerated()` paths
must reserve and build semantic declarations without annotating generated syntax.
`AnalysisResults` currently contains a declaration table and shared mutable
`TypeRegistry`; neither is a published immutable program.

`DeclarationRecord::astNode` is a back reference used beyond diagnostics.
`constants/constant_evaluator.cpp` follows resolved declaration IDs to function
and global AST nodes, interprets bodies, writes global decisions, and validates
source-order startup reads. It must evaluate resolved operations through builder
access, with cycle/step state private to the evaluator. Preserve the distinction between evaluated values and
startup decisions, refusal reasons, imported constants and evaluation order.
Do not replace source-order startup semantics with dependency reordering.

`TypeRegistry::getClass/getInterface/getEnum` may create types, and overloads
assign names. `getSpecialized*` configures mutable objects. Codegen's current
registry access (for example generic construction in `classes/classes.cpp`) must
be replaced with read-only type lookup. `SpecializationKey` retains its existing
source, enclosing declaration, type arguments and optional variadic-pack meaning;
convert its type references to program-owned IDs without changing equality or
persistent encoding rules.

### Borrow checking and cleanup

`borrow_checker.cpp` consumes types, call conversions/signatures, captures, loop
bindings and match payloads while keeping loans, lifetimes and scope state in the
checker. Its `setMoved()` calls affect returns, variables, assignments, arguments,
arrays and discriminants. `checkMatchExpr()` copies the checker for discovery,
but the copy still sees the same AST and can write move flags. The replacement
needs isolated speculative result storage and a final result indexed by semantic
node IDs. Preserve the existing algorithm and validation order.

Codegen reads move decisions across compound-value cleanup and exceptional paths.
Every current `isMoved()` consumer in the access index needs the corresponding
borrow-result query. A const program with mutable pointees is insufficient.

### Code generation and debug information

All expression/statement visitors currently receive AST nodes. Replace their
inputs with resolved operations, including selected constructors, fields,
interface slots, direct/indirect call signatures and conversions. Existing
constructor selection and type-based classification in `classes/classes.cpp`
and `variables/variable_creation.cpp` must be settled before publication.
Backend symbol registries may still map declaration IDs to emitted LLVM values.

`functions/functions_lambdas.cpp` reads `getCaptures()`; the audit found no
`setCaptures()` in codegen. Its mutable signatures and casts are not evidence of
capture analysis during emission. Preserve the existing capture order.

Keep `LLVMTypeResolver`, `LLVMValueLayouts`, ABI layouts, module partitioning,
optimization and linking. Replace semantic pointer cache keys with program/type
identity when the new storage lands. Debug info and exception traces need source
spans, declaration names, resolved signatures and type layouts through read-only
queries; target layout remains backend-owned. `debug/ast_dot_generator.cpp`
continues to show syntax, while `debug/scope_tree_generator.cpp` currently reads
`SemanticScope` and needs a read-only semantic/tooling scope view.

### Driver and generated entry points

`driver/pipeline/execution.cpp` currently retains `analyzedTree_` because records
point into it, handles tests before analysis, builds the main-result adapter after
analysis, borrow-checks the AST, invokes `metadataCallback_` with AST/analyzer,
then emits LLVM. Move test runners and main-result adapters before semantic
publication and checking. Change callbacks to explicit syntax/template and
semantic inputs. Preserve initialization priority and native/JIT entry behavior.
Only successful checking may create the codegen handle. Object, LLVM, executable,
JIT and Moon entry paths must all obey that gate; tooling failure snapshots cannot
reach it.

### Moon, cloning and reset

`serialization/ast_serializer.cpp` already serializes syntax rather than every
computed analysis member, but common metadata, persistent declarations, named array
dimensions and constructor metadata cross the boundary. `metadata_extractor.cpp`
adds resolved exported signatures, global types/constants and specialization
availability. Its protobuf mutations are output construction, not evidence that
it mutates semantic input.

`ast_deserializer.cpp` currently attaches identities, artifact flags and imported
constants to syntax. Decode those into import records instead. Keep field numbers,
wire names, native archive/bitcode behavior and existing fixtures. Generic export
still needs immutable template source plus its declaration environment.

`ExprAST::clone()` uses serialization; generic specialization also performs
explicit cloning/substitution. `clearComputedAnalysis()`, `resetAnalysisSession()`
and `src/ast/ast_utils.cpp` reset state with different identity-retention rules.
Remove these annotation paths after direct semantic production replaces them;
do not lose imported persistent identities when rebuilding a session.

### Editor features and diagnostics

`lsp/hover.cpp` reads expression, pattern, loop and signature types and generic
bindings. `declarations.cpp`, `definition.cpp`, `references.cpp` and `rename.cpp`
combine source traversal, name lookup and resolved member types. Migrate binding
queries to semantic declaration/source indexes while retaining syntax for exact
name ranges, written annotations, comments and formatting. Source mappings must
return multiple instances for a generic source node and distinguish instance
context rather than selecting whichever instance was built last.

`lsp/server/analysis.cpp` and document/navigation handling must retain explicitly
incomplete query results after failed analysis. Diagnostics still use original
source ranges and related locations, including imported template origins.
No completion handler or completion capability was found in the current LSP
sources; the plan's completion requirement is a future query capability, not an
existing completion implementation to port. Semantic tokens and formatting retain
their syntax/source paths where they need no resolved meaning.

## Storage and builder requirements derived from the inventory

These are requirements for the next implementation phase, not new runtime APIs
introduced by this inventory.

1. Allocate typed syntax, semantic-node and semantic-type IDs under a program
   owner. Preserve declaration IDs and persistent identity rules. Validate ownership
   as well as range; equal numeric IDs from separate programs are not interchangeable.
2. Reserve declarations and nominal types before filling signatures, members and
   bodies. Builder state distinguishes reserved, complete and failed records.
   Reopened modules share a logical declaration; source fragments remain separate.
3. Model storage references/projections separately from loaded/computed values.
   Store resolved calls, construction, conversion and closure descriptors explicitly.
   Keep structured branches, loops, matches, unsafe regions, returns and handlers.
4. Store source origin on every operation, including generated operations. Maintain
   source-to-many-instance and instance-to-source mappings, including parameters,
   fields, patterns and generated declaration roles.
5. Generic declaration records retain template syntax and context for the builder
   and export path. Concrete instances use the existing declaration/type tables
   and SemanticTree, with generic origin and arguments on their declarations.
   A builder lookup cache may reuse instances; no separate published template or
   specialization store is required. Published executable bodies must be complete
   without traversal of templates or re-entry into semantic lookup.
6. Publish only after validating IDs, reference kinds, completed signatures/types,
   selected callees/fields/protocols, conversion arity/order, specialization uniqueness,
   source origins and initialization order. Imported declarations may lack bodies;
   source executable declarations may not silently publish unfinished bodies.
7. Transfer ownership on publication and remove mutable aliases, including shared
   type pointers and lazy getters. Read APIs must not allocate missing semantic
   records. Builder-only effect summaries and constant evaluation state stay private.
8. Pair the immutable program with immutable borrow results through the successful
   checker result. Include the owning program identity so results cannot be attached
   to a different program. Incomplete tooling snapshots are a distinct result kind.

## Evidence and validation

The access index covers the field families above in source, headers and tests;
its searches are included so the audit can be repeated after migration. Direct
field searches additionally cover pattern payloads/tags, array extents, imported
type bindings and declaration back references. Broad accessor searches intentionally
include semantic-type methods with the same spelling rather than hiding possible
consumers.

This phase changes documentation only. Validate local Markdown targets, field
coverage against `analysis.h`, and whitespace with `git diff --check`. No compiler
build, CTest result or performance improvement is claimed for this phase. The
implementation phases still require the plan's end-to-end acceptance suite,
including immutable inputs, ownership cleanup, Moon compatibility and tooling.
