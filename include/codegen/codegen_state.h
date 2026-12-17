#pragma once

// codegen_state.h — What one codegen run holds
//
// Two objects here are easy to confuse, so the split is deliberate:
//
//   CodegenContext (codegen.h)  the LLVM plumbing — context, IR builder,
//                               module, pass managers, JIT. The driver creates
//                               it and it outlives any one codegen run.
//   CodegenState   (this file)  what emitting a program needs on top of that —
//                               the type registry, the Sun-to-LLVM type
//                               resolver, DWARF emission, and where the
//                               emitter currently is.
//
// Every codegen component takes CodegenState by reference, the way every
// semantic component takes SemanticContext
// (semantic_analysis/semantic_context.h). The state answers only positional
// questions: what module is being built, what function is being written, what
// `this` means right now. It never walks the AST — that needs CodegenVisitor,
// which depends on this and not the other way round.

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>

#include <memory>

#include "codegen/codegen.h"
#include "codegen/debug_info_builder.h"
#include "codegen/llvm_type_resolver.h"
#include "semantic_analysis/program/semantic_program.h"

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

/**
 * The function body currently being emitted: its receiver, and what its
 * return statements are allowed to do. Nested emission (a method body inside
 * a class definition, a lambda inside a function) saves and restores this
 * through the guards on CodegenState rather than by hand.
 */
struct FunctionFrame {
  // True when the function declares throws and may propagate exceptions.
  bool canError = false;

  // True while emitting a function declared to return `ref T`; reference
  // returns must hand back the referent's address
  bool returnsRef = false;
};

/**
 * The state shared by every part of a codegen run. Held by value on
 * CodegenVisitor and handed to each component by reference.
 */
class CodegenState {
 public:
  // The LLVM plumbing this run emits into
  CodegenContext& ctx;

  // The module being built; always ctx.mainModule.get()
  llvm::Module* module;

  /** Active semantic input while walking semantic nodes; never an AST adapter.
   */
  const semantic_analysis::program::SemanticProgram* activeProgram = nullptr;

  /** Read the active immutable program, rejecting emission without a program.
   */
  const semantic_analysis::program::SemanticProgram& semanticProgram() const {
    if (!activeProgram) {
      sun::support::logAndThrowError(
          "Semantic codegen requires an active program");
    }
    return *activeProgram;
  }

  /** Recover source coordinates from the active semantic program. */
  sun::support::Position position(
      const semantic_analysis::program::SourceOrigin& origin) const {
    const auto& span = semanticProgram().source(origin.syntax);
    return {static_cast<int>(span.line), static_cast<int>(span.column),
            static_cast<int>(span.begin), span.file};
  }

  /** Program type lowering and LLVM caches owned by this backend. */
  LLVMTypeResolver typeResolver;

  // Source locations support traces; -g additionally includes variables and
  // types.
  sun::codegen::DebugInfoBuilder debugInfo;

  // Where the emitter currently is
  FunctionFrame frame;

  /** Connects LLVM generation state to the results of semantic analysis. */
  explicit CodegenState(CodegenContext& ctx)
      : ctx(ctx),
        module(ctx.mainModule.get()),
        typeResolver(ctx.getContext(), &ctx.mainModule->getDataLayout()),
        debugInfo(ctx.mainModule.get(), ctx.debugInfoEnabled(),
                  ctx.optimizationEnabled(), ctx.exceptionTraceDepth > 0) {}

  /** Connects LLVM generation state to the semantic type registry. */
  CodegenState(const CodegenState&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  CodegenState& operator=(const CodegenState&) = delete;

  /** Provides the LLVM instruction builder used by the active generator. */
  llvm::IRBuilder<>& builder() { return *ctx.builder; }

  /** Provides the LLVM context that owns generated types and constants. */
  llvm::LLVMContext& llvmContext() { return ctx.getContext(); }

  /**
   * Restores what the enclosing function's returns were allowed to do, so a
   * nested function or method body cannot leak its own contract outwards.
   */
  struct ReturnGuard {
    CodegenState& state;
    bool savedCanError;
    bool savedReturnsRef;

    /** Saves the active function return state for restoration when the guard
     * leaves scope. */
    explicit ReturnGuard(CodegenState& s)
        : state(s),
          savedCanError(s.frame.canError),
          savedReturnsRef(s.frame.returnsRef) {}

    /** Restores the previous function return state when the guard leaves scope.
     */
    ~ReturnGuard() {
      state.frame.canError = savedCanError;
      state.frame.returnsRef = savedReturnsRef;
    }

    /** Saves the active function return state for restoration when the guard
     * leaves scope. */
    ReturnGuard(const ReturnGuard&) = delete;
    /** Disallows assignment so ownership and object identity cannot be
     * duplicated. */
    ReturnGuard& operator=(const ReturnGuard&) = delete;
  };

  /**
   * Returns the builder to where it was, so emitting a nested function or a
   * synthesized helper does not strand the outer body's insertion point.
   * Restores nothing if the builder had no insertion point to begin with.
   */
  struct InsertPointGuard {
    CodegenState& state;
    llvm::BasicBlock* block;
    llvm::BasicBlock::iterator point;

    /** Saves the current LLVM insertion point for later restoration. */
    explicit InsertPointGuard(CodegenState& s)
        : state(s), block(s.ctx.builder->GetInsertBlock()) {
      if (block) {
        point = s.ctx.builder->GetInsertPoint();
      }
    }

    /** Restores the previous LLVM instruction insertion point. */
    ~InsertPointGuard() {
      if (block) {
        state.ctx.builder->SetInsertPoint(block, point);
      }
    }

    /** Saves the current LLVM insertion point for later restoration. */
    InsertPointGuard(const InsertPointGuard&) = delete;
    /** Disallows assignment so ownership and object identity cannot be
     * duplicated. */
    InsertPointGuard& operator=(const InsertPointGuard&) = delete;
  };
};

}  // namespace sun::codegen
