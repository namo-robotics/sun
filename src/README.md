# Compiler source

Internal C++ headers and implementations live together under `src/`, grouped by
component. Keep schemas and component documentation beside the code they describe.
Includes are relative to `src/`, for example `"parsing/parser.h"`.

## Compiler data and operation flow

Compiler stage boundaries. Blue boxes represent data;
orange boxes represent operations.

```mermaid
flowchart TD
    Source["Source files"] --> Parse["Parse and prepare"]
    Parse --> Syntax["AST"]
    Libraries["Moon libraries"] --> Decode["Decode imports"]
    Decode --> Imports["Imported declarations"]

    Syntax --> Analyze["Semantic analysis"]
    Imports --> Analyze
    Analyze --> Builder["Semantic unit (mutable)"]
    Builder --> Publish["Validate and publish"]
    Publish --> Program

    subgraph Program["Semantic unit (read-only)"]
        direction TB
        subgraph ProgramCore[" "]
            direction LR
            Tree["SemanticTree"]
            Declarations["Declarations"]
            Types["Types"]
            Tree ~~~ Declarations ~~~ Types
        end
        subgraph ProgramMetadata[" "]
            direction LR
            Sources["Source mappings"]
            Initialization["Global initialization"]
            Ownership["Ownership effects"]
            Sources ~~~ Initialization ~~~ Ownership
        end
        ProgramCore ~~~ ProgramMetadata
    end

    Program --> Borrow["Borrow checking"]
    Program --> Codegen["Generate LLVM"]
    Borrow -.->|Driver requires success| Codegen
    Codegen --> Backend["LLVM module and caches"]
    Backend --> Finish["Optimize, partition and compile"]
    Finish --> Native["Native objects"]
    Native --> Link["Link or JIT"]
    Link --> Output["Executable or running program"]

    Program --> Export["Export metadata"]
    Syntax --> Export
    Export --> Metadata["Moon metadata"]
    Program --> Tooling["Editor queries and diagnostics"]
    Syntax --> Tooling

    classDef data fill:#dbeafe,stroke:#2563eb,color:#172554;
    classDef operation fill:#ffedd5,stroke:#ea580c,color:#431407;

    class Source,Syntax,Libraries,Imports,Builder,Tree,Declarations,Types,Sources,Initialization,Ownership,Backend,Native,Output,Metadata data;
    class Parse,Decode,Analyze,Publish,Borrow,Codegen,Finish,Link,Export,Tooling operation;
    style Program fill:#eff6ff,stroke:#2563eb,color:#172554;
    style ProgramCore fill:transparent,stroke:none;
    style ProgramMetadata fill:transparent,stroke:none;
```

The semantic unit owns resolved operations, declarations, types, source
mappings, initialization order, and ownership effects. Generic declarations
retain template syntax; concrete instances use the same semantic representation.
Publication makes the program read-only. `BorrowChecker` validates moves, loans,
and lifetimes without modifying the program. The driver requires checking to
succeed before passing the same program to codegen, which owns LLVM state.

[`SemanticUnit`](semantic_analysis/program/semantic_unit.h) owns its
[`SemanticTree`](semantic_analysis/program/semantic_tree.h), declaration and type
tables, and source mappings. The [builder](semantic_analysis/program/builder/semantic_unit_builder.h)
completes ownership effects and publishes validated records through read-only
interfaces. Syntax retains source spelling and persistent import metadata;
frontend expression facts belong to each analysis context.

See the [semantic storage overview](semantic_analysis/program/README.md),
[stage-decoupling plan](../stage-decoupling-plan.md), and
[driver overview](driver/README.md) for the component boundaries.

`SemanticAnalyzer` owns the builder directly throughout traversal. A declaration
keeps one `DeclarationId` from frontend registration through published semantic
records; each stage owns its own records and private lookup positions. There is
no frontend-to-program declaration-ID translation.
