# Callable declaration record refactor

Completed and validated. The full build and CTest suite pass: no failures,
with six platform-dependent tests skipped and two benchmark tests disabled.
The current ownership model is summarized in
[the implementation inventory](callable-declaration-record-inventory.md).

## Goal

Make declaration records the authoritative source of resolved callable data.
Remove duplicate signature stores throughout the frontend, including ordinary
functions, methods, generic functions, lambdas, captures, intrinsics, imported
callables, and specialization results.

Keep syntax, lexical scopes, and unfinished inference in frontend construction
data. Keep name lookup indexes in scopes. Neither should own a second resolved
signature.

Apply the same ownership rule to frontend data for all declarations. Split
`SourceDeclarationData` by responsibility and remove it from the declaration
registry, including its ownership of class construction data.

This document records the refactor scope and completion criteria. The implemented
ownership model is documented in `callable-declaration-record-inventory.md` and
the semantic-analysis README. It supports the ownership boundaries in
`parallel-module-compilation-plan.md`; it does not implement parallel module
workers or complete that plan.

## Why change the current design?

Today, `FunctionInfo`, `GenericFunctionInfo`, `SpecializedFunctionInfo`, and
`PrototypeSignature` hold overlapping callable information. `FunctionTable`
stores `FunctionInfo` values, and prototype facts retain another set of resolved
parameter types, return types, and captures. The builder copies resolved data
into `CallableDeclarationRecord` and its concrete subclasses.

Readers must know which copy is ready and which one to update. Generic
specialization adds conversions such as `SpecializedFunctionInfo::asFunctionInfo()`.
Removing these copies makes ownership clearer and reduces synchronization work
before module analysis can run concurrently.

The registry already separates declaration records from `SourceDeclarationData`,
but it currently owns both. For declaration construction, make the ownership boundary
explicit: the registry owns shared semantic results, while module analysis state
owns mutable frontend work. Do not introduce another callable registry.

## Ownership after the refactor

| Data | Authoritative owner |
| --- | --- |
| Callable identity, name, owner, visibility, and provenance | Existing declaration identity and record fields |
| Generated declaration origin, role, slot, and canonical specialization identity | Declaration registry identity metadata |
| Resolved callable type, including result, parameter types, and effects | The canonical type record referenced by `CallableDeclarationRecord::type` |
| Parameter identities, lifetime contracts, and capture descriptions | Callable and parameter declaration records |
| Method properties, foreign linkage, and template metadata | Existing declaration records and their appropriate metadata |
| Syntax references and a borrowed defining scope | Common `DeclarationConstructionData` in module-owned `SemanticAnalysisState`, keyed by `DeclarationId` |
| Pending return inference, capture discovery, and pack expansion | The same module-owned construction data, only while unresolved |
| Other declaration syntax, class construction, and frontend specialization arguments | Module analysis state, keyed by `DeclarationId` |
| Contract/body readiness and retained failures | Declaration registry entries |
| Lookup by name and overload signature | Scope indexes containing declaration IDs |
| Specialization lookup | Specialization service mapping its key to a shared declaration ID |
| Generated syntax ownership | Instantiated syntax storage retained with its owning analysis context |

Construction data belongs to a module analysis context, not a particular worker
thread or the `SemanticAnalyzer` object itself. Retain the state and context while
deferred tasks, template preparation, or editor/export consumers still need them.
Moving a task to another thread does not change that ownership; only one task may
use a mutable context at a time.

Do not add parallel `paramTypes`, `returnType`, or `canThrow` fields to callable
records when the canonical callable type already represents them. Parameter
records still describe individual declarations and their lifetimes; their types
must agree with the callable type when the signature is completed.

Capture descriptions belong to each callable declaration. A structural callable
type may describe its environment requirements, but must not become a second
store of captured variable identities or capture initialization expressions.

## Types to create, change, and remove

Use common `DeclarationConstructionData` in a `DeclarationId`-keyed collection
in module-owned `SemanticAnalysisState` for the borrowed syntax and defining scope
of every declaration. Callable-specific construction data, when needed, contains
only unfinished inference, capture discovery, or pack expansion. Do not attach it to the registry's
`SourceDeclarationData`, and do not store the collection directly on
`SemanticAnalyzer`.

Retain a borrowed syntax reference identifying the function or lambda; use an
explicit prototype reference only for cases such as compiler-owned intrinsic
prototypes that lack that node. Migrate construction readers away from
registry-owned source data.

