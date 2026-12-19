/** @file Constructs owned semantic types and lifetime descriptions during
 * analysis. */

#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_contract.h"
#include "semantic_analysis/program/declarations/lifetime_kind.h"
#include "semantic_analysis/program/declarations/lifetime_use.h"
#include "semantic_analysis/program/declarations/scoped_declaration_record.h"
#include "semantic_analysis/program/declarations/specialization.h"
#include "semantic_analysis/program/declarations/variant_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/reference_type.h"
#include "types/type.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis::program {

program::TypeId SemanticUnitBuilder::type(const sun::types::TypePtr& resolved) {
  program::TypeRecord record;
  if (!resolved) {
    support::logAndThrowError("Missing resolved type in semantic output");
  }
  if (resolved->isInterface()) {
    const auto& selected =
        static_cast<const sun::types::InterfaceType&>(*resolved);
    const auto local = selected.getDeclarationId();
    if (auto found = construction_.interfaces.find(local);
        found != construction_.interfaces.end()) {
      ensureImportedDeclaration(local);
      return found->second;
    }
    const auto id = this->reserveType();
    construction_.interfaces.emplace(local, id);
    construction_.interfaceTypes.insert(id.index());
    record.kind = program::TypeKind::Nominal;
    record.name = selected.toDisplayString();
    if (selected.getParent()) {
      record.interfaces.push_back(type(selected.getParent()));
    }
    record.declaration =
        reserveSemanticDeclaration(selected.getDeclarationId());
    for (const auto& method : selected.getMethods()) {
      if (!method.isGeneric()) {
        record.members.push_back(
            reserveSemanticDeclaration(method.declarationId));
      }
    }
    this->complete(id, record);
    ensureImportedDeclaration(local);
    return id;
  }
  if (resolved->isClass()) {
    const auto& selected = static_cast<const sun::types::ClassType&>(*resolved);
    const auto local = selected.getDeclarationId();
    if (auto found = construction_.classes.find(local);
        found != construction_.classes.end()) {
      ensureImportedDeclaration(local);
      return found->second;
    }
    const auto id = this->reserveType();
    construction_.classes.emplace(local, id);
    record.kind = program::TypeKind::Nominal;
    record.name = selected.getDisplayName();
    record.declaration = reserveSemanticDeclaration(local);
    record.packed = selected.isPacked();
    if (selected.getAlignment()) {
      record.alignment = selected.getAlignment();
    }
    this->complete(id, record);
    ensureImportedDeclaration(local);
    return id;
  }
  if (resolved->isEnum()) {
    const auto& enumeration =
        static_cast<const sun::types::EnumType&>(*resolved);
    const auto localId = enumeration.getDeclarationId();
    if (auto found = construction_.enums.find(localId);
        found != construction_.enums.end()) {
      ensureImportedDeclaration(localId);
      return found->second;
    }
    const auto id = reserveSemanticDeclaration(localId);
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    record.kind = program::TypeKind::Nominal;
    record.name = enumeration.getDisplayName();
    record.declaration = id;
    for (const auto& variant : enumeration.getVariants()) {
      record.members.push_back(
          reserveSemanticDeclaration(variant.declarationId));
    }
    const auto selected = this->internType(record);
    construction_.enums.emplace(localId, selected);
    if (!enumeration.hasPayload()) {
      this->setEnumRepresentation(selected,
                                  type(enumeration.getUnderlyingType()));
    }
    ensureImportedDeclaration(localId);
    return selected;
  }
  if (resolved->isNullPointer()) {
    record.kind = program::TypeKind::NullPointer;
    return this->internType(record);
  }
  if (resolved->isStaticPointer()) {
    record.kind = program::TypeKind::StaticPointer;
    record.element =
        type(static_cast<const sun::types::StaticPointerType&>(*resolved)
                 .getPointeeType());
    return this->internType(record);
  }
  if (resolved->isRawPointer()) {
    record.kind = program::TypeKind::Pointer;
    record.element =
        type(static_cast<const sun::types::RawPointerType&>(*resolved)
                 .getPointeeType());
    return this->internType(record);
  }
  if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    record.kind = program::TypeKind::Reference;
    record.element = type(reference.getReferencedType());
    record.isMutable = reference.isMutable();
  } else if (resolved->isArray()) {
    const auto& array = static_cast<const sun::types::ArrayType&>(*resolved);
    record.kind = program::TypeKind::Array;
    record.element = type(array.getElementType());
    record.dimensions.assign(array.getDimensions().begin(),
                             array.getDimensions().end());
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    record.kind = program::TypeKind::Lambda;
    record.result = type(lambda.getReturnType());
    for (const auto& parameter : lambda.getParamTypes()) {
      record.parameters.push_back(type(parameter));
    }
    record.canThrow = lambda.canThrow();
    record.requiresUnsafe = lambda.requiresUnsafe();
    record.hasRefEnvironment = lambda.hasRefCaptures();
  } else if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    record.kind = program::TypeKind::Function;
    record.result = type(function.getReturnType());
    for (const auto& parameter : function.getParamTypes()) {
      record.parameters.push_back(type(parameter));
    }
    record.canThrow = function.canThrow();
    record.requiresUnsafe = function.requiresUnsafe();
  } else if (resolved->isIntegral()) {
    record.kind = program::TypeKind::Integer;
    record.name = resolved->toString();
    record.bitWidth = resolved->numericBitWidth();
    record.isSigned = !resolved->isUnsigned();
  } else if (resolved->isFloatingPoint()) {
    record.kind = program::TypeKind::Float;
    record.name = resolved->toString();
    record.bitWidth = resolved->numericBitWidth();
  } else if (resolved->isChar()) {
    record.kind = program::TypeKind::Char;
    record.name = "char";
  } else if (resolved->isBool()) {
    record.kind = program::TypeKind::Bool;
    record.name = "bool";
  } else if (!resolved->isVoid()) {
    support::logAndThrowError("Unsupported resolved semantic output type");
  }
  return this->internType(record);
}

