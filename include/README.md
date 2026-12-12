# Compiler data and operation flow

Target architecture for compiler stage decoupling. Blue boxes represent data;
orange boxes represent operations.

```mermaid
flowchart TD
    Source["Source files"] --> Parse["Parse and prepare"]
    Parse --> Syntax["AST"]
    Libraries["Moon libraries"] --> Decode["Decode imports"]
    Decode --> Imports["Imported declarations"]

    Syntax --> Analyze["Semantic analysis"]
    Imports --> Analyze
    Analyze --> Builder["Semantic program (mutable)"]
    Builder --> Publish["Validate and publish"]
    Publish --> Program

    subgraph Program["Semantic program (read-only)"]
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
            Sources ~~~ Initialization
        end
        ProgramCore ~~~ ProgramMetadata
    end

    Program --> Borrow["Borrow checking"]
    Borrow --> Results["Borrow results"]
    Program --> Checked
    Results --> Checked

    subgraph Checked["Checked program"]
        direction TB
        CheckedSemantic["Semantic program (read-only)"]
        CheckedBorrow["Successful borrow results"]
        CheckedSemantic ~~~ CheckedBorrow
    end

    Checked --> Codegen["Generate LLVM"]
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

    class Source,Syntax,Libraries,Imports,Builder,Tree,Declarations,Types,Sources,Initialization,Results,CheckedSemantic,CheckedBorrow,Backend,Native,Output,Metadata data;
    class Parse,Decode,Analyze,Publish,Borrow,Codegen,Finish,Link,Export,Tooling operation;
    style Program fill:#eff6ff,stroke:#2563eb,color:#172554;
    style ProgramCore fill:transparent,stroke:none;
    style ProgramMetadata fill:transparent,stroke:none;
    style Checked fill:#eff6ff,stroke:#2563eb,color:#172554;
```

The semantic program owns resolved operations, declarations, types, source
mappings and initialization order. Generic declarations retain template syntax
and context; concrete instances use the same declarations, types and SemanticTree.
Publication makes the program read-only;
borrow checking produces separate results, and code generation owns LLVM state.
The checked program pairs that same semantic program with successful borrow
results; it does not duplicate the semantic data.

This diagram describes the target pipeline. LLVM layouts and caches are already
backend-owned. [`SemanticProgram`](semantic_analysis/program/semantic_program.h) now owns an explicit
[`SemanticTree`](semantic_analysis/program/semantic_tree.h), declaration and type tables, and source
mappings. The separate [builder](semantic_analysis/program/semantic_program_builder.h) validates and
publishes these records through read-only interfaces. See the
[semantic storage overview](semantic_analysis/program/README.md) for the component boundaries. Production
analysis still carries semantic annotations and borrow decisions on syntax; the next phase migrates executable programs through these records and their
consumers. The producer representation and recursive reservation contracts are
implemented in storage. See the [stage-decoupling plan](../stage-decoupling-plan.md)
and the [driver overview](driver/README.md).
