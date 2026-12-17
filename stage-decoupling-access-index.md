# Stage boundary access index

Updated December 17, 2026. The original source-site lists are superseded by this
ownership index; the [original inventory](stage-decoupling-inventory.md) documents
the starting architecture.

| Data | Current owner and access |
| --- | --- |
| Written declarations and imported persistent IDs | `ast::SourceDeclaration`, reached through `sourceDeclaration()`; contains no local analysis IDs |
| Declaration identity across stages | One `DeclarationId` allocated at registration and preserved in published records; table positions remain private |
| Declaration records and persistent identities | One session-owned `DeclarationRegistry`; publication copies keys onto immutable semantic declaration records |
| Source declaration and binder bindings | `DeclarationRegistry::getDeclarationIdentity()` and `getDeclarationId()`, keyed by source identity |
| Semantic construction | The shared `SemanticAnalysisState::construction` group owns the builder and temporary traversal data; the analyzer borrows it |
| Inferred expression types and selected targets | `ExpressionFacts`, owned by `SemanticAnalysisState` |
| Computed names and global initialization decisions | `ExpressionFacts`; imported original names remain source metadata |
| Function signatures and captures | `PrototypeFacts`; capture record types live in semantic analysis |
| Generic function and class instances | `InstantiatedSyntax`, owned by `SemanticAnalysisState` |
| Published types, declarations, operations and constants | `program::SemanticProgram`; immutable records validated at publication |
| Interrupted editor results | `program::SemanticSnapshot`; only completed records are queryable |
| Ownership transfers and explicit cleanup | Immutable `SemanticProgram`, completed by its builder before publication |
| Borrow validation | `BorrowChecker::check(const SemanticProgram&)`; no program mutation or codegen output |
| LLVM layouts and lowering caches | Existing generators and `LLVMTypeResolver`, keyed by published program/type IDs |
| Hover, navigation, references and rename | `lsp::SemanticQueries` plus original syntax for source structure |
| Moon export | Source/template serialization joined to published semantic metadata through persistent identities |

The syntax analysis hierarchy and reset APIs are removed. AST nodes have no
resolved-type, selected-target, specialization-map, or local declaration-ID
accessors. Source annotations retain written array sizes; semantic resolution
does not cache values on them. Unused syntax codegen flags and the unused analysis
protobuf schema are removed.

The backend has no AST compilation entry points or frontend `TypePtr` lowering
API. Editor consumers do not read frontend annotation stores. Complete and
interrupted editor output survives destruction of the compiler session.

Useful audit searches, excluding generated protobuf sources:

```sh
rg -n 'analysis_|getResolved|setResolved|getTargetDeclarationId|setTargetDeclarationId|getDeclarationId|setDeclarationId|declarationIdentity|resetAnalysisSession|clearComputedAnalysis' include/ast -g '*.h'
rg -n 'SemanticAnalysisState|TypeRegistry|sun::ast::|ast::ExprAST|sun::types::TypePtr' include/codegen src/codegen
rg -n 'getResolved|getTargetDeclarationId|getDeclarationId|getSpecializations|resolvedType|TypePtr' include/lsp src/lsp
```

Any remaining frontend nominal-type ID methods belong to semantic types, not
syntax. `DeclarationIdentity` protobuf messages describe persistent import/export
metadata; they are not the removed session-local AST annotations.

Concrete Moon field types, interface signatures, and enum payloads are exported
from published semantic records. This preserves resolved array dimensions even
when their source constants are private to the library.
