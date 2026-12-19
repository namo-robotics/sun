// variable_generator.cpp — How variable codegen reaches the rest of codegen
//
// Forwarders that cannot be inline in the header, because they need the full
// definition of CodegenVisitor and the header is included by it.

#include "codegen/variables/variable_generator.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>

#include "codegen/codegen_visitor.h"

/** Generates storage and access operations for Sun variables. */
namespace sun::codegen::variables {

sun::codegen::scopes::ScopeManager& VariableGenerator::scopes() {
  return gen_.scopeManager();
}

sun::codegen::functions::FunctionRegistry& VariableGenerator::functions() {
  return gen_.functionRegistry();
}

sun::codegen::classes::ClassGenerator& VariableGenerator::classes() {
  return gen_.classGenerator();
}

llvm::AllocaInst* VariableGenerator::createEntryBlockAlloca(
    llvm::Function* func, llvm::StringRef name, llvm::Type* type) {
  return gen_.createEntryBlockAlloca(func, name, type);
}

}  // namespace sun::codegen::variables
