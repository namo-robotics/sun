#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {
class ClassGenerator;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// function_generator.h — Functions, lambdas, closures and returns
//
// Named functions are thin pointers. Lambdas and bound methods use a fat
// { fn, env } value. A capture list entry that says `ref` borrows; otherwise it
// is owned by the closure, so a compound moves into the environment and the
// scope that built it drops it.
//
// Returns live here too, because what a return must do is decided by the
// function being emitted: hand back a referent's address for `ref T`, or
// unwind rather than return for an error.

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Value.h>

#include <map>
#include <string>
#include <type_traits>
#include <vector>

#include "codegen/abi/extern_c.h"
#include "codegen/codegen_state.h"

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {

class FunctionRegistry;

/**
 * Emits function and lambda definitions, the closures they need, and returns.
 */
class FunctionGenerator {
 public:
  /** Binds function generation to the shared expression visitor and state. */
  FunctionGenerator(sun::codegen::CodegenState& state,
                    sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        module(state.module),
        typeResolver(state.typeResolver),
        debugInfo(state.debugInfo),
        currentFunctionCanError(state.frame.canError),
        currentFunctionReturnsRef(state.frame.returnsRef) {}

  /** Binds function generation to the shared expression visitor and state. */
  FunctionGenerator(const FunctionGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  FunctionGenerator& operator=(const FunctionGenerator&) = delete;

  // ---------------------------------------------------------------
  // Definitions
  // ---------------------------------------------------------------

  /** Declare a resolved function using its published signature and symbol.
   * For example, reserve a recursive callee before its body is emitted.
   * @param id Function declaration in the active checked program.
   */
  void forwardDeclareFunction(semantic_analysis::program::DeclarationId id);
  /** Emit a resolved function body using the shared frame and variable
   * generator. For example, initialize parameter slots before walking the body.
   * @param id Previously declared function in the active checked program.
   */
  void codegenFunc(semantic_analysis::program::DeclarationId id);
  /** Adapt a resolved method's receiver parameter to the closure calling
   * convention.
   * @param method Selected method in the checked program.
   * @param type Published lambda signature without the receiver parameter.
   * @return Cached forwarding function; it retains no additional storage.
   */
  llvm::Function* semanticMethodThunk(
      semantic_analysis::program::DeclarationId method,
      semantic_analysis::program::TypeId type);
  /** Emit a resolved return whose conversions were selected during analysis. */
  llvm::Value* codegen(const semantic_analysis::program::ReturnNode& node);

 private:
  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;

  // Aliases into the shared state, so the emission code reads the same way
  // the rest of codegen does
  sun::codegen::CodegenContext& ctx;
  llvm::Module* module;
  sun::codegen::LLVMTypeResolver& typeResolver;
  sun::codegen::DebugInfoBuilder& debugInfo;
  bool& currentFunctionCanError;
  bool& currentFunctionReturnsRef;

  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();
  /** Provides the emitter for calls using the C calling convention. */
  sun::codegen::abi::ExternCEmitter& externC();

  /** Provides the registry of generated functions and their metadata. */
  FunctionRegistry& functions();
  /** Provides the generator for class storage and method operations. */
  sun::codegen::classes::ClassGenerator& classes();
  /** Allocates local storage in the function entry block. */
  llvm::AllocaInst* createEntryBlockAlloca(llvm::Function* func,
                                           llvm::StringRef varName,
                                           llvm::Type* type);
};

}  // namespace sun::codegen::functions
