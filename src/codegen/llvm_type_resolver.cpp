// llvm_type_resolver.cpp — Implementation of sun::types::Type to
// llvm::Type resolution

#include "codegen/llvm_type_resolver.h"

#include "abi/lowering_descriptors.h"
#include "codegen/llvm_value_layouts.h"
#include "llvm/IR/DerivedTypes.h"

using sun::types::ClassType;
using sun::types::EnumType;
using sun::types::LambdaType;

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

// -----------------------------------------------------------------------------
// Closure type management
// -----------------------------------------------------------------------------

StructType* LLVMTypeResolver::getClosureType() {
  if (!closureType) {
    closureType = StructType::getTypeByName(ctx, builtin::Closure);
    if (!closureType) {
      closureType = StructType::create(
          ctx, {PointerType::getUnqual(ctx), PointerType::getUnqual(ctx)},
          builtin::Closure);
    }
  }
  return closureType;
}

StructType* LLVMTypeResolver::getStaticPtrType() {
  if (!staticPtrType) {
    staticPtrType = StructType::getTypeByName(ctx, builtin::StaticPtr);
    if (!staticPtrType) {
      staticPtrType = StructType::create(
          ctx, {PointerType::getUnqual(ctx), Type::getInt64Ty(ctx)},
          builtin::StaticPtr);
    }
  }
  return staticPtrType;
}

// -----------------------------------------------------------------------------
// Payload enum layout
// -----------------------------------------------------------------------------

llvm::Type* LLVMTypeResolver::resolveStorage(const TypePtr& type) {
  if (type && type->isReference() &&
      sun::types::unwrapRef(type)->isInterface()) {
    return LLVMValueLayouts::getBorrowedInterfaceType(ctx);
  }
  return resolve(type);
}

StructType* LLVMTypeResolver::getClassStorageType(const ClassType& type) {
  if (auto found = typeCache.find(&type); found != typeCache.end()) {
    return cast<StructType>(found->second);
  }
  std::vector<llvm::Type*> fields;
  for (const auto& field : type.getFields()) {
    fields.push_back(resolveStorage(field.type));
  }
  auto* result = sun::abi::AggregateLayout::build(ctx, fields, type.isPacked(),
                                                  type.getAlignment());
  typeCache[&type] = result;
  return result;
}

llvm::Type* LLVMTypeResolver::getArrayStorageType(
    const sun::types::ArrayType& type) {
  if (type.isUnsized()) {
    return nullptr;
  }
  if (auto found = typeCache.find(&type); found != typeCache.end()) {
    return found->second;
  }
  auto* result = resolve(type.getElementType());
  const auto& dimensions = type.getDimensions();
  for (auto it = dimensions.rbegin(); it != dimensions.rend(); ++it) {
    result = llvm::ArrayType::get(result, *it);
  }
  typeCache[&type] = result;
  return result;
}

StructType* LLVMTypeResolver::getEnumStorageType(const EnumType& enumType) {
  if (auto found = typeCache.find(&enumType); found != typeCache.end()) {
    return cast<StructType>(found->second);
  }
  if (!dataLayout) {
    sun::support::logAndThrowError(
        "payload enum '" + enumType.getDisplayName() +
        "' layout requires a module DataLayout (compiler bug)");
  }

  std::vector<std::vector<llvm::Type*>> payloads;
  for (const auto& variant : enumType.getVariants()) {
    std::vector<llvm::Type*> fields;
    for (const auto& type : variant.payloadTypes) {
      fields.push_back(resolveStorage(type));
    }
    payloads.push_back(std::move(fields));
  }
  const auto descriptor =
      sun::abi::EnumLayout::build(ctx, *dataLayout, payloads);
  auto& variants = enumVariants[&enumType];
  for (size_t i = 0; i < payloads.size(); ++i) {
    variants.emplace(enumType.getVariants()[i].name, descriptor.variants[i]);
  }
  typeCache[&enumType] = descriptor.storage;
  return descriptor.storage;
}

