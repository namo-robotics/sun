#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// Preserves owned values across scoped unsafe blocks and calls that may unwind.

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Value.h>

#include <type_traits>

#include "codegen/codegen_state.h"

/** Generates native exception handling and ownership cleanup. */
namespace sun::codegen::exceptions {

/** Emits throws, handlers, unsafe blocks, and calls with ownership cleanup. */
class ExceptionGenerator {
 public:
  /** Binds exception propagation generation to the shared expression visitor
   * and state. */
  ExceptionGenerator(sun::codegen::CodegenState& state,
                     sun::codegen::CodegenVisitor& gen)
      : state_(state), gen_(gen), ctx(state.ctx), module(state.module) {}

  /** Binds exception propagation generation to the shared expression visitor
   * and state. */
  ExceptionGenerator(const ExceptionGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  ExceptionGenerator& operator=(const ExceptionGenerator&) = delete;

  /**
   * Applies the callee ABI and drops live owners if the call unwinds.
   */
  llvm::Value* emitPossiblyThrowingCall(llvm::FunctionType* fnTy,
                                        llvm::Value* callee,
                                        llvm::ArrayRef<llvm::Value*> args,
                                        bool canThrow, const llvm::Twine& name);
  /** Emits a declared callee using the same ABI and ownership cleanup rules. */
  llvm::Value* emitPossiblyThrowingCall(llvm::FunctionCallee callee,
                                        llvm::ArrayRef<llvm::Value*> args,
                                        bool canThrow, const llvm::Twine& name);

  /** Emit a resolved throw using program-owned payload and binding identities.
   */
  llvm::Value* codegen(
      const sun::semantic_analysis::program::ThrowNode& statement);
  /** Emit resolved protected blocks and stack-owned exception handlers. */
  llvm::Value* codegen(
      const sun::semantic_analysis::program::TryNode& statement);
  /** Wrap a throwing entrypoint with reporting and process exit after unwind.
   * @param target Source main function, renamed before the public wrapper is
   * emitted.
   * @param location Source location used for the generated reporting boundary.
   * @return Public main wrapper preserving the source calling convention.
   */
  llvm::Function* wrapMain(llvm::Function* target,
                           const sun::support::Position& location);
  /** Reserves destructor-owned propagation storage and restores it at every
   * return. */
  void protectDestructor(llvm::Function* function);
  /** Removes destructor storage only when a fixed-point call analysis proves it
   * unnecessary. */
  void omitInfallibleDestructorStorage();

  /** Emit reporting or trace extraction using a resolved catch binding. */
  llvm::Value* emitTraceOperation(
      const sun::semantic_analysis::program::IntrinsicNode& operation);
  /** Reports the retained value of this function's current catch, including
   * anonymous catches. */
  llvm::Value* reportCurrentException(const sun::support::Position& location,
                                      bool unhandled);

 private:
  /** Describes a handler in the currently generated function. */
  struct NativeHandler {
    llvm::Function* function;
    llvm::Constant* type;
    llvm::BasicBlock* block;
    llvm::PHINode* exception;
    std::size_t depth;
  };

  /** Retains the full concrete value while a catch exposes its family view. */
  struct NativeCatch {
    llvm::Function* function;
    llvm::Value* record;
    sun::semantic_analysis::program::DeclarationId semanticBinding;
  };

  std::vector<NativeHandler> nativeHandlers_;
  std::vector<NativeCatch> nativeCatches_;

  /** Emit bounded exception metadata from a published nominal type. */
  llvm::Constant* exceptionDescriptor(
      sun::semantic_analysis::program::TypeId type);
  /** Allocates bounded storage in the entry block instead of growing loops. */
  llvm::AllocaInst* exceptionStorage(llvm::Type* type, const llvm::Twine& name);
  /** Emits an invoke and the cleanup edges needed for Sun-native exceptions. */
  llvm::Value* emitNativeCall(llvm::FunctionType* type, llvm::Value* callee,
                              llvm::ArrayRef<llvm::Value*> args,
                              const llvm::Twine& name);
  /** Runs exceptional cleanup with a separate stable record for nested throws.
   */
  void emitNativeCleanup(std::size_t depth);
  /** Terminates at a non-throwing boundary without invoking further cleanup. */
  void emitExceptionTermination(llvm::Value* exception);
  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;
  sun::codegen::CodegenContext& ctx;

  // Aliases into the shared state, so the emission code reads the same way
  // the rest of codegen does
  llvm::Module* module;

  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();
  /** Returns the personality function stored by this object. */
  llvm::Constant* getPersonalityFunction();

  /**
   * Ensure `fn` has a personality function set (needed for any function that
   * contains an invoke/landingpad). Idempotent.
   */
  void ensurePersonality(llvm::Function* fn);
};

}  // namespace sun::codegen::exceptions
