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

During semantic analysis, the [builder](semantic_program_builder.h) assigns IDs
and fills in declarations, types and body nodes. Assigning an ID before filling
its record allows recursive declarations to refer to each other. Publication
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
[SemanticNode](semantic_node.h); typed IDs connect their named children,
declarations and types. `NodeId`, `TypeId`, `DeclarationId` and `SyntaxId` inherit
from `RecordId`, which holds an integer `ProgramId` and a table index. Program IDs
come from a thread-safe counter and are never reused; zero means unassigned.
Table lookups check both values, and different ID kinds cannot be passed or
compared interchangeably.

See the [stage-decoupling plan](../../../stage-decoupling-plan.md) for the
remaining migration work.
