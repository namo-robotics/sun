// function_generator.cpp — How function codegen reaches the rest of codegen
//
// Forwarders that cannot be inline in the header, because they need the full
// definition of CodegenVisitor and the header is included by it.

#include "codegen/functions/function_generator.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>

#include "codegen/abi/extern_c.h"
#include "codegen/codegen_visitor.h"

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {

sun::codegen::scopes::ScopeManager& FunctionGenerator::scopes() {
  return gen_.scopeManager();
}

FunctionRegistry& FunctionGenerator::functions() {
  return gen_.functionRegistry();
}

sun::codegen::classes::ClassGenerator& FunctionGenerator::classes() {
  return gen_.classGenerator();
}

llvm::AllocaInst* FunctionGenerator::createEntryBlockAlloca(
    llvm::Function* func, llvm::StringRef name, llvm::Type* type) {
  return gen_.createEntryBlockAlloca(func, name, type);
}

sun::codegen::abi::ExternCEmitter& FunctionGenerator::externC() {
  return gen_.externCEmitter();
}

}  // namespace sun::codegen::functions
