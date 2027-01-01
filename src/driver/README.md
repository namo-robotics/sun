# Driver

The `sun::driver` layer coordinates compilation. This overview follows a native
executable build whose source imports an existing `.moon` library, such as
`http.moon`. The [Driver](driver.h) owns the syntax tree, semantic analysis,
code generator, and LLVM context. The command-line compiler uses its resulting
LLVM module and native archive paths to produce the executable.

## Semantic production

The parser returns a `SourceFileAST` with the original declarations and module
fragments. `Driver::parseSourceFiles()` assembles these file nodes without merging
module bodies. Reopened modules share a registry identity during analysis.
File-list startup retains module-first initialization order through a separate
initializer traversal; retaining file syntax does not change execution order.

Compiler and editor requests use the same `SemanticAnalyzer` and its normal
handlers to produce owned semantic records. The serial `analyzeProgram()` adapter calls
`ProgramInterfacePreparer::prepare()` and receives an outcome containing the
shared const interface. It then invokes `ModuleAnalyzer::analyze()` for each
source module and `AnalysisSession::finalizeProgramAnalysis()` to join late work.
Each stage returns `AnalysisOutcome`, containing successful output or a compiler
diagnostic with incomplete checked decisions. The driver passes that outcome to
`SemanticUnitBuilder::constructProgram`, which produces either a unit or a
best-effort editor snapshot and the original diagnostic. Snapshot recovery belongs
to construction, not driver control flow. These whole-program adapters preserve
legacy consumers; the module pipeline must apply the boundaries per source and
generated unit without a whole-program barrier. Command-line compilation uses `takeResult()` to propagate failures, while editor callers read
the outcome directly. Library export metadata is extracted after construction.
Module tasks run sequentially and group reopened fragments under one local ID;
nested modules are separate tasks. Completion checks task coverage and drains
remaining preparation work before publication. Source tasks finish their own
claimed specializations, including requests from other modules, before returning.
The serial analyzer retains prerequisite bodies and queued work across those calls. Executable and Moon compilation pass
the published program through `BorrowChecker::check(const SemanticUnit&)`
before `CodegenVisitor::codegen(const SemanticUnit&)`. The driver retains
ownership throughout. Borrow checking validates the program without modifying it
or producing codegen input. Ownership transfers and explicit destructor cleanup
are resolved during semantic construction and belong to the immutable program.
LLVM optimization,
linking, object emission, and JIT execution use the existing driver pipeline.

The AST backend, AST borrow checker, and compilation router have been removed.
Frontend handlers retain temporary facts in their owning analysis session.
Editor queries read semantic records and original syntax. Editor results retain a
complete semantic unit on success and completed semantic records after an analysis
error; incomplete output cannot enter code generation.

## Architecture

The outer boxes identify classes or components responsible for the operations
inside them. The compilation pipeline groups operations; it is not an owning
class. The build graph and library cache are separate from the driver.
Solid arrows show the compilation flow; dotted arrows show calls and data access.

```mermaid
%%{init: {"themeVariables": {"fontSize": "22px"}, "markdownAutoWrap": false, "flowchart": {"useMaxWidth": false, "wrappingWidth": 1000, "nodeSpacing": 55, "rankSpacing": 65}}}%%
flowchart TD
    Source["main.sun"] --> Parsing
    Moon["http.moon"] --> Imports
    Command["sun -c main.sun --moon http.moon -o app"]
    Command -. "creates and owns" .-> Driver
    Command -. "configured builds only" .-> BuildGraph["Build graph"]
    BuildGraph -. "builds dependency" .-> Moon

    subgraph Driver["Driver"]
        Imports["Import resolution and validation"]
        subgraph Pipeline["Compilation pipeline"]
            Parsing["Parser"]
            SA["SemanticAnalyzer"]
            Borrow["BorrowChecker"]
            Codegen["CodegenVisitor"]
            Parsing --> SA --> Borrow --> Codegen
        end
        BitcodeLink["ModuleLinker"]
        Context["CodegenContext"]
        Module["LLVM module"]
        Context -. "owns" .-> Module
        Parsing -. "requested imports" .-> Imports
        Imports -. "declarations" .-> SA
        Codegen --> BitcodeLink --> Optimize["Optimization"]
        Codegen -. "writes" .-> Module
        BitcodeLink -. "updates" .-> Module
        Optimize -. "updates" .-> Module
    end

    subgraph Cache["LibraryCache — process singleton"]
        Readers["MoonReader objects"]
    end
    Imports -. "transfers ownership" .-> Readers
    Readers -. "bitcode for declarations" .-> Codegen
    Readers -. "metadata and bitcode" .-> BitcodeLink

    subgraph Helpers["compiler.h helpers — free functions"]
        Object["Object emission"]
        Link["Invoke native toolchain"]
        Object --> Link
    end
    Command -. "calls after compilation" .-> Helpers
    Module -. "borrowed for emission" .-> Object
    Optimize --> Object
    Readers -. "extract native archives" .-> Link
    Native["Native libraries and runtime"] --> Link
    Link --> NativeLink["System toolchain: native linking"]
    NativeLink --> Executable["app executable"]

    classDef file fill:#dbeafe,stroke:#2563eb,color:#172554,stroke-width:2px;
    classDef classType fill:#ede9fe,stroke:#7c3aed,color:#2e1065,stroke-width:2px;
    classDef component fill:#ccfbf1,stroke:#0f766e,color:#134e4a,stroke-width:2px;
    classDef action fill:#fef3c7,stroke:#b45309,color:#451a03,stroke-width:2px;

    class Source,Moon,Executable file;
    class Context,Module,Readers,Parsing,SA,Borrow,Codegen,BitcodeLink classType;
    class Native,BuildGraph component;
    class Command,Imports,Optimize,Object,Link,NativeLink action;
    style Driver fill:#ede9fe,stroke:#7c3aed,color:#2e1065,stroke-width:2px
    style Cache fill:#ede9fe,stroke:#7c3aed,color:#2e1065,stroke-width:2px
    style Pipeline fill:#ccfbf1,stroke:#0f766e,color:#134e4a,stroke-width:2px
    style Helpers fill:#ccfbf1,stroke:#0f766e,color:#134e4a,stroke-width:2px
```

