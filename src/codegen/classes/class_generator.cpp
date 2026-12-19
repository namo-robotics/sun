// class_generator.cpp — How class codegen reaches the rest of codegen
//
// Forwarders that cannot be inline in the header, because they need the full
// definition of CodegenVisitor and the header is included by it.

#include "codegen/classes/class_generator.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>

#include <string>

#include "codegen/codegen_visitor.h"

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {

sun::codegen::scopes::ScopeManager& ClassGenerator::scopes() {
  return gen_.scopeManager();
}

sun::codegen::functions::FunctionRegistry& ClassGenerator::functions() {
  return gen_.functionRegistry();
}

sun::codegen::intrinsics::IntrinsicsGenerator& ClassGenerator::intrinsics() {
  return gen_.intrinsicsGenerator();
}

llvm::AllocaInst* ClassGenerator::createEntryBlockAlloca(llvm::Function* func,
                                                         llvm::StringRef name,
                                                         llvm::Type* type) {
  return gen_.createEntryBlockAlloca(func, name, type);
}

llvm::Value* ClassGenerator::materializeMethodClosure(llvm::Value* fnPtr,
                                                      llvm::Value* receiverPtr,
                                                      llvm::StringRef name) {
  return gen_.materializeMethodClosure(fnPtr, receiverPtr, name);
}

llvm::Value* ClassGenerator::materializeMethodClosureValue(
    llvm::Value* fnPtr, llvm::Value* receiverPtr) {
  return gen_.materializeMethodClosureValue(fnPtr, receiverPtr);
}

bool ClassGenerator::isPrecompiledFunction(const std::string& name) {
  return gen_.isPrecompiledFunction(name);
}

}  // namespace sun::codegen::classes
