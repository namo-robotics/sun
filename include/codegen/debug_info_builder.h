/** Emits source locations for traces and full debug metadata for -g builds. */
#pragma once

#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "codegen/llvm_type_resolver.h"
#include "support/source_location.h"

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

/** Builds source-level debug metadata for generated LLVM code. */
class DebugInfoBuilder {
  llvm::Module* module_ = nullptr;
  std::unique_ptr<LLVMTypeResolver> typeResolver_;
  std::unique_ptr<llvm::DIBuilder> di_;
  llvm::DICompileUnit* cu_ = nullptr;
  std::map<std::string, llvm::DIFile*> fileCache_;

  /** Hash local positions while equality retains the containing program
   * identity. */
  struct ProgramTypeHash {
    /** Return the hash of a type's local table position. */
    size_t operator()(semantic_analysis::program::TypeId id) const {
      return std::hash<size_t>{}(id.index());
    }
  };

  /** Completed debug types and forward declarations for recursive semantic
   * types. */
  std::unordered_map<semantic_analysis::program::TypeId, llvm::TrackingMDRef,
                     ProgramTypeHash>
      programTypeCache_;
  // Innermost-last stack of subprogram / lexical block scopes for the
  // function currently being emitted (mirrors CodegenVisitor's scopes).
  std::vector<llvm::DIScope*> scopeStack_;
  bool finalized_ = false;
  bool optimized_ = false;
  bool fullDebug_ = false;

 public:
  /**
   * Build debug metadata, recording whether the generated code is optimized.
   */
  DebugInfoBuilder(llvm::Module* module, bool enabled, bool optimized = false,
                   bool traceLocations = false);

  /** Reports whether debug metadata generation is enabled. */
  bool enabled() const { return di_ != nullptr; }

  /** Returns debug metadata for a source file, creating it when necessary. */
  llvm::DIFile* getFile(const std::optional<std::string>& path);

  /**
   * Create a DISubprogram for a defined function, attach it, push its scope,
   * and clear the builder's inherited debug location.
   */
  llvm::DISubprogram* enterFunction(llvm::IRBuilderBase& builder,
                                    llvm::Function* func,
                                    const std::string& name,
                                    const sun::support::SourceLocation& loc);
  /**
   * Pop scopes down through this function's subprogram and finalize it.
   */
  void exitFunction(llvm::Function* func);

  /**
   * Open a DILexicalBlock under the current scope so variables declared in
   * source blocks (if/else, loops, try/catch) get block-accurate visibility.
   * Returns true when a block was pushed (caller must pair with
   * popLexicalBlock); false when disabled or the insert point is in a
   * function without a subprogram.
   */
  bool pushLexicalBlock(llvm::IRBuilderBase& builder,
                        const sun::support::SourceLocation& loc);
  /** Leaves the current lexical block in debug metadata. */
  void popLexicalBlock();

  /**
   * Set the builder's debug location for the expression about to be emitted:
   * scoped to the insert-point function's subprogram, or cleared when that
   * function has none. Call once per expression dispatch.
   */
  void attachExpressionLocation(llvm::IRBuilderBase& builder,
                                const sun::support::SourceLocation& loc);

  /**
   * Drop the builder's debug location. Required when switching the insert
   * point into a function that has no subprogram (wrappers, init functions):
   * such functions must carry no debug locations at all.
   */
  void clearLocation(llvm::IRBuilderBase& builder);

  /** Describe storage using a published semantic type.
   * For example, an unsigned parameter retains its name, width and encoding.
   * @param builder Builder positioned at the declaration.
   * @param alloca Storage allocated for the variable or parameter.
   * @param name Source binding name.
   * @param program Published type storage.
   * @param type Published language type.
   * @param loc Source declaration location.
   * @param argument One-based parameter number, or zero for a local.
   */
  void declareSemanticVariable(
      llvm::IRBuilderBase& builder, llvm::AllocaInst* alloca,
      const std::string& name,
      const semantic_analysis::program::SemanticUnit& program,
      semantic_analysis::program::TypeId type,
      const sun::support::SourceLocation& loc, unsigned argument = 0);

  /** Resolve debug metadata from immutable semantic types, including array
   * elements. */
  llvm::DIType* resolveSemanticType(
      const semantic_analysis::program::SemanticUnit& program,
      semantic_analysis::program::TypeId type);

  /** Completes debug metadata construction before the module is emitted. */
  void finalize();

  /**
   * Remove all debug metadata a module carries (e.g. inherited from linked
   * .moon bundles built with -g), including the module flags that would make
   * emitObjectFile treat it as a debug build.
   */
  static void stripFromModule(llvm::Module& module);

  /** Makes recorded source locations relative to the entrypoint directory. */
  static void relativizeSourcePaths(llvm::Module& module,
                                    const std::string& entrypointDirectory);

 private:
  /** Creates the debug compilation unit when one is not already present. */
  llvm::DICompileUnit* ensureCompileUnit(
      const std::optional<std::string>& hint);
  /** Returns the debug scope active within the supplied function. */
  llvm::DILocalScope* currentLocalScope(llvm::Function* func) const;

  /** Creates debug metadata for a pointer to the supplied type. */
  llvm::DIType* pointerTo(llvm::DIType* pointee);
  /** Creates debug metadata describing the fields of an LLVM structure. */
  llvm::DIType* structFor(
      const std::string& name, llvm::StructType* st,
      const std::vector<std::pair<std::string, llvm::DIType*>>& members);
  /** Associates a debug variable with its generated storage and source scope.
   */
  void declareVariable(llvm::IRBuilderBase& builder, llvm::AllocaInst* alloca,
                       llvm::DILocalVariable* var,
                       const sun::support::SourceLocation& loc,
                       llvm::DILocalScope* scope);
};

}  // namespace sun::codegen