| Color | Entity type | Examples |
| --- | --- | --- |
| Blue | Files and artifacts | `main.sun`, `http.moon`, executable |
| Purple | Classes and objects | `Driver`, `LibraryCache`, readers, LLVM module |
| Teal | Components | Build graph, compilation pipeline, compiler helpers, native libraries |
| Amber | Actions | Import loading, optimization, object emission, native linking |

The [build graph](build_graph.h) coordinates products declared in project
configuration, builds their prerequisites, and makes the output files available
to import resolution. For example, it can build the configured HTTP library
before compiling the executable that imports its `.moon` file. The command shown
above imports an existing `http.moon` directly; the optional build-graph path
applies when compiling configured products and their dependencies.

## The library cache's role

The cache owns `MoonReader` objects for explicitly registered `.moon` files.
For each module key, it records which readers contain that module. For example,
a module from `http.moon` maps to the reader holding that file's bytes and
metadata. If another bundle embeds the same module, the key can map to both
readers; the cache selects one when the linker requests the module.

The cache is shared across driver instances, while each driver owns its
compilation state. Loading bitcode through a reader creates an LLVM module in
the requesting context.

Import resolution locates `http.moon` using configured import paths, installed
bundle locations, or source-relative paths. The cache itself never recursively
searches directories. An unrelated `other.moon` beside `http.moon` does not become
available unless it is explicitly registered.

A Moon bundle already contains its compiled dependencies. Importing `http.moon`
therefore supplies its embedded dependency declarations and code without finding
and loading the original dependency files. Native archives carried by the bundle
are extracted for the final native link.

If several registered readers supply the same module key, the cache prefers the
current target's architecture and operating system, retaining registration order
for ties. Compatibility checks guard metadata, bitcode, and archive use. Missing
keys remain missing until a bundle containing that module is registered; an attempted link of
an unavailable module reports an error instead of starting a directory scan.

## Semantic types and backend storage

Published semantic descriptions in `src/semantic_analysis/program/` contain
language types, signatures, nominal identities, packing, and alignment
requirements. They neither construct nor retain LLVM types. The backend accepts
program type IDs and does not read frontend type objects or syntax annotations.

Each `CodegenState` owns an `LLVMTypeResolver`, bound to one LLVM context and a
snapshot of its target data layout. It caches class storage, array storage, and
payload-enum storage and variant views without modifying the semantic types.
The semantic descriptions must stay alive and unchanged while the resolver is
in use. Debug metadata uses its own resolver in the same context. Builtin LLVM
layouts and their bitcode names live under `src/codegen/`,
in `llvm_value_layouts.h` and `llvm_struct_names.h`. `LLVMValueLayouts` is shared
by code generation and ABI validation; existing Moon names and layouts are
retained. Backend-independent compatibility contracts remain under `src/abi/`.

Use the active resolver for field access, aggregate copies, intrinsic storage,
and callable signatures. Do not put backend caches back on semantic types or
construct a new resolver for every field access. Separate contexts can lower the
same completed semantic descriptions independently; this does not make the
entire compiler pipeline immutable: syntax preparation and frontend session
stores remain mutable within their owning analysis run.
