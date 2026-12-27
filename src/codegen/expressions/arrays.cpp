#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "codegen/storage_access.h"
// src/codegen/arrays.cpp - Array type codegen
//
// A sized array<T, N> owns its elements inline: its LLVM type is [N x T] and,
// like a class, an expression of that type yields a POINTER to the storage.
// Copies are memcpys and moves are memcpys that then invalidate the source.
//
// An unsized array<T> exists only behind `ref`, as a view struct
// { ptr data, i32 ndims, ptr dims } built at the borrow site from a sized
// array. The view travels by value; its dims table is a private constant.
//
// This file contains codegen for:
// - Array literals: [1, 2, 3] or [[1, 2], [3, 4]]
// - Array indexing: arr[i] or arr[i, j] for n-dimensional arrays
// - ndims() and dim(i) on arrays and views
// - The __index__/__setindex__/__slice__ protocol on classes

#include "codegen/codegen_visitor.h"
#include "codegen/llvm_value_layouts.h"
#include "semantic_analysis/program/nodes/array_query_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

llvm::Value* CodegenVisitor::codegen(
    const semantic_analysis::program::ConstructNode& node) {
  const auto& program = state_.semanticUnit();
  if (node.variant) {
    return enums.codegenVariantConstruction(node);
  }
  if (semantic_analysis::program::isClassValue(program, node.type)) {
    return classes.codegen(node);
  }
  auto* type = typeResolver.resolve(program, node.type);
  auto* storage = createEntryBlockAlloca(
      ctx.builder->GetInsertBlock()->getParent(), "array.literal", type);
  std::vector<std::pair<llvm::Value*, semantic_analysis::program::TypeId>>
      pendingOwners;
  for (size_t i = 0; i < node.arguments.size(); ++i) {
    auto* value = codegen(node.arguments[i]);
    auto* element = ctx.builder->CreateGEP(
        type, storage, {ctx.builder->getInt64(0), ctx.builder->getInt64(i)});
    const auto elementType = program.tree().node(node.arguments[i]).type;
    if (semantic_analysis::program::isAggregateValue(program, elementType)) {
      if (!state_.semanticUnit().transfersOwnership(node.arguments[i])) {
        logAndThrowError(
            "Nested array construction requires a semantic transfer");
      }
      pendingOwners.emplace_back(value, elementType);
      auto* layout = typeResolver.resolve(program, elementType);
      const auto& data = module->getDataLayout();
      copyStorage(*ctx.builder, element, value, data.getTypeAllocSize(layout));
    } else {
      storeStorage(*ctx.builder, value, element);
    }
  }
  for (const auto& [address, element] : pendingOwners) {
    scopes.markSemanticMoved(address, element);
  }
  scopes.trackSemanticAllocation(storage, "array.value", node.type);
  return storage;
}

llvm::Value* CodegenVisitor::codegen(
    const semantic_analysis::program::IndexNode& node) {
  const auto& program = state_.semanticUnit();
  auto* base = codegen(node.base);
  auto* index = codegen(node.index);
  const auto& array =
      program.types().getTypeRecord(program.tree().node(node.base).type);
  if (array.dimensions.empty()) {
    std::vector<Value*> indices{index};
    for (auto coordinate : node.additionalIndices) {
      indices.push_back(codegen(coordinate));
    }
    return emitArrayViewIndex(
        base, typeResolver.resolve(program, array.element), indices);
  }
  return ctx.builder->CreateGEP(
      typeResolver.resolve(program, program.tree().node(node.base).type), base,
      {ctx.builder->getInt64(0), index});
}

// -------------------------------------------------------------------
// Views: the fat struct a sized array decays to at a `ref array<T>` site
// -------------------------------------------------------------------

// The dimension table of a sized array, as a private constant global shared
// by every view of an array with those dimensions. A view may outlive the
// frame that built it (it can be stored in a ref field), so its table must
// live for the whole program.
Constant* CodegenVisitor::arrayDimsTable(const std::vector<size_t>& dims) {
  std::string name = "arr.dims";
  for (size_t dim : dims) {
    name += "." + std::to_string(dim);
  }
  llvm::Type* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  llvm::ArrayType* tableType = llvm::ArrayType::get(i64Ty, dims.size());
  if (GlobalVariable* existing = module->getGlobalVariable(name, true)) {
    return existing;
  }
  std::vector<Constant*> values;
  for (size_t dim : dims) {
    values.push_back(ConstantInt::get(i64Ty, dim));
  }
  auto* table = new GlobalVariable(*module, tableType, /*isConstant=*/true,
                                   GlobalValue::PrivateLinkage,
                                   ConstantArray::get(tableType, values), name);
  table->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  return table;
}