void SemanticUnitBuilder::completeEnum(const sun::types::TypePtr& resolved) {
  const auto& enumeration = static_cast<const sun::types::EnumType&>(*resolved);
  const auto localId = enumeration.getDeclarationId();
  if (!construction_.completedEnums.insert(localId).second) {
    return;
  }
  const auto selected = type(resolved);
  const auto id = reserveSemanticDeclaration(localId);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(localId);
  const auto& identitySource =
      sourceContext().declarationRegistry().getSourceDeclaration(localId);
  this->setEnumRepresentation(selected, {});
  program::EnumDeclarationRecord definition;
  definition.name = identity.name;
  definition.type = selected;
  definition.underlyingType = type(enumeration.getUnderlyingType());
  if (!enumeration.hasPayload()) {
    this->setEnumRepresentation(selected, definition.underlyingType);
  }
  definition.owner = identity.owner ? reserveSemanticDeclaration(identity.owner)
                                    : DeclarationId{};
  definition.module = identity.module
                          ? reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
  definition.bundleHash = identity.bundleHash;
  const auto* syntax = identitySource.astNode;
  if (identitySource.specialization) {
    const auto& instance = *identitySource.specialization;
    syntax = sourceContext()
                 .declarationRegistry()
                 .getSourceDeclaration(instance.source)
                 .astNode;
    program::Specialization key;
    key.origin = reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(type(argument));
    }
    definition.specialization = key;
  }
  definition.origins = {origin(*syntax)};
  if (identitySource.specialization) {
    definition.origins.front().instance = id;
  }
  this->defineDeclaration(id, definition);
  for (const auto& variant : enumeration.getVariants()) {
    program::VariantDeclarationRecord member;
    member.name = variant.name;
    member.type = selected;
    member.owner = id;
    member.module = definition.module;
    member.origins = definition.origins;
    member.variantTag = variant.value;
    for (const auto& payload : variant.payloadTypes) {
      member.payloadTypes.push_back(type(payload));
    }
    this->defineDeclaration(reserveSemanticDeclaration(variant.declarationId),
                            member);
  }
}

program::LifetimeUse SemanticUnitBuilder::lifetimeUse(
    const std::string& name,
    const program::ScopedDeclarationRecord& owner) const {
  program::LifetimeUse use;
  if (name.empty()) {
    return use;
  }
  if (name == "_") {
    use.kind = program::LifetimeKind::Anonymous;
    return use;
  }
  if (name == "static") {
    use.kind = program::LifetimeKind::Static;
    return use;
  }
  if (name == "this") {
    use.kind = program::LifetimeKind::Receiver;
    return use;
  }
  use.kind = program::LifetimeKind::Parameter;
  for (auto parameter : owner.lifetimeParameters) {
    if (this->getDeclaration(parameter)->name == name) {
      use.parameter = parameter;
      return use;
    }
  }
  if (auto scope = construction_.classLifetimeScopes.find(owner.owner.index());
      scope != construction_.classLifetimeScopes.end()) {
    for (auto parameter : scope->second) {
      if (this->getDeclaration(parameter)->name == name) {
        use.parameter = parameter;
        return use;
      }
    }
  }
  support::logAndThrowError("use of undeclared lifetime '" + name);
}

program::LifetimeContract SemanticUnitBuilder::lifetimeContract(
    const sun::types::TypePtr& resolved,
    const program::ScopedDeclarationRecord& owner) const {
  program::LifetimeContract contract;
  if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    for (const auto& parameter : function.getParamTypes()) {
      contract.parameters.push_back(lifetimeContract(parameter, owner));
    }
    contract.results.push_back(
        lifetimeContract(function.getReturnType(), owner));
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    contract.lifetime = lifetimeUse(lambda.getLifetimeName(), owner);
    for (const auto& parameter : lambda.getParamTypes()) {
      contract.parameters.push_back(lifetimeContract(parameter, owner));
    }
    contract.results.push_back(lifetimeContract(lambda.getReturnType(), owner));
  } else if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    contract.lifetime = lifetimeUse(reference.getLifetimeName(), owner);
    for (const auto& name : reference.getClassLifetimeArgs()) {
      contract.arguments.push_back(lifetimeUse(name, owner));
    }
  }
  return contract;
}

program::ConstantEvalResult SemanticUnitBuilder::constantResult(
    const constants::ConstantValue& value) {
  using program::ConstantEvalResultKind;
  program::ConstantEvalResult result;
  result.type = type(value.type);
  if (value.isArray()) {
    result.kind = ConstantEvalResultKind::Array;
    for (const auto& element : value.getElements()) {
      result.elements.push_back(constantResult(element));
    }
  } else if (value.isString()) {
    result.kind = ConstantEvalResultKind::String;
    result.text = value.getString();
  } else if (value.isFloat()) {
    result.kind = ConstantEvalResultKind::Float;
    result.bits = value.getFloat().bitcastToAPInt().getZExtValue();
  } else if (value.isInteger()) {
    result.kind = ConstantEvalResultKind::Integer;
    result.bits = value.getInteger().getZExtValue();
  } else {
    support::logAndThrowError("Unsupported semantic image constant");
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
