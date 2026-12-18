#pragma once

#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/ValueHandle.h>

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "codegen/codegen_state.h"

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {

/**
 * Map resolved declarations to LLVM functions and track their origins.
 */
class FunctionRegistry {
 public:
  /** Share the module and declaration table used by this codegen run. */
  explicit FunctionRegistry(sun::codegen::CodegenState& state)
      : state_(state) {}

  /** Disallows copying so the owned state cannot be duplicated. */
  FunctionRegistry(const FunctionRegistry&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  FunctionRegistry& operator=(const FunctionRegistry&) = delete;

  // ---------------------------------------------------------------
  // Where functions came from
  // ---------------------------------------------------------------

  /**
   * Snapshot the module's current declarations. Call after the precompiled
   * bitcode has been declared but before codegen starts.
   */
  void snapshotPrecompiled(llvm::Module& module) {
    for (auto& f : module) {
      if (!f.getName().empty()) {
        precompiled_.insert(f.getName().str());
      }
    }
  }

  /**
   * True if the function was declared from precompiled bitcode rather than
   * by codegen itself
   */
  bool isPrecompiled(const std::string& name) const {
    return precompiled_.count(name) > 0;
  }

  /**
   * Note a function as user-written, so an IR dump includes it
   */
  void noteUserDefined(const std::string& name) { userDefined_.insert(name); }

  /**
   * The user-written function names, for filtering an IR dump
   */
  const std::set<std::string>& userDefined() const { return userDefined_; }

  /** Bind a program-owned callable declaration to its LLVM function. */
  void registerFunction(semantic_analysis::program::DeclarationId declaration,
                        llvm::Function* function);
  /** Find the LLVM function for a program-owned callable declaration. */
  llvm::Function* lookupFunctionById(
      semantic_analysis::program::DeclarationId declaration);

 private:
  /** Hash table positions; DeclarationId equality also checks program identity.
   */
  struct SemanticDeclarationHash {
    /** Hash a program-owned declaration without weakening identity comparison.
     */
    size_t operator()(semantic_analysis::program::DeclarationId id) const {
      return std::hash<size_t>{}(id.index());
    }
  };

  /** Full IDs keep declarations from independent programs distinct. */
  std::unordered_map<semantic_analysis::program::DeclarationId,
                     llvm::WeakTrackingVH, SemanticDeclarationHash>
      semanticFunctions_;
  sun::codegen::CodegenState& state_;

  // Declared from precompiled bitcode before codegen started
  std::set<std::string> precompiled_;

  // Written by the user, as opposed to pulled in from a library
  std::set<std::string> userDefined_;
};

}  // namespace sun::codegen::functions
