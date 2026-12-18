// Function declarations map directly to their LLVM functions.

#include "codegen/functions/function_registry.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {

void FunctionRegistry::registerFunction(
    semantic_analysis::program::DeclarationId declaration, Function* function) {
  const auto& record = state_.semanticProgram().declarations().get(declaration);
  if ((record.getKind() !=
           semantic_analysis::program::DeclarationKind::Function &&
       record.getKind() !=
           semantic_analysis::program::DeclarationKind::Lambda) ||
      !function) {
    logAndThrowError(
        "Function registration requires an emitted callable declaration");
  }
  auto& existing = semanticFunctions_[declaration];
  if (existing && existing != function) {
    logAndThrowError("Declaration already has a different LLVM function");
  }
  existing = function;
}

Function* FunctionRegistry::lookupFunctionById(
    semantic_analysis::program::DeclarationId declaration) {
  auto found = semanticFunctions_.find(declaration);
  if (found == semanticFunctions_.end() || !found->second) {
    logAndThrowError("Resolved function declaration has not been emitted");
  }
  return llvm::cast<Function>(static_cast<llvm::Value*>(found->second));
}

}  // namespace sun::codegen::functions
