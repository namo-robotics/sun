#include <llvm/IR/Attributes.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "intrinsics/intrinsic.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/program/value_properties.h"
// src/codegen/intrinsics/generic.cpp - Generic intrinsic function codegen
//
// This file contains codegen for generic (type-parameterized) intrinsics:
// - _sizeof<T>, _init<T>, _load<T>, _store<T>
// - _ptr_as_raw<T>, _address_of<T>, _to_ref<T>, _is<T>

#include "codegen/codegen_visitor.h"
#include "codegen/intrinsics/intrinsics_generator.h"
#include "llvm/TargetParser/Triple.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::allocateAlignedBytes(Value* bytes,
                                                 uint64_t alignment) {
  auto* i64 = llvm::Type::getInt64Ty(ctx.getContext());
  auto* pointer = llvm::PointerType::getUnqual(ctx.getContext());
  // Ordinary scalar storage retains the existing malloc fast path.
  if (alignment <= module->getDataLayout().getPointerABIAlignment(0).value()) {
    auto function = module->getOrInsertFunction(
        "malloc", llvm::FunctionType::get(pointer, {i64}, false));
    auto* allocation = ctx.builder->CreateCall(function, {bytes});
    allocation->addFnAttr(llvm::Attribute::NoBuiltin);
    return allocation;
  }
  llvm::Triple target(module->getTargetTriple());
  if (!target.isOSLinux() && !target.isOSDarwin()) {
    logAndThrowError(
        "Over-aligned heap allocation is not supported for target '" +
        module->getTargetTriple() + "'");
  }
  alignment =
      std::max<uint64_t>(alignment, module->getDataLayout().getPointerSize());
  auto* slot = gen_.createEntryBlockAlloca(
      ctx.builder->GetInsertBlock()->getParent(), "aligned.memory", pointer);
  ctx.builder->CreateStore(ConstantPointerNull::get(pointer), slot);
  auto function = module->getOrInsertFunction(
      "posix_memalign",
      llvm::FunctionType::get(llvm::Type::getInt32Ty(ctx.getContext()),
                              {pointer, i64, i64}, false));
  ctx.builder->CreateCall(function,
                          {slot, ConstantInt::get(i64, alignment), bytes});
  return ctx.builder->CreateLoad(pointer, slot);
}

void IntrinsicsGenerator::codegenTargetAssertion(
    const sun::semantic_analysis::program::IntrinsicNode& expr) {
  using namespace sun::semantic_analysis::program;
  using sun::semantic_analysis::DeclarationKind;
  using sun::semantic_analysis::EnumDeclarationRecord;
  using sun::semantic_analysis::VariantDeclarationRecord;
  const auto& program = state_.semanticUnit();
  const auto location = state_.position(expr.origin);
  if (expr.operation == sun::intrinsics::Intrinsic::AssertCTarget) {
    const auto& expected = static_cast<const ConstantNode&>(
                               program.tree().node(expr.operands.front()))
                               .constantEvalResult->text;
    const auto actual = module->getTargetTriple();
    llvm::Triple expectedTriple(llvm::Triple::normalize(expected));
    llvm::Triple actualTriple(llvm::Triple::normalize(actual));
    if (expectedTriple.isMacOSX() && actualTriple.isMacOSX()) {
      expectedTriple.setOSName("darwin");
      actualTriple.setOSName("darwin");
      if (expectedTriple.getArchName() == "arm64") {
        expectedTriple.setArchName("aarch64");
      }
      if (actualTriple.getArchName() == "arm64") {
        actualTriple.setArchName("aarch64");
      }
    }
    if (expectedTriple.str() != actualTriple.str()) {
      logAndThrowError("C binding target mismatch: expected '" + expected +
                           "', actual '" + actual + "'",
                       location);
    }
    return;
  }
  const auto& type = program.types().getTypeRecord(expr.typeArgument);
  auto* storage = llvm::cast<llvm::StructType>(
      typeResolver.resolve(program, expr.typeArgument));
  const auto& layout = module->getDataLayout();
  std::vector<uint64_t> actual{layout.getTypeAllocSize(storage).getFixedValue(),
                               layout.getABITypeAlign(storage).value()};
  std::vector<std::string> labels{"size", "alignment"};
  for (auto member : nominalMembers(program, type)) {
    const auto& field = program.declarations().getDefinedRecord(member);
    if (field.getKind() != DeclarationKind::Field) {
      continue;
    }
    actual.push_back(layout.getStructLayout(storage)->getElementOffset(
        typeResolver.semanticFieldIndex(program, member)));
    labels.push_back("offset of " + field.name);
  }
  for (size_t index = 0; index < actual.size(); ++index) {
    const auto expected = static_cast<const ConstantNode&>(
                              program.tree().node(expr.operands[index]))
                              .constantEvalResult->bits;
    if (actual[index] != expected) {
      logAndThrowError("C layout mismatch for '" + type.name +
                           "': " + labels[index] + " expected " +
                           std::to_string(expected) + ", actual " +
                           std::to_string(actual[index]),
                       location);
    }
  }
}

