/** @file Context-local lowering of published semantic scalar types. */
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Type.h>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

#include "abi/lowering_descriptors.h"
#include "codegen/llvm_type_resolver.h"
#include "codegen/llvm_value_layouts.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

/** Translates resolved semantic records into LLVM representations. */
namespace sun::codegen {
llvm::Type* LLVMTypeResolver::resolveStorage(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::TypeId type) {
  return semantic_analysis::program::isInterfaceReference(program, type)
             ? static_cast<llvm::Type*>(
                   LLVMValueLayouts::getBorrowedInterfaceType(ctx))
             : resolve(program, type);
}

llvm::Type* LLVMTypeResolver::resolve(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  if (auto found = programTypeCache.find(id); found != programTypeCache.end()) {
    return found->second;
  }
  llvm::Type* result = nullptr;
  using semantic_analysis::program::TypeKind;
  if (type.kind == TypeKind::Void) {
    result = llvm::Type::getVoidTy(ctx);
  } else if (type.kind == TypeKind::Nominal) {
    if (semantic_analysis::program::isClassValue(program, id)) {
      std::vector<llvm::Type*> fields;
      for (auto member : nominalMembers(program, type)) {
        const auto& field = program.declarations().getDefinedRecord(member);
        if (field.getKind() == sun::semantic_analysis::DeclarationKind::Field) {
          fields.push_back(resolveStorage(program, field.getType()));
        }
      }
      auto* storage = sun::abi::AggregateLayout::build(
          ctx, fields, type.packed, type.alignment.value_or(0));
      programTypeCache.emplace(id, storage);
      return storage;
    }
    if (semantic_analysis::program::isInterfaceValue(program, id)) {
      result = LLVMValueLayouts::getOwnedInterfaceType(ctx);
      programTypeCache.emplace(id, result);
      return result;
    }
    const auto& enumeration =
        program.declarations()
            .getDefinedRecord<sun::semantic_analysis::EnumDeclarationRecord>(
                type.declaration);
    if (semantic_analysis::program::hasEnumPayload(program, id)) {
      if (!dataLayout) {
        sun::support::logAndThrowError(
            "Payload enum lowering requires the target data layout");
      }
      std::vector<std::vector<llvm::Type*>> payloads;
      for (auto member : nominalMembers(program, type)) {
        std::vector<llvm::Type*> fields;
        for (auto payload :
             program.declarations()
                 .getDefinedRecord<
                     sun::semantic_analysis::VariantDeclarationRecord>(member)
                 .payloadTypes) {
          fields.push_back(resolveStorage(program, payload));
        }
        payloads.push_back(std::move(fields));
      }
      const auto layout =
          sun::abi::EnumLayout::build(ctx, *dataLayout, payloads);
      result = layout.storage;
      programEnumVariants.emplace(id, layout.variants);
    } else {
      result = resolve(program, enumeration.underlyingType);
    }
  } else if (type.kind == TypeKind::StaticPointer) {
    result = getStaticPtrType();
  } else if (type.kind == TypeKind::Lambda) {
    result = getClosureType();
  } else if (type.kind == TypeKind::Pointer ||
             type.kind == TypeKind::NullPointer ||
             type.kind == TypeKind::Function) {
    result = llvm::PointerType::getUnqual(ctx);
  } else if (type.kind == TypeKind::Reference) {
    const auto& referent = program.types().getTypeRecord(type.element);
    result =
        referent.kind == TypeKind::Array && referent.dimensions.empty()
            ? static_cast<llvm::Type*>(LLVMValueLayouts::getArrayViewType(ctx))
            : llvm::PointerType::getUnqual(ctx);
  } else if (type.kind == TypeKind::Array) {
    result = type.dimensions.empty() ? LLVMValueLayouts::getArrayViewType(ctx)
                                     : resolve(program, type.element);
    for (auto extent = type.dimensions.rbegin();
         extent != type.dimensions.rend(); ++extent) {
      result = llvm::ArrayType::get(result, *extent);
    }
  } else if (type.kind == TypeKind::Char) {
    result = llvm::Type::getInt32Ty(ctx);
  } else if (type.kind == TypeKind::Bool) {
    result = llvm::Type::getInt1Ty(ctx);
  } else if (type.kind == TypeKind::Float && type.bitWidth == 32) {
    result = llvm::Type::getFloatTy(ctx);
  } else if (type.kind == TypeKind::Float && type.bitWidth == 64) {
    result = llvm::Type::getDoubleTy(ctx);
  } else if (type.kind == TypeKind::Integer &&
             (type.bitWidth == 8 || type.bitWidth == 16 ||
              type.bitWidth == 32 || type.bitWidth == 64)) {
    result = llvm::IntegerType::get(ctx, type.bitWidth);
  } else {
    sun::support::logAndThrowError(
        "Unsupported published type in scalar LLVM lowering");
  }
  programTypeCache.emplace(id, result);
  return result;
}

unsigned LLVMTypeResolver::semanticFieldIndex(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::DeclarationId field) {
  const auto& declaration = program.declarations().getDefinedRecord(field);
  const auto& owner =
      program.declarations().getDefinedRecord(declaration.owner);
  const auto& members =
      nominalMembers(program, program.types().getTypeRecord(owner.getType()));
  const auto found = std::find(members.begin(), members.end(), field);
  if (found == members.end()) {
    sun::support::logAndThrowError(
        "Selected class field is absent from its owner");
  }
  return static_cast<unsigned>(found - members.begin());
}

llvm::StructType* LLVMTypeResolver::getEnumVariantStruct(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::DeclarationId variant) {
  const auto& declaration =
      program.declarations()
          .getDefinedRecord<sun::semantic_analysis::VariantDeclarationRecord>(
              variant);
  resolve(program, declaration.type);
  const auto& members = program.types().getTypeRecord(declaration.type).members;
  const auto position = std::find(members.begin(), members.end(), variant);
  if (position == members.end()) {
    sun::support::logAndThrowError("Enum variant is absent from its owner");
  }
  return programEnumVariants.at(declaration.type)
      .at(position - members.begin());
}

unsigned LLVMTypeResolver::enumPayloadFieldIndex(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::DeclarationId variant, size_t index) {
  const auto& declaration =
      program.declarations()
          .getDefinedRecord<sun::semantic_analysis::VariantDeclarationRecord>(
              variant);
  return getEnumVariantStruct(program, variant)->getNumElements() -
         declaration.payloadTypes.size() + index;
}

llvm::FunctionType* LLVMTypeResolver::resolveDirectFunctionSignature(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::TypeId id) {
  const auto& signature = program.types().getTypeRecord(id);
  if (signature.kind != semantic_analysis::program::TypeKind::Function &&
      signature.kind != semantic_analysis::program::TypeKind::Lambda) {
    sun::support::logAndThrowError(
        "Unsupported published scalar function signature");
  }
  std::vector<llvm::Type*> parameters;
  if (signature.receiver ||
      signature.kind == semantic_analysis::program::TypeKind::Lambda) {
    parameters.push_back(llvm::PointerType::getUnqual(ctx));
  }
  for (auto parameter : signature.parameters) {
    parameters.push_back(resolve(program, parameter));
  }
  const auto& result = program.types().getTypeRecord(signature.result);
  auto* returnType =
      result.kind == semantic_analysis::program::TypeKind::Reference &&
              semantic_analysis::program::isInterfaceValue(program,
                                                           result.element)
          ? static_cast<llvm::Type*>(
                LLVMValueLayouts::getBorrowedInterfaceType(ctx))
          : resolve(program, signature.result);
  return sun::abi::CallDescriptor::sun(returnType, parameters).signature;
}
}  // namespace sun::codegen
