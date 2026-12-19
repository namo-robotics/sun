#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

// scope_manager.h — The scope stack, and everything that gets dropped
//
// Two jobs that cannot sensibly be separated: remembering what each scope
// holds, and emitting the code that releases it. Sun never copies a compound
// value implicitly, so every class instance, payload enum and heap allocation
// has exactly one owner and exactly one release site — this is where those
// release sites are decided and written.
//
// A scope records its variables, the values it owns, and whether it marks a
// function entry. Leaving a scope drops what it still owns, innermost first,
// in reverse order of acquisition. Moving a value out marks it so its drop
// becomes a no-op.
//
// A moved value gets a drop flag beside its storage. The flag is cleared on
// a move and set on reassignment, so conditional moves and replacements leave
// exactly one owner. Fields use separate flags and keep the class layout
// intact.

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Value.h>
#include <llvm/IR/ValueHandle.h>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "codegen/codegen_state.h"
#include "support/source_location.h"

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {

/**
 * A stack value the current scope must run drop code for: a class instance
 * (deinit plus field recursion) or a payload enum carrying owning payloads
 * (its synthesized drop function).
 */
struct ClassAllocation {
  // Address of the instance/storage. Usually an alloca; an owned lambda
  // capture is a slot inside the closure environment instead, so this is the
  // address rather than the alloca itself.
  llvm::Value* alloca;
  std::string varName;  // Variable name (for debugging)
  bool moved;           // If true, ownership transferred - don't drop

  // Created on a move so later conditional assignments can restore ownership.
  llvm::Value* dropFlag = nullptr;

  // Where the value became owned, so a drop flag can be set there if one is
  // ever needed: an instruction to insert after, or the block to insert at the
  // top of. Weak, because it is only consulted when a move needs a flag.
  llvm::WeakTrackingVH ownedAt;
  /** Last explicit ownership release, used to omit cleanup on dominated paths.
   */
  llvm::WeakTrackingVH releasedAt;

  /** Published value type for allocations produced by the semantic pipeline. */
  sun::semantic_analysis::program::TypeId semanticType;
  /** Cleanup belongs to a caller's closure environment, while this function may
   * update its ownership. */
  bool externalOwner = false;

  bool isField = false;  // Field cleanup belongs to the containing value.
  bool unwindOnly =
      false;  // Constructor fields belong to the caller on success.
};

/**
 * One scope's variables and the values it is responsible for releasing.
 */
struct CodegenScope {
  bool isFunctionBoundary = false;  // True for scopes marking function entry
  bool hasDebugScope = false;  // True when a DILexicalBlock was opened with it
  std::vector<ClassAllocation> classAllocations;
};

/**
 * Owns the scope stack for the function being emitted and writes the drop
 * code for everything in it.
 *
 * The stack itself is reachable through the container-shaped accessors
 * (`back()`, `size()`, `empty()`, `operator[]`) because callers legitimately
 * register a variable in the innermost scope or record how deep they are.
 * Everything else — finding a variable, taking ownership of a value, giving
 * it up, releasing what is left — goes through a named method.
 */
class ScopeManager {
 public:
  /** Creates the manager that tracks generated scopes and their cleanup. */
  ScopeManager(sun::codegen::CodegenState& state,
               sun::codegen::CodegenVisitor& gen)
      : state_(state), gen_(gen), ctx(state.ctx) {}

  /** Creates the manager that tracks generated scopes and their cleanup. */
  ScopeManager(const ScopeManager&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  ScopeManager& operator=(const ScopeManager&) = delete;

  // ---------------------------------------------------------------
  // The stack itself
  // ---------------------------------------------------------------

  /** Reports whether this object contains no entries. */
  bool empty() const { return scopes_.empty(); }

  /** Returns the number of stored entries. */
  size_t size() const { return scopes_.size(); }

  /** Provides access to the most recently entered scope. */
  CodegenScope& back() { return scopes_.back(); }

  /** Provides indexed access to the stored elements. */
  CodegenScope& operator[](size_t i) { return scopes_[i]; }

  /**
   * Open a scope that holds no source block of its own
   */
  CodegenScope& push() {
    scopes_.emplace_back();
    return scopes_.back();
  }

  /**
   * Open a scope for a source block (if/else or loop). Also opens a
   * DILexicalBlock so debuggers see block-accurate variable visibility (no-op
   * without -g); pop() closes it symmetrically.
   */
  CodegenScope& push(const sun::support::SourceLocation& loc);

  /**
   * Close the innermost scope, dropping whatever it still owns
   */
  void pop();

  /**
   * Index of the innermost function-boundary scope. Falls back to the
   * innermost scope (old single-scope cleanup behavior) if none is marked,
   * so an unmarked context can never emit references into another function.
   */
  size_t functionBoundaryDepth() const {
    for (size_t i = scopes_.size(); i-- > 0;) {
      if (scopes_[i].isFunctionBoundary) {
        return i;
      }
    }
    return scopes_.empty() ? 0 : scopes_.size() - 1;
  }

  /** Track an owned semantic value, or a constructor field released only on
   * unwind.
   * @param storage Address of the initialized value.
   * @param name Diagnostic name of its storage.
   * @param type Published value type.
   * @param unwindOnly Keep a constructor field in the function scope until
   * construction completes.
   */
  void trackSemanticAllocation(llvm::Value* storage, const std::string& name,
                               sun::semantic_analysis::program::TypeId type,
                               bool unwindOnly = false);
  /** Share ownership flags for a captured value and its owned class fields.
   * For example, releasing a captured field suppresses its creator's cleanup.
   * @param storage Captured value's address in the environment.
   * @param name Diagnostic name of the captured value.
   * @param type Published value type.
   * @param flags Existing flag table in the callable, or null in its creator.
   * @return Address of the shared table of ownership flag pointers.
   */
  llvm::Value* trackSemanticCapture(
      llvm::Value* storage, const std::string& name,
      sun::semantic_analysis::program::TypeId type,
      llvm::Value* flags = nullptr);
  /** Transfer a semantic owner or field, retaining its conditional cleanup
   * flag. */
  void markSemanticMoved(llvm::Value* storage,
                         sun::semantic_analysis::program::TypeId type);
  /** Find semantic ownership by storage path and selected type. */
  ClassAllocation* findSemanticAllocation(
      llvm::Value* storage, sun::semantic_analysis::program::TypeId type);
  /** Restore a semantic destination after initialization or replacement. */
  void markSemanticInitialized(llvm::Value* storage,
                               sun::semantic_analysis::program::TypeId type);
  /** Drop a semantic value if its tracked ownership flag is still set. */
  void emitSemanticDropInPlace(sun::semantic_analysis::program::TypeId type,
                               llvm::Value* storage, const std::string& name);
  /** Emit selected destructors and recursively release owned aggregate storage.
   */
  void emitSemanticDrop(sun::semantic_analysis::program::TypeId type,
                        llvm::Value* storage, const std::string& name);

  /**
   * True if any scope at or above `depth` holds an owner —
   * i.e. unwinding past this point would need cleanup
   */
  bool hasLiveOwners(size_t depth) const;

  // ---------------------------------------------------------------
  // Emitting drops
  // ---------------------------------------------------------------

  /**
   * Emit cleanup for every scope from the innermost down to the innermost
   * function boundary. Used by return paths and function ends.
   */
  void emitScopeCleanup() { emitCleanupToDepth(functionBoundaryDepth()); }

  /**
   * Emit cleanup for all scopes from the innermost down to index `depth`
   * (inclusive), without popping any. Used by break/continue/throw paths that
   * jump out of several scopes at once.
   */
  void emitCleanupToDepth(size_t depth, bool unwinding = false);

  /**
   * Emit cleanup for a single scope's allocations (LIFO), without popping it
   */
  void emitCleanupForScope(CodegenScope& scope, bool unwinding = false);

 private:
  /** Update static ownership and an existing runtime flag together. */
  void setOwnership(ClassAllocation& alloc, bool owned);

  /** Release an interface allocation through its stored cleanup function. */
  void emitInterfaceDrop(llvm::Value* storage, const std::string& name);

  /**
   * Give `alloc` a drop flag if it has none: an i1 slot that starts false in
   * the entry block and is set where the value became owned, so it is true
   * exactly when this frame still owns the value.
   */
  void ensureDropFlag(ClassAllocation& alloc);

  /**
   * Drop `alloc` only if its drop flag says this frame still owns it, then
   * clear the flag.
   */
  void emitFlaggedDrop(const ClassAllocation& alloc);

  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;
  sun::codegen::CodegenContext& ctx;

  std::vector<CodegenScope> scopes_;
};

}  // namespace sun::codegen::scopes