Value* IntrinsicsGenerator::codegenEnumFromIntIntrinsic(
    const sun::semantic_analysis::program::IntrinsicNode& expr) {
  using namespace sun::semantic_analysis::program;
  using sun::semantic_analysis::DeclarationKind;
  using sun::semantic_analysis::EnumDeclarationRecord;
  using sun::semantic_analysis::VariantDeclarationRecord;
  const auto& program = state_.semanticUnit();
  const auto& target = program.types().getTypeRecord(expr.typeArgument);
  const auto& enumeration =
      program.declarations().getDefinedRecord<EnumDeclarationRecord>(
          target.declaration);
  const auto& underlying =
      program.types().getTypeRecord(enumeration.underlyingType);
  const auto operand = expr.operands.front();
  const auto& source =
      program.types().getTypeRecord(program.tree().node(operand).type);
  auto* comparisonType = IntegerType::get(ctx.getContext(), 65);
  auto* value = ctx.builder->CreateIntCast(gen_.codegen(operand),
                                           comparisonType, source.isSigned);
  Value* valid = ConstantInt::getFalse(ctx.getContext());
  for (auto member : target.members) {
    const auto tag = *program.declarations()
                          .getDefinedRecord<VariantDeclarationRecord>(member)
                          .variantTag;
    const auto bits = APInt(64, static_cast<uint64_t>(tag));
    auto* matches = ctx.builder->CreateICmpEQ(
        value,
        ConstantInt::get(ctx.getContext(),
                         underlying.isSigned ? bits.sext(65) : bits.zext(65)));
    valid = ctx.builder->CreateOr(valid, matches);
  }
  auto* storageType =
      cast<StructType>(typeResolver.resolve(program, expr.type));
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* storage =
      gen_.createEntryBlockAlloca(function, "enum.option", storageType);
  ctx.builder->CreateStore(Constant::getNullValue(storageType), storage);
  auto* tagType = llvm::Type::getInt32Ty(ctx.getContext());
  const auto some =
      *program.declarations()
           .getDefinedRecord<VariantDeclarationRecord>(expr.successVariant)
           .variantTag;
  const auto none =
      *program.declarations()
           .getDefinedRecord<VariantDeclarationRecord>(expr.failureVariant)
           .variantTag;
  auto* tag = ctx.builder->CreateSelect(valid, ConstantInt::get(tagType, some),
                                        ConstantInt::get(tagType, none));
  ctx.builder->CreateStore(
      tag, ctx.builder->CreateStructGEP(storageType, storage, 0));
  auto* someType =
      typeResolver.getEnumVariantStruct(program, expr.successVariant);
  const auto field =
      typeResolver.enumPayloadFieldIndex(program, expr.successVariant, 0);
  ctx.builder->CreateStore(
      ctx.builder->CreateTrunc(
          value, typeResolver.resolve(program, expr.typeArgument)),
      ctx.builder->CreateStructGEP(someType, storage, field));
  return storage;
}

}  // namespace sun::codegen::intrinsics