StructType* LLVMTypeResolver::getEnumVariantStruct(
    const EnumType& enumType, const std::string& variantName) {
  getEnumStorageType(enumType);
  const auto& variants = enumVariants.at(&enumType);
  const auto found = variants.find(variantName);
  assert(found != variants.end() &&
         "variant struct requested for unknown variant");
  return found->second;
}

// -----------------------------------------------------------------------------
// Type resolution
// -----------------------------------------------------------------------------

llvm::Type* LLVMTypeResolver::resolve(const sun::types::TypePtr& type) {
  if (!type) {
    return nullptr;
  }
  return resolve(*type);
}

llvm::Type* LLVMTypeResolver::resolve(const sun::types::Type& type) {
  // Check cache first
  const auto* typePtr = &type;
  auto cacheIt = typeCache.find(typePtr);
  if (cacheIt != typeCache.end()) {
    return cacheIt->second;
  }

  llvm::Type* result = nullptr;

  switch (type.getKind()) {
    case sun::types::Type::Kind::Void:
      result = Type::getVoidTy(ctx);
      break;
    case sun::types::Type::Kind::Bool:
      result = Type::getInt1Ty(ctx);
      break;
    case sun::types::Type::Kind::Int8:
    case sun::types::Type::Kind::UInt8:
      result = Type::getInt8Ty(ctx);
      break;
    case sun::types::Type::Kind::Int16:
    case sun::types::Type::Kind::UInt16:
      result = Type::getInt16Ty(ctx);
      break;
    case sun::types::Type::Kind::Int32:
    case sun::types::Type::Kind::UInt32:
    case sun::types::Type::Kind::Char:
      result = Type::getInt32Ty(ctx);
      break;
    case sun::types::Type::Kind::Int64:
    case sun::types::Type::Kind::UInt64:
      result = Type::getInt64Ty(ctx);
      break;
    case sun::types::Type::Kind::Float32:
      result = Type::getFloatTy(ctx);
      break;
    case sun::types::Type::Kind::Float64:
      result = Type::getDoubleTy(ctx);
      break;

    case sun::types::Type::Kind::Function: {
      // Named function type: stored as a direct function pointer
      result = PointerType::getUnqual(ctx);
      break;
    }

    case sun::types::Type::Kind::Lambda: {
      // Lambda type: stored as a closure struct { ptr, ptr }
      result = getClosureType();
      break;
    }

    case sun::types::Type::Kind::RawPointer: {
      // Raw pointer is stored as a regular pointer
      result = PointerType::getUnqual(ctx);
      break;
    }

    case sun::types::Type::Kind::StaticPointer: {
      // Static pointer is a fat pointer struct { ptr data, i64 length }
      // Use shared type for LLVM type equality across module
      result = getStaticPtrType();
      break;
    }

    case sun::types::Type::Kind::Reference: {
      // A reference is the referent's address; a `ref array<T>` to an
      // unsized array is the view struct itself
      const auto& reference =
          static_cast<const sun::types::ReferenceType&>(type);
      if (reference.isUnsizedArrayRef()) {
        result = LLVMValueLayouts::getArrayViewType(ctx);
      } else {
        result = PointerType::getUnqual(ctx);
      }
      break;
    }

    case sun::types::Type::Kind::Class: {
      result = getClassStorageType(static_cast<const ClassType&>(type));
      break;
    }

    case sun::types::Type::Kind::Interface: {
      // Owned interfaces include concrete storage, dispatch, and cleanup.
      result = LLVMValueLayouts::getOwnedInterfaceType(ctx);
      break;
    }

    case sun::types::Type::Kind::Enum: {
      // Payload-free enums use their integer type; payload enums are tagged
      // unions
      const auto& enumType = static_cast<const EnumType&>(type);
      if (enumType.hasPayload()) {
        result = getEnumStorageType(enumType);
      } else {
        result = resolve(enumType.getUnderlyingType());
      }
      break;
    }

    case sun::types::Type::Kind::NullPointer: {
      // Null pointer literal resolves to opaque pointer
      result = PointerType::getUnqual(ctx);
      break;
    }

    case sun::types::Type::Kind::Array: {
      const auto& array = static_cast<const sun::types::ArrayType&>(type);
      result = array.isUnsized() ? LLVMValueLayouts::getArrayViewType(ctx)
                                 : getArrayStorageType(array);
      break;
    }

    case sun::types::Type::Kind::Slice: {
      // Slice type: { i64 start, i64 end }
      result = LLVMValueLayouts::getSliceType(ctx);
      break;
    }

    case sun::types::Type::Kind::TypeParameter: {
      // Type parameters should be substituted before codegen
      // This is an error condition - return nullptr
      result = nullptr;
      break;
    }

    case sun::types::Type::Kind::Module: {
      // A module name is only ever the left side of `m.item`; it has no
      // runtime value
      result = nullptr;
      break;
    }
  }

  // Cache the result
  if (result) {
    typeCache[typePtr] = result;
  }

  return result;
}

