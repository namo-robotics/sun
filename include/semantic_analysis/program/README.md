# Semantic program storage

`sun::semantic_analysis::program` holds the resolved data produced by semantic
analysis and read by later compiler phases. The diagram shows the intended
pipeline: **blue is stored data; orange is work performed by the compiler**.
The storage API exists today; production analysis and downstream consumers have
not yet migrated to it.

```mermaid
flowchart TD
    Syntax["AST"] --> Analyze
    Imports["Imported declarations"] --> Analyze

    subgraph Analysis["Semantic analysis"]
        Analyze["Resolve declarations and types"]
        Builder["SemanticProgramBuilder"]
        Publish["Validate and publish"]
        Analyze -->|Build records| Builder
        Builder --> Publish
    end

    Publish --> Program
    subgraph Program["SemanticProgram"]
        Tree["SemanticTree"]
        Declarations["DeclarationTable"]
        Types["TypeTable"]
        Sources["Source mappings"]
        Initialization["Initialization order"]
    end

    Program --> Borrow["Borrow checking"]
    Borrow -->|On success| Results["Borrow results"]
    Program --> Checked["Checked program"]
    Results --> Checked
    Checked --> Codegen["Codegen"]
    Codegen --> LLVM["LLVM IR"]
    Program --> Tooling["Tooling queries"]

    classDef data fill:#dbeafe,stroke:#2563eb,color:#172554;
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407;
    class Syntax,Imports,Builder,Tree,Declarations,Types,Sources,Initialization,Results,Checked,LLVM data;
    class Analyze,Publish,Borrow,Codegen,Tooling operation;
    style Analysis fill:#fff7ed,stroke:#ea580c,color:#431407;
    style Program fill:#eff6ff,stroke:#2563eb,color:#172554;
```

During semantic analysis, the [builder](semantic_program_builder.h) assigns local
IDs and fills in declarations, types and body nodes. Assigning a local ID before
filling its record allows recursive declarations to refer to each other. Publication
checks that construction is complete, consumes the builder and exposes a
read-only [program](semantic_program.h). It does not perform borrow checking.

Borrow checking reads that program and produces separate ownership decisions.
Codegen then walks each function's [semantic tree](semantic_tree.h), reads its
resolved declarations and types, and applies the borrow results when emitting
LLVM. Each handler is selected with `switch (node.kind())` and explicitly walks
the operands it needs. `children()` lists structural edges for general traversal;
it does not determine code generation order. Calls refer to callee declarations
without walking their bodies. Tooling uses the same program for semantic queries.

Nodes such as `CallNode`, `ReturnNode` and `BlockNode` describe what the **Sun
program** does. They are stored data, distinct from the orange **compiler
operations** above. They inherit common metadata from
[SemanticNode](nodes/semantic_node.h); typed local IDs connect their named children,
declarations and types. `SemanticNodeId`, `TypeId`, `DeclarationId` and `SyntaxId` inherit
from `RecordId`, which holds an integer `ProgramId` and a table index. These
process-local program IDs come from a thread-safe counter and are never reused;
zero means unassigned.
Each node class and its supporting metadata has a separate header in [nodes/](nodes/),
with concrete implementations under `src/semantic_analysis/program/nodes/`.
Table lookups check both values, and different local ID kinds cannot be passed or
compared interchangeably.

Declaration records live in [declarations/](declarations/), with each class and
supporting metadata type in its own header. [DeclarationRecord](declarations/declaration_record.h)
holds common identity, provenance and definition metadata. Concrete classes fix
their declaration kind; a variable cannot be changed into a function by assigning
an enum value.

| Record base or concrete type | Additional data |
| --- | --- |
| `TypedDeclarationRecord` | Type and its lifetime contract |
| `ScopedDeclarationRecord` | Declared lifetime parameters for callables and nominal declarations |
| `CallableDeclarationRecord` | Body, ordered parameters and closure captures |
| `VariantDeclarationRecord` | Enum tag and payload types |
| `ModuleDeclarationRecord`, `LifetimeParameterDeclarationRecord` | Common metadata only |

For example, `FunctionDeclarationRecord` inherits callable data, while
`FieldDeclarationRecord` inherits only typed data. Template and specialization
metadata remain shared because they cross declaration categories.
`declarations().get<FunctionDeclarationRecord>(id)` checks the requested concrete
type and returns a read-only reference. The builder's `getDeclaration(id)` returns
an owned clone, preserving the concrete type and excluding aliases to stored data.
Reservation identity metadata remains available before a concrete record exists,
so assigning persistent IDs still does not depend on resolving a body.

`SyntaxId`, `SemanticNodeId`, `TypeId` and `DeclarationId` are **local IDs**: they address
records in one semantic program and stay stable for that program's lifetime.
`PersistentTypeId` and `PersistentDeclarationId` are **persistent IDs**: they
identify types and declarations across compilations of the same artifact.

The producer representation API includes:

- Numeric precision, unsized arrays, lambda environment requirements and nominal
  interface membership in [type records](type.h). Display names are diagnostic
  metadata. Lifetime names and resolved uses live on [declarations](declaration.h)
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
- `persistentId()` overloads for declarations and types. These read stored persistent IDs;
  they never traverse or encode records. Original persistent IDs can be passed to
  `reserveDeclaration()` or assigned with `bindPersistentId()`. Primitive persistent IDs
  are assigned when types complete; instance persistent IDs are assigned at reservation
  when their inputs are known. Dependency notifications assign waiting persistent
  IDs as soon as an input becomes available, without waiting for function bodies or
  publication. Local IDs never appear in the persistent encoding. The existing
  declaration table also reuses generated declarations by origin, owner and role,
  including declarations already restored from a bundle.

Publication validates retained Moon template syntax at this storage boundary,
including required expression operands and nested node kinds. Templates remain
owned bytes; executable semantic records never retain the decoded AST. Serialized
identity fields use `persistent_id` and `declaration_persistent_id`. These checks
do not replace semantic analysis of a template's concrete specializations.

See the [stage-decoupling plan](../../../stage-decoupling-plan.md) for the
remaining migration work.

Persistent IDs identify entities across compilations of the same artifact. They
are not promised to remain unchanged after source edits: original declaration
IDs include the artifact hash and source ordinal. `DeclarationId` and `TypeId`
remain local handles for fast lookup and program-ownership checks. A local-only
record can lack a persistent ID when its original artifact identity is unknown;
requesting that ID reports an error instead of assigning one during the read.
