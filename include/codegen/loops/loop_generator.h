#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {
class FunctionRegistry;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// loop_generator.h — for, for-in and while, and the jumps out of them
//
// Every loop pushes a context recording where `continue` and `break` go and
// how deep the loop body's scope sits. A jump out of a loop is not just a
// branch: it leaves scopes that still own values, so it drops them down to
// the loop body's depth before branching.
//
// `for … in` is not a builtin. It calls iter() if the iterable has one, then
// next(ref Container) until it answers None, against the IIterator/IIterable
// interfaces in stdlib/std/iterator.sun.

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Value.h>

#include <type_traits>
#include <vector>

#include "codegen/codegen_state.h"

/** Generates loop control flow and iteration operations. */
namespace sun::codegen::loops {

/**
 * Where break and continue go, and how much has to be dropped to get there.
 */
struct LoopContext {
  llvm::BasicBlock* continueBlock;  // Block to jump to for 'continue'
  llvm::BasicBlock* breakBlock;     // Block to jump to for 'break'
  size_t cleanupDepth;  // Scope index of the loop body; break/continue emit
                        // cleanup for scopes at or above this depth
};

/**
 * Emits the three loop forms and the two ways out of them.
 */
class LoopGenerator {
 public:
  /** Binds loop generation to the shared expression visitor and state. */
  LoopGenerator(sun::codegen::CodegenState& state,
                sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        typeResolver(state.typeResolver) {}

  /** Binds loop generation to the shared expression visitor and state. */
  LoopGenerator(const LoopGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  LoopGenerator& operator=(const LoopGenerator&) = delete;

  /** Emit a resolved scalar loop through the existing loop context stack.
   * @param loop Checked condition, body and optional increment operations.
   * @return Null because a semantic loop is a statement.
   */
  llvm::Value* codegen(const semantic_analysis::program::LoopNode& loop);
  /** Emit a checked exit whose target is the current semantic loop.
   * @param exit Resolved break or continue operation.
   * @return The emitted branch instruction.
   */
  llvm::Value* codegen(const semantic_analysis::program::LoopExitNode& exit);

 private:
  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;
  sun::codegen::CodegenContext& ctx;

  // Stack of loop contexts for break/continue handling
  std::vector<LoopContext> loopStack;

  // Aliases into the shared state, so the emission code reads the same way
  // the rest of codegen does
  sun::codegen::LLVMTypeResolver& typeResolver;

  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();
  /** Provides the registry of generated functions and their metadata. */
  sun::codegen::functions::FunctionRegistry& functions();
  /** Allocates local storage in the function entry block. */
  llvm::AllocaInst* createEntryBlockAlloca(llvm::Function* func,
                                           llvm::StringRef varName,
                                           llvm::Type* type);

  /** Builds a callable value that retains the method receiver. */
  llvm::Value* materializeMethodClosure(llvm::Value* fnPtr,
                                        llvm::Value* receiverPtr,
                                        llvm::StringRef name);
};

}  // namespace sun::codegen::loops