Split `SourceDeclarationData` instead of moving it unchanged:

- Keep `origin`, `generatedRole`, and `generatedSlot` with registry identity
  metadata. Preserve source-kind metadata needed to interpret identity or
  provenance, independently of live syntax.
- Keep canonical specialization identity arguments in the registry or shared
  specialization service. Move frontend arguments used during resolution to
  module analysis state; do not retain mutable frontend type objects as the
  registry's identity representation.
- Move `astNode`, `classConstruction`, and other construction-only inputs to
  module analysis state, keyed by `DeclarationId`. Defining scopes follow the
  same rule for every declaration kind.

After the split, remove `SourceDeclarationData` storage and frontend accessors
from the registry. A smaller frontend-only `SourceDeclarationData` may remain
in module analysis state for common syntax references, or it may disappear if
the construction types cover its purpose. Choose one owner for each input;
avoid keeping the same syntax reference in both common and callable entries.
Retain `ClassConstructionData` with its new frontend owner; this ownership change
does not require redesigning class analysis.

Replace the signature-owning `FunctionTable` implementation with
`FunctionLookupIndex`. It retains name and exact-signature lookup, but stores
declaration IDs instead of `FunctionInfo` objects or pointers to those objects.
Generic lookup also returns declaration IDs. Keep separate indexes where their
lookup behavior differs; do not merge them merely to reduce the number of types.

Extend existing callable, function, lambda, parameter, and template records only
where an inventory shows missing semantic information. Reuse the registry's
existing declaration states and failure retention. Do not introduce a second
callable lifecycle state machine.

Remove, after their consumers migrate:

- `FunctionInfo` and conversions that copy it.
- `GenericFunctionInfo`; resolve syntax and definition scopes through frontend
  construction data, and resolved template information through records.
- `SpecializedFunctionInfo`; return the specialized declaration ID and obtain
  its record and retained syntax through their existing owners.
- `PrototypeSignature`, `PrototypeFacts`, and `SemanticAnalysisState::prototypes`.
- `applyFunctionInfoToProto()` and builder interfaces that accept duplicate
  signature objects.
- Registry-owned `SourceDeclarationData` and APIs exposing frontend construction
  inputs through shared declaration lookup.

Do not introduce a generic-callable subclass solely to replace
`GenericFunctionInfo`. An ordinary function record with generic parameter
identities and template metadata remains a function declaration.

Prefer existing registry accessors and small read-only query methods. If a
frontend needs `TypePtr` rather than `TypeId`, use the type registry's conversion
or view mechanisms. A convenience view must not cache another writable signature.

## Defining scopes and generic methods

Register each callable's defining scope before resolving its signature. Missing
registration remains an internal error; signature lookup must not capture the
scope of its first requester.

For example:

```sun
/** Holds a value of the supplied type. */
class Box<T> {
  /** Converts a supplied value into the class's value type. */
  method convert<U>(value: U) T { ... }
}
```

The class is defined in its module scope. Preparing the class introduces `T`.
The method's defining scope includes that class parameter scope. Analyzing the
method enters its defining scope and then introduces its own `U`.

For `Box<i32>.convert<f64>`, the method context inherits `T = i32` and adds
`U = f64`. Do not flatten these bindings into a copied list or add a scope cache.
Interface defaults retain their interface definition context, including private
names, when adopted by a class.

Construction data borrows scopes from its owning context's scope tree. Retain
that context and its module analysis state through deferred body checking and
any later template use. Published records
must contain no scope pointers, mutable AST pointers, or inference state.
Existing owned serialized template syntax and declaration environments remain
valid export data; they are distinct from live frontend pointers.

## Declaration and body lifecycle

1. Reserve a callable declaration ID and record before any lookup can return it.
   This includes lambdas, generated callables, and intrinsics.
2. Register names and retain the callable's frontend inputs and defining scope
   in its module analysis state's construction entry, keyed by the reserved ID.
3. Resolve its signature in that scope. Temporary local values are allowed while
   computing it; they must not become another long-lived signature store.
4. Complete parameter records, callable type, and required template metadata,
   including any inference or capture facts required by the contract. Publish
   the completed contract through the registry lifecycle. In the concurrent
   design, readers may observe only the completed immutable contract.
5. Check the remaining body when the scheduling phase permits it. Publish its
   result separately without changing an already published callable contract.
6. Produce the owned semantic program through the existing output boundary, and
   release frontend construction data when its remaining consumers finish.