Value* CodegenVisitor::emitArrayView(Value* storagePtr,
                                     const std::vector<size_t>& dims) {
  StructType* fatType =
      sun::codegen::LLVMValueLayouts::getArrayViewType(ctx.getContext());
  Value* view = UndefValue::get(fatType);
  view = ctx.builder->CreateInsertValue(view, storagePtr, 0, "view.data");
  view = ctx.builder->CreateInsertValue(
      view, ctx.builder->getInt32(static_cast<uint32_t>(dims.size())), 1,
      "view.ndims");
  view = ctx.builder->CreateInsertValue(view, arrayDimsTable(dims), 2,
                                        "view.dims");
  return view;
}

Value* CodegenVisitor::loadArrayView(Value* value) {
  if (!value) {
    return nullptr;
  }
  if (!value->getType()->isPointerTy()) {
    return value;
  }
  StructType* fatType =
      sun::codegen::LLVMValueLayouts::getArrayViewType(ctx.getContext());
  return loadStorage(*ctx.builder, fatType, value, "view.load");
}

Value* CodegenVisitor::emitArrayViewIndex(
    Value* base, llvm::Type* elemType, const std::vector<Value*>& indexValues) {
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  // A view: linear offset from the runtime dims table
  Value* view = loadArrayView(base);
  Value* dataPtr = ctx.builder->CreateExtractValue(view, 0, "arr.data.ptr");
  Value* dimsPtr = ctx.builder->CreateExtractValue(view, 2, "arr.dims.ptr");

  Value* offset = ctx.builder->getInt64(0);
  for (size_t i = 0; i < indexValues.size(); ++i) {
    Value* stride = ctx.builder->getInt64(1);
    for (size_t j = i + 1; j < indexValues.size(); ++j) {
      Value* dimJPtr = ctx.builder->CreateGEP(
          i64Ty, dimsPtr, ctx.builder->getInt64(j), "dim.j.ptr");
      Value* dimJ = loadStorage(*ctx.builder, i64Ty, dimJPtr, "dim.j");
      stride = ctx.builder->CreateMul(stride, dimJ, "stride.mul");
    }
    Value* term = ctx.builder->CreateMul(indexValues[i], stride, "idx.stride");
    offset = ctx.builder->CreateAdd(offset, term, "offset.add");
  }
  return ctx.builder->CreateGEP(elemType, dataPtr, offset, "arr.elem.ptr");
}

llvm::Value* CodegenVisitor::codegen(
    const semantic_analysis::program::ArrayQueryNode& node) {
  const auto& program = state_.semanticUnit();
  const auto& array =
      program.types().getTypeRecord(program.tree().node(node.array).type);
  const std::vector<size_t> dims(array.dimensions.begin(),
                                 array.dimensions.end());
  auto* integer = llvm::Type::getInt64Ty(ctx.getContext());
  if (!node.dimension) {
    if (!dims.empty()) {
      return ctx.builder->getInt64(dims.size());
    }
    auto* view = loadArrayView(codegen(node.array));
    return ctx.builder->CreateZExt(ctx.builder->CreateExtractValue(view, 1),
                                   integer);
  }
  auto* index = codegen(node.dimension);
  Value* table = nullptr;
  if (!dims.empty()) {
    if (const auto* constant = dyn_cast<ConstantInt>(index);
        constant && constant->getZExtValue() < dims.size()) {
      return ctx.builder->getInt64(dims[constant->getZExtValue()]);
    }
    table = arrayDimsTable(dims);
  } else {
    table =
        ctx.builder->CreateExtractValue(loadArrayView(codegen(node.array)), 2);
  }
  return loadStorage(*ctx.builder, integer,
                     ctx.builder->CreateGEP(integer, table, index));
}

}  // namespace sun::codegen
