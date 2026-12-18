/** Lowers read-only semantic types into one context's LLVM representations. */
#pragma once

#include <map>
#include <optional>
#include <unordered_map>

#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Type.h"
#include "semantic_analysis/program/semantic_program.h"

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

/** Lowers completed semantic types without modifying them.
 * Published semantic types use program-owned IDs as cache keys.
 * All LLVM pointers and layout caches belong to this resolver's context.
 */
class LLVMTypeResolver {
  llvm::LLVMContext& ctx;

  // Fixed target layout for this resolver; required for payload enum storage.
  std::optional<llvm::DataLayout> dataLayout;

  /** Hash table positions; TypeId equality also checks program identity. */
  struct ProgramTypeHash {
    /** Hash a local type without weakening its full identity comparison. */
    size_t operator()(semantic_analysis::program::TypeId id) const {
      return std::hash<size_t>{}(id.index());
    }
  };

  /** Context-owned representations keyed by IDs, never semantic object
   * addresses. */
  std::unordered_map<semantic_analysis::program::TypeId, llvm::Type*,
                     ProgramTypeHash>
      programTypeCache;

  /** Variant views share the same target-owned tag and payload layout. */
  std::unordered_map<semantic_analysis::program::TypeId,
                     std::vector<llvm::StructType*>, ProgramTypeHash>
      programEnumVariants;

  // Shared closure type { ptr, ptr } for lambda values
  llvm::StructType* closureType = nullptr;

  // Shared static pointer type { ptr, i64 } for static_ptr<T>
  llvm::StructType* staticPtrType = nullptr;

 public:
  /** Creates a type resolver using the supplied LLVM context and target layout.
   */
  explicit LLVMTypeResolver(llvm::LLVMContext& context,
                            const llvm::DataLayout* dl = nullptr)
      : ctx(context) {
    if (dl) {
      dataLayout = *dl;
    }
  }

  /** Resolve a published scalar type in this context, checking ID ownership.
   * @param program Published storage used to validate and resolve the
   * identifier.
   * @param type Program-owned scalar type identifier.
   * @return The LLVM representation; unsupported type forms throw.
   */
  llvm::Type* resolve(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::TypeId type);

  /** Return a published class field's position in its target storage. */
  unsigned semanticFieldIndex(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::DeclarationId field);

  /** Resolve the target layout of one published enum variant. */
  llvm::StructType* getEnumVariantStruct(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::DeclarationId variant);
  /** Return a payload field's position in the selected variant view. */
  unsigned enumPayloadFieldIndex(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::DeclarationId variant, size_t index);

  /** Lower a published direct scalar signature without mutable semantic types.
   */
  llvm::FunctionType* resolveDirectFunctionSignature(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::TypeId signature);

  /** Resolve inline storage, including complete borrowed interface views. */
  llvm::Type* resolveStorage(
      const semantic_analysis::program::SemanticProgram& program,
      semantic_analysis::program::TypeId type);

  /** Return the context-owned function and environment pointer pair. */
  llvm::StructType* getClosureType();
  /** Return the context-owned static data pointer and length pair. */
  llvm::StructType* getStaticPtrType();
};

}  // namespace sun::codegen
