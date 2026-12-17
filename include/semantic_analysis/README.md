# Semantic analysis — target architecture

The driver passes one `BlockExprAST` to semantic analysis. It contains the
source program and one `MoonScopeAST` per imported bundle. Each imported scope
holds declaration records, dependency requirements and a block of typed stubs.

The diagrams show this current input and the target output. Today, analysis
annotates the AST and fills `AnalysisResults`. The target is to publish a
read-only [`SemanticProgram`](program/README.md) through `SemanticProgramBuilder`.

## Whole-program order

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
        ImportsReady --> Declare["prepareDeclarations()"]
        Declare --> Resolve["resolveTypesAndSignatures()"]
        Resolve --> Bodies["analyzeBodies()"]
        Bodies --> GlobalsReady["evaluateGlobalInitializers()"]
        ImportsReady & Resolve & Bodies -.-> Generated["prepareGenerated()"]
        GlobalsReady --> Builder["SemanticProgramBuilder"]
        Builder --> Publish["SemanticProgramBuilder::publish()"]
    end

    Syntax --> Analyze
    subgraph Program["SemanticProgram"]
        direction TB
        Tree["SemanticTree"]
        Declarations["DeclarationTable"]
        Types["TypeTable"]
        Sources["SourceSpan"]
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
    class Analyze,ImportsReady,Declare,Resolve,Bodies,GlobalsReady,Generated,Builder,Publish operation
    class Tree,Declarations,Types,Sources,Globals output
    style Program fill:#f0fdf4,stroke:#16a34a,stroke-width:2px,color:#14532d
    class Diagnostics failure
```

## Semantic analysis at a glance

```mermaid
flowchart LR
    Syntax["BlockExprAST"] --> Analyze["SemanticAnalyzer<br/>analyzeProgram()"]
    Analyze --> Program["SemanticProgram"]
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
