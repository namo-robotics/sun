/** @file Emits memory accesses using alignment proved for their actual
 * addresses. */
#pragma once

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/Transforms/Utils/Local.h>

/** Lowers compiler-managed storage without assuming a field is naturally
 * aligned. */
namespace sun::codegen {
/** Load a value using the alignment known for its address.
 * For example, an integer inside a packed class may require byte alignment.
 * @param builder Builder positioned at the access.
 * @param type LLVM representation to load.
 * @param storage Address of the selected storage.
 * @param name Optional instruction name.
 * @return Loaded value.
 */
inline llvm::LoadInst* loadStorage(llvm::IRBuilder<>& builder, llvm::Type* type,
                                   llvm::Value* storage,
                                   const llvm::Twine& name = "") {
  const auto& layout = builder.GetInsertBlock()->getModule()->getDataLayout();
  return builder.CreateAlignedLoad(
      type, storage, llvm::getKnownAlignment(storage, layout), name);
}

/** Store a value using the alignment known for its address.
 * For example, a borrowed packed field must not acquire its type's natural
 * alignment.
 * @param builder Builder positioned at the access.
 * @param value Value to store.
 * @param storage Address of the destination.
 * @return Store instruction.
 */
inline llvm::StoreInst* storeStorage(llvm::IRBuilder<>& builder,
                                     llvm::Value* value, llvm::Value* storage) {
  const auto& layout = builder.GetInsertBlock()->getModule()->getDataLayout();
  return builder.CreateAlignedStore(value, storage,
                                    llvm::getKnownAlignment(storage, layout));
}

/** Copy inline storage using independently proved source and destination
 * alignment. For example, move an unaligned nested class into an aligned local
 * variable.
 * @param builder Builder positioned at the transfer.
 * @param destination Address receiving the bytes.
 * @param source Address supplying the bytes.
 * @param bytes Number of bytes in the selected representation.
 * @return Memory-copy instruction.
 */
inline llvm::CallInst* copyStorage(llvm::IRBuilder<>& builder,
                                   llvm::Value* destination,
                                   llvm::Value* source, uint64_t bytes) {
  const auto& layout = builder.GetInsertBlock()->getModule()->getDataLayout();
  return builder.CreateMemCpy(
      destination, llvm::getKnownAlignment(destination, layout), source,
      llvm::getKnownAlignment(source, layout), bytes);
}
}  // namespace sun::codegen
