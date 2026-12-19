/** Constructs builtin LLVM value layouts independently of semantic types. */
#pragma once

#include "codegen/llvm_struct_names.h"
#include "llvm/IR/DerivedTypes.h"

/** Describes machine representations used by the native backend. */
namespace sun::codegen {
/** Constructs builtin layouts in the requesting LLVM context. */
struct LLVMValueLayouts {
  /** Identifies pointer fields in the owning interface representation. */
  enum OwnerField : unsigned { Owner, Object, Vtable, Deinit };

  /** Returns the allocation, receiver, dispatch table, and cleanup pointers. */
  static llvm::StructType* getOwnedInterfaceType(llvm::LLVMContext& ctx) {
    if (auto* existing =
            llvm::StructType::getTypeByName(ctx, "sun.interface.owner")) {
      return existing;
    }
    auto* pointer = llvm::PointerType::getUnqual(ctx);
    return llvm::StructType::create(ctx, {pointer, pointer, pointer, pointer},
                                    "sun.interface.owner");
  }

  /** Returns the context-owned borrowed interface layout. */
  static llvm::StructType* getBorrowedInterfaceType(llvm::LLVMContext& ctx) {
    if (auto* existing =
            llvm::StructType::getTypeByName(ctx, builtin::InterfaceFat)) {
      return existing;
    }
    auto* ptrTy = llvm::PointerType::getUnqual(ctx);
    return llvm::StructType::create(ctx, {ptrTy, ptrTy}, builtin::InterfaceFat);
  }

  /** Returns the array view: element address, rank, and dimension-table
   * address. */
  static llvm::StructType* getArrayViewType(llvm::LLVMContext& ctx) {
    if (auto* existing =
            llvm::StructType::getTypeByName(ctx, builtin::ArrayStruct)) {
      return existing;
    }
    return llvm::StructType::create(
        ctx,
        {
            llvm::PointerType::getUnqual(ctx),  // data ptr
            llvm::Type::getInt32Ty(ctx),        // ndims
            llvm::PointerType::getUnqual(ctx)   // dims ptr (points to i64[])
        },
        builtin::ArrayStruct);
  }

  /** Returns the context-owned slice layout. */
  static llvm::StructType* getSliceType(llvm::LLVMContext& ctx) {
    auto* index = llvm::Type::getInt64Ty(ctx);
    return llvm::StructType::get(ctx, {index, index});
  }
};
}  // namespace sun::codegen
