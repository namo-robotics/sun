#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {
class FunctionRegistry;
}

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {
class IntrinsicsGenerator;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// class_generator.h — Classes, interfaces, and generic instantiation
//
// Class and interface definitions become IR through:
//
//   classes     the struct layout, each method's signature and body, and the
//               method closure ABI that gives every method its receiver
//   interfaces  the vtables behind dynamic dispatch, and the fat pointer
//               { data, vtable } a class becomes when it is used as one; an
//               owning conversion moves the class into stable heap storage
//   generics    each specialization semantic analysis asked for, emitted
//               against the template's own definition scope
//
// It also owns reading and writing members — `obj.field`, `obj.method`, and
// a module's members, which are compile-time only and resolve to the globals
// their own declarations emitted.

#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Value.h>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

#include "codegen/codegen_state.h"

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {

/**
 * Emits class, interface and enum definitions, member access, method bodies,
 * interface dispatch, and the specializations generics ask for.
 */
class ClassGenerator {
 public:
  /** Build a borrowed interface view from checked concrete storage and selected
   * implementations. */
  llvm::Value* createSemanticInterfaceView(
      llvm::Value* address, semantic_analysis::program::TypeId source,
      semantic_analysis::program::TypeId target);
  /** Build a concrete dispatch table, including its declared parent table link.
   */
  llvm::GlobalVariable* getOrCreateInterfaceVtable(
      semantic_analysis::program::TypeId source,
      semantic_analysis::program::TypeId target);

  /** Binds class generation to shared compiler state and the expression
   * visitor. */
  ClassGenerator(sun::codegen::CodegenState& state,
                 sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        module(state.module),
        typeResolver(state.typeResolver),
        debugInfo(state.debugInfo),
        currentFunctionCanError(state.frame.canError),
        currentFunctionReturnsRef(state.frame.returnsRef) {}

  /** Binds class generation to shared compiler state and the expression
   * visitor. */
  ClassGenerator(const ClassGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  ClassGenerator& operator=(const ClassGenerator&) = delete;

  /** Construct published class fields in their selected evaluation order. */
  llvm::Value* codegen(const semantic_analysis::program::ConstructNode& node);

 private:
  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;

  // Aliases into the shared state, so the emission code reads the same way
  // the rest of codegen does
  sun::codegen::CodegenContext& ctx;
  llvm::Module* module;
  sun::codegen::LLVMTypeResolver& typeResolver;
  sun::codegen::DebugInfoBuilder& debugInfo;

  // The frame currently being emitted; class codegen is what sets the
  // receiver and the return contract for a method body
  bool& currentFunctionCanError;
  bool& currentFunctionReturnsRef;

  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();
  /** Provides the registry of generated functions and their metadata. */
  sun::codegen::functions::FunctionRegistry& functions();
  /** Provides the generator for built-in operations. */
  sun::codegen::intrinsics::IntrinsicsGenerator& intrinsics();
  /** Allocates local storage in the function entry block. */
  llvm::AllocaInst* createEntryBlockAlloca(llvm::Function* func,
                                           llvm::StringRef varName,
                                           llvm::Type* type);

  /** Builds a callable value that retains the method receiver. */
  llvm::Value* materializeMethodClosure(llvm::Value* fnPtr,
                                        llvm::Value* receiverPtr,
                                        llvm::StringRef name);
  /** Pairs a method pointer with its receiver to form a callable value. */
  llvm::Value* materializeMethodClosureValue(llvm::Value* fnPtr,
                                             llvm::Value* receiverPtr);

  /** Reports whether a function is supplied by an already compiled library. */
  bool isPrecompiledFunction(const std::string& name);
};

}  // namespace sun::codegen::classes
