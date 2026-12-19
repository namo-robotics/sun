// loop_generator.cpp — How the loop code reaches the scope stack
//
// One forwarder that cannot be inline in the header, because it needs the
// full definition of CodegenVisitor and the header is included by it.

#include "codegen/loops/loop_generator.h"

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>

#include "codegen/codegen_visitor.h"

/** Generates loop control flow and iteration operations. */
namespace sun::codegen::loops {

sun::codegen::scopes::ScopeManager& LoopGenerator::scopes() {
  return gen_.scopeManager();
}

sun::codegen::functions::FunctionRegistry& LoopGenerator::functions() {
  return gen_.functionRegistry();
}

llvm::AllocaInst* LoopGenerator::createEntryBlockAlloca(llvm::Function* func,
                                                        llvm::StringRef varName,
                                                        llvm::Type* type) {
  return gen_.createEntryBlockAlloca(func, varName, type);
}

llvm::Value* LoopGenerator::materializeMethodClosure(llvm::Value* fnPtr,
                                                     llvm::Value* receiverPtr,
                                                     llvm::StringRef name) {
  return gen_.materializeMethodClosure(fnPtr, receiverPtr, name);
}

}  // namespace sun::codegen::loops