// -----------------------------------------------------------------------------
// Function type helpers
// -----------------------------------------------------------------------------

llvm::Type* LLVMTypeResolver::resolveReturnType(
    const sun::types::FunctionType& funcType) {
  const auto& retType = funcType.getReturnType();
  return resolveForReturn(retType);
}

std::vector<llvm::Type*> LLVMTypeResolver::resolveParamTypes(
    const sun::types::FunctionType& funcType) {
  std::vector<llvm::Type*> result;
  for (const auto& param : funcType.getParamTypes()) {
    result.push_back(resolve(param));
  }
  return result;
}

llvm::FunctionType* LLVMTypeResolver::resolveFunctionSignature(
    const sun::types::FunctionType& funcType) {
  return sun::abi::CallDescriptor::sun(resolveReturnType(funcType),
                                       resolveParamTypes(funcType), true)
      .signature;
}

llvm::FunctionType* LLVMTypeResolver::resolveDirectFunctionSignature(
    const sun::types::FunctionType& funcType) {
  return sun::abi::CallDescriptor::sun(resolveReturnType(funcType),
                                       resolveParamTypes(funcType))
      .signature;
}

// -----------------------------------------------------------------------------
// Lambda type helpers
// -----------------------------------------------------------------------------

llvm::Type* LLVMTypeResolver::resolveReturnType(const LambdaType& lambdaType) {
  const auto& retType = lambdaType.getReturnType();
  return resolveForReturn(retType);
}

std::vector<llvm::Type*> LLVMTypeResolver::resolveParamTypes(
    const LambdaType& lambdaType) {
  std::vector<llvm::Type*> result;
  for (const auto& param : lambdaType.getParamTypes()) {
    result.push_back(resolve(param));
  }
  return result;
}

llvm::FunctionType* LLVMTypeResolver::resolveLambdaSignature(
    const LambdaType& lambdaType) {
  return sun::abi::CallDescriptor::sun(resolveReturnType(lambdaType),
                                       resolveParamTypes(lambdaType), true)
      .signature;
}

// -----------------------------------------------------------------------------
// Return type resolution (for function return values)
// -----------------------------------------------------------------------------

llvm::Type* LLVMTypeResolver::resolveForReturn(
    const sun::types::TypePtr& type) {
  if (!type) {
    return nullptr;
  }
  return resolveForReturn(*type);
}

llvm::Type* LLVMTypeResolver::resolveForReturn(const sun::types::Type& type) {
  // Return an interface borrow as a view value; its storage belongs to the
  // caller, so a view created during an upcast never escapes a callee frame.
  if (auto* reference = dynamic_cast<const sun::types::ReferenceType*>(&type)) {
    if (reference->getReferencedType()->isInterface()) {
      return LLVMValueLayouts::getBorrowedInterfaceType(ctx);
    }
  }
  return resolve(type);
}

}  // namespace sun::codegen