Separate signature construction from body emission. Currently some builder
paths are disabled when semantic construction is disabled; signature readiness
must no longer depend on that output option. Preparation-only analysis and
editor queries still need canonical callable records.

An unresolved result is not `void`, and an unresolved variadic pack is not an
empty pack. Preserve those distinctions in construction data until completion.
Recursive references may use reserved identities, but consumers requiring a
complete signature must resolve its prerequisites or report the existing error.
Retain failures so repeated requests do not read partial records or retry work.

Generic signatures may refer to registered type-parameter identities. Keep
dependent syntax that cannot yet be resolved in construction/template data;
do not fabricate a concrete signature. Preserve constraints, lifetime binders,
throwing effects, and variadic behavior before removing existing template fields.

## Migration steps

### 1. Inventory readers and establish record readiness

List every producer and consumer of the four signature containers. Cover overload
selection, signature comparison, visibility, foreign calls, method dispatch,
default arguments, lambdas, captures, intrinsics, variadics, export/import, editor
queries, and generated specializations.

Map each field to its authoritative destination. Identify record/type construction
that currently depends on body emission, and remove that dependency first. Resolve
cycles between frontend types and canonical types using existing reserved
identities, rather than adding a permanent fallback signature store.

Inventory `SourceDeclarationData` readers across all declaration kinds as well.
Distinguish identity/provenance queries from syntax and construction queries,
including dependency traversal, generated declarations, class preparation,
specialization, imports, and editor/export consumers.

### 2. Separate registry identity data from frontend construction data

First extract registry-owned identity and provenance information from
`SourceDeclarationData`. Provide explicit identity queries so those callers no
longer depend on the frontend container. Preserve canonical specialization
identity without retaining its frontend resolution inputs in the registry.

Move common declaration syntax and `ClassConstructionData` to module analysis
state keyed by declaration ID. Update their readers to use the owning context.
Apply this ownership split to functions, classes, interfaces, enums, and other
declarations that currently use registry-owned frontend inputs.

Use the common `DeclarationId`-keyed declaration construction collection in
module analysis state for defining scopes and syntax references. Keep
callable-specific unfinished work separate without copying those common inputs. Update module, class, interface, local-function, generated-function, and
intrinsic registration to reserve identities before creating construction entries.

Route construction access through the owning analysis context. Shared declaration
lookup must not return mutable construction entries. Keep deferred work associated
with the context that owns its inputs and retain that context until use finishes.

Keep the current lexical-scope regression tests passing before changing lookup
storage. Remove moved fields from their previous owners as their readers migrate.
Finish by removing the registry's `SourceDeclarationData` storage and frontend
accessors. Temporary adapters must not remain a path from shared registry lookup
to another context's mutable construction data.

### 3. Make ordinary callable records authoritative

Change signature analysis to construct the callable contract for a reserved
declaration ID and return that ID or a read-only reference to its completed record.
Mutable construction belongs exclusively to the analyzing task until publication.
Update builder entry points to consume that identity instead of copying
`FunctionInfo` into another record.

Migrate ordinary functions, methods, foreign declarations, imports, and forward
declarations. Preserve forward-declaration matching and the selected definition's
body ownership. Do not create a second executable body for a source promise.

Replace `FunctionTable` with the ID-based lookup index. Preserve overload order,
duplicate detection, visibility, and exact-signature behavior. Register names
early, but insert or finalize signature keys only when the necessary types are
ready. Avoid stale keys when inference completes.

### 4. Migrate templates and specializations

Change generic lookup to return IDs. Read generic binders and resolved metadata
from records, and syntax/scopes from construction data. Change specialization
results and caches to identify the resulting declaration rather than copying its
signature, captures, name, and syntax ownership.

Preserve specialization identity, recursive specialization handling, deferred
body scheduling, interface defaults, and instance-specific class bindings.
Remove `GenericFunctionInfo` and `SpecializedFunctionInfo` once all readers move.

### 5. Migrate lambdas, captures, intrinsics, and variadics

Reserve lambda identities before signature and capture analysis. Complete their
records when inference and capture discovery finish. Keep temporary capture
construction expressions frontend-owned; publish only the existing owned
semantic descriptions and operations.

Give intrinsics the same declaration lookup path while preserving intrinsic
dispatch metadata. Resolve concrete variadic expansion into canonical callable
and parameter records. Preserve both empty packs and C trailing varargs.

