/** Lowers read-only semantic types into one context's LLVM representations. */
#pragma once

#include <map>
#include <optional>

#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Type.h"
#include "types/types.h"

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
using sun::types::EnumType;
using sun::types::LambdaType;
using sun::types::TypePtr;

/** Lowers completed semantic types without modifying them.
 * Semantic descriptions must remain alive and unchanged while cached here.
 * All LLVM pointers and layout caches belong to this resolver's context.
 */
class LLVMTypeResolver {
  llvm::LLVMContext& ctx;

  // Fixed target layout for this resolver; required for payload enum storage.
  std::optional<llvm::DataLayout> dataLayout;

  // Shared closure type { ptr, ptr } for lambda values
  llvm::StructType* closureType = nullptr;

  // Shared static pointer type { ptr, i64 } for static_ptr<T>
  llvm::StructType* staticPtrType = nullptr;

  // Cache of resolved types to avoid recreating them
  std::map<const sun::types::Type*, llvm::Type*> typeCache;
  std::map<const EnumType*, std::map<std::string, llvm::StructType*>>
      enumVariants;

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

  /**
   * Storage struct for a payload enum: { i32 tag, [M x unitTy] } where unitTy
   * matches the max payload alignment, so LLVM's natural layout aligns the
   * payload area. The structural layout is owned by this LLVM context.
   */
  llvm::StructType* getEnumStorageType(const EnumType& enumType);

  /**
   * Field index of payload `i` in a variant view struct (field 0 is the
   * tag; a padding field may follow it — see getEnumVariantStruct)
   */
  unsigned enumPayloadFieldIndex(const EnumType& enumType,
                                 const std::string& variantName, size_t i) {
    llvm::StructType* vt = getEnumVariantStruct(enumType, variantName);
    const sun::types::EnumVariant* v = enumType.getVariant(variantName);
    unsigned base =
        vt->getNumElements() - static_cast<unsigned>(v->payloadTypes.size());
    return base + static_cast<unsigned>(i);
  }

  /** Returns a variant view whose payload offsets match the enum storage. */
  llvm::StructType* getEnumVariantStruct(const EnumType& enumType,
                                         const std::string& variantName);

  /** Resolves class fields and caches the aggregate in this LLVM context. */
  llvm::StructType* getClassStorageType(const sun::types::ClassType& type);

  /** Resolves inline storage, including the value form of interface borrows. */
  llvm::Type* resolveStorage(const TypePtr& type);

  /** Returns inline array storage, or null for an unsized array. */
  llvm::Type* getArrayStorageType(const sun::types::ArrayType& type);

  /**
   * Get or create the shared closure struct type { ptr, ptr }.
   * Lambda values use this same struct for type equality.
   */
  llvm::StructType* getClosureType();

  /**
   * Get or create the shared static pointer struct type { ptr, i64 }.
   * Used for static_ptr&lt;T&gt; types.
   */
  llvm::StructType* getStaticPtrType();

  /**
   * Resolve a sun::types::Type to its corresponding llvm::Type.
   * - Named functions become pointers and lambdas become closure structs
   * - Primitives map directly
   * - Class types become LLVM struct types
   */
  llvm::Type* resolve(const sun::types::Type& type);
  /** Maps a semantic type to the LLVM representation used in generated code. */
  llvm::Type* resolve(const TypePtr& type);

  /** Lowers a function's return value, including returned interface views. */
  llvm::Type* resolveReturnType(const sun::types::FunctionType& funcType);

  /** Lowers each parameter using its value representation. */
  std::vector<llvm::Type*> resolveParamTypes(
      const sun::types::FunctionType& funcType);

  /**
   * Get the LLVM function type for a sun::types::FunctionType with
   * closure. This includes the hidden closure pointer as the first parameter.
   * Signature: (ptr, user_params...) -> return_type
   */
  llvm::FunctionType* resolveFunctionSignature(
      const sun::types::FunctionType& funcType);

  /**
   * Get the LLVM function type for a sun::types::FunctionType
   * WITHOUT closure. This is a direct function with no hidden parameter.
   * Signature: (user_params...) -> return_type
   */
  llvm::FunctionType* resolveDirectFunctionSignature(
      const sun::types::FunctionType& funcType);

  /**
   * Get the LLVM function type for a sun::types::LambdaType.
   * This includes the hidden fat pointer as the first parameter.
   * Signature: (ptr, user_params...) -> return_type
   */
  llvm::FunctionType* resolveLambdaSignature(const LambdaType& lambdaType);

  /**
   * Resolve a lambda type's return type.
   */
  llvm::Type* resolveReturnType(const LambdaType& lambdaType);

  /**
   * Resolve lambda parameter types.
   */
  std::vector<llvm::Type*> resolveParamTypes(const LambdaType& lambdaType);

  /**
   * Resolve a type for use as a function return type.
   * For compound types (classes), this returns the struct type by value
   * rather than a pointer, enabling proper return-by-value semantics.
   */
  llvm::Type* resolveForReturn(const TypePtr& type);
  /** Chooses the LLVM representation for a function return value. */
  llvm::Type* resolveForReturn(const sun::types::Type& type);

  /**
   * Check if a sun::types::Type is a function type (named function,
   * direct call).
   */
  static bool isFunctionType(const sun::types::Type& type) {
    return type.getKind() == sun::types::Type::Kind::Function;
  }

  /** Reports whether a semantic type represents an ordinary function. */
  static bool isFunctionType(const TypePtr& type) {
    return type && type->getKind() == sun::types::Type::Kind::Function;
  }

  /**
   * Check if a sun::types::Type is a lambda type (anonymous
   * function, fat pointer call).
   */
  static bool isLambdaType(const sun::types::Type& type) {
    return type.getKind() == sun::types::Type::Kind::Lambda;
  }

  /** Reports whether a semantic type represents a captured callable. */
  static bool isLambdaType(const TypePtr& type) {
    return type && type->getKind() == sun::types::Type::Kind::Lambda;
  }

  /**
   * Check if a sun::types::Type is callable (either function or
   * lambda).
   */
  static bool isCallable(const sun::types::Type& type) {
    return isFunctionType(type) || isLambdaType(type);
  }

  /** Reports whether this value can be invoked as a function. */
  static bool isCallable(const TypePtr& type) {
    return type && (isFunctionType(type) || isLambdaType(type));
  }
};

}  // namespace sun::codegen