Remove the remaining `FunctionInfo` and prototype-fact uses, including template
detection that currently depends on `PrototypeFacts::isTemplate()`. Use generic
metadata and construction readiness instead. Delete the obsolete types, methods,
includes, tests of removed containers, and compatibility adapters.

### 6. Verify publication and document the final design

Ensure all executable, library, and editor consumers read owned semantic data.
Verify imported and exported signatures, template environments, and lifetime
contracts without relying on live frontend objects. Update the semantic-analysis
README and the parallel compilation plan with the completed ownership changes.

Temporary migration adapters may read canonical records. Do not leave adapters
that synchronize two writable signature stores as the final design.

## Compatibility with parallel module compilation

One compilation session owns shared, thread-safe declaration and type registries.
Declaration and type IDs belong to that session and can be used by every module
task. Workers read completed immutable contracts from those registries; ordinary
cross-module access does not require separate worker registries or ID remapping.

Each module analysis context owns its mutable construction data, private scopes,
expression facts, and body construction. Its `SemanticAnalysisState` holds the
common declaration construction collection. The shared registry coordinates identity,
readiness, retained failures, and publication; it does not own frontend construction
entries for callables or other declarations. Split existing state ownership as needed rather than making
the whole current `SemanticAnalysisState` shared.

Published module bindings and scope parents are shared read-only. Private lookup
indexes and generated local bindings remain with their analysis contexts. The
shared specialization service reserves one identity and publication owner per
specialization. Construction uses private inputs, and deferred bodies are assigned
to their owning module context. A requester must not inspect or mutate another
context's construction map; use the specialization/dependency coordination APIs.

Reserve identities and publish contracts, bodies, or failures through synchronized
registry operations. Perform analysis outside registry locks, and never hold those
locks while waiting for dependencies. Retain stable published records for the
session's consumers. Removing copied signatures does not by itself make registry
storage or type interning thread-safe.

Published signatures must remain unchanged while workers analyze bodies. For a
body-inferred return or another body-dependent contract, resolve the prerequisite
before publication or retain it as an unpublished dependency. Do not silently
change a contract already visible to another worker.

This refactor establishes a simpler ownership model. Scheduling, shared interning,
publication synchronization, and cross-module specialization coordination remain
work in the parallel compilation plan.

## Costs and risks

- Canonical records must be available earlier, including analysis paths that
  currently skip semantic output construction.
- Readers gain registry/type lookups instead of direct access to small copied
  structs. Preserve indexes and measure meaningful performance changes before
  adding caches.
- Inference, recursion, and generic dependent signatures make readiness explicit.
  Missing, incomplete, failed, and complete declarations must remain distinct.
- This touches many frontend consumers. Migrate in buildable steps and remove
  obsolete representations promptly so the transition does not become permanent.
- Imported templates, forward declarations, and lambda environments have distinct
  requirements. Share ownership rules without forcing identical analysis paths.

## Validation and completion criteria

Reuse existing focused tests for lexical lookup, nested class/method parameters,
interface defaults, overloads, forward declarations, foreign calls, intrinsics,
lambda inference and captures, empty variadic packs, and specialization identity.
Keep the recently added missing-scope and conflicting-requester-scope tests.

Add tests only for uncovered behavior: canonical signatures available without
body emission, failures retained without exposing partial signatures, and imported
or published records remaining usable after frontend construction data is gone.
Check that deferred callable work retains its owning analysis context and that
construction entries are retrieved from that context by declaration identity.
Verify that generated and specialized identities remain stable after the source
data split, and that class preparation and dependency traversal still use the
correct definition context. Registry identity and published-record queries must
remain usable after module frontend data is released.
Do not retain tests whose only purpose is to exercise deleted signature containers.

Run the relevant focused tests after each migration step. At completion, run:

```sh
cmake --build build -j$(($(nproc)/2))
SUN_PATH=$PWD ctest --test-dir build -j$(($(nproc)/2))
```

The refactor is complete when every callable has a declaration identity; resolved
callable data has one authoritative semantic representation; scope lookup and
specialization results carry IDs; and all five obsolete types (`FunctionInfo`,
`GenericFunctionInfo`, `SpecializedFunctionInfo`, `PrototypeSignature`, and
`PrototypeFacts`) are removed. The registry no longer stores `SourceDeclarationData`
or exposes frontend construction inputs. Construction entries for all declaration
kinds are owned by module analysis state and keyed by declaration identity, while
the shared registry owns identity metadata, semantic results, and publication state.
Live syntax, defining scopes, and unfinished
work remain frontend-only, with no change to language behavior or deferred body order.
