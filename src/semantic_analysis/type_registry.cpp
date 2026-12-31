/** @file Registers canonical type contracts and provides frontend views. */
#include "semantic_analysis/type_registry.h"

#include <llvm/ADT/Hashing.h>

#include "semantic_analysis/declarations/lifetime_kind.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type_factory.h"

/** Resolves declaration identities and structural language types. */
namespace sun::semantic_analysis {
using namespace program;

/** Hashing and identity checks used by canonical type storage. */
namespace {
/** Hash structural inputs for lookup, excluding display and persistent data.
 * For example, aliases of i32 share a bucket. Type local ID indices narrow
 * the search; full equality also checks their program identities.
 * @param record Type description whose equality fields select a bucket.
 * @return Process-local lookup hash, never an artifact identity.
 */
size_t hashTypeDescription(const TypeRecord& record) {
  auto hash = llvm::hash_combine(
      static_cast<unsigned>(record.kind), record.bitWidth, record.isSigned,
      record.hasRefEnvironment, record.declaration.index(),
      record.element.index(), record.receiver.index(), record.result.index(),
      record.isMutable, record.canThrow, record.requiresUnsafe,
      record.isCVariadic, record.dimensions.size(), record.parameters.size());
  for (auto dimension : record.dimensions) {
    hash = llvm::hash_combine(hash, dimension);
  }
  for (auto parameter : record.parameters) {
    hash = llvm::hash_combine(hash, parameter.index());
  }
  return hash;
}

/** Recognize an allocated local ID without changing publication diagnostics. */
bool isLocalType(TypeId id, ProgramId program, size_t size) {
  return id && id.index() <= size && id == TypeId(program, id.index());
}
}  // namespace

program::TypeId TypeRegistry::internFrontendType(
    const sun::types::TypePtr& resolved) {
  program::TypeRecord record;
  if (!resolved) {
    support::logAndThrowError(
        "Missing resolved type during declaration preparation");
  }
  if (resolved->isClass() || resolved->isInterface() || resolved->isEnum()) {
    const auto& nominal =
        static_cast<const sun::types::NominalType&>(*resolved);
    record.kind = program::TypeKind::Nominal;
    record.declaration = nominal.getDeclarationId();
    if (const auto existing = findType(record)) {
      return existing;
    }
    if (resolved->isClass()) {
      const auto& selected =
          static_cast<const sun::types::ClassType&>(*resolved);
      record.name = selected.getDisplayName();
      record.packed = selected.isPacked();
      if (selected.getAlignment()) {
        record.alignment = selected.getAlignment();
      }
    } else if (resolved->isInterface()) {
      const auto& selected =
          static_cast<const sun::types::InterfaceType&>(*resolved);
      record.name = selected.toDisplayString();
      if (selected.getParent()) {
        record.interfaces.push_back(internFrontendType(selected.getParent()));
      }
      for (const auto& method : selected.getMethods()) {
        if (!method.isGeneric()) {
          record.members.push_back(method.declarationId);
        }
      }
    } else {
      const auto& selected =
          static_cast<const sun::types::EnumType&>(*resolved);
      record.name = selected.getDisplayName();
      for (const auto& variant : selected.getVariants()) {
        record.members.push_back(variant.declarationId);
      }
    }
    return internType(record);
  }
  if (resolved->isNullPointer()) {
    record.kind = program::TypeKind::NullPointer;
    return internType(record);
  }
  if (resolved->isStaticPointer()) {
    record.kind = program::TypeKind::StaticPointer;
    record.element = internFrontendType(
        static_cast<const sun::types::StaticPointerType&>(*resolved)
            .getPointeeType());
    return internType(record);
  }
  if (resolved->isRawPointer()) {
    record.kind = program::TypeKind::Pointer;
    record.element = internFrontendType(
        static_cast<const sun::types::RawPointerType&>(*resolved)
            .getPointeeType());
    return internType(record);
  }
  if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    record.kind = program::TypeKind::Reference;
    record.element = internFrontendType(reference.getReferencedType());
    record.isMutable = reference.isMutable();
  } else if (resolved->isArray()) {
    const auto& array = static_cast<const sun::types::ArrayType&>(*resolved);
    record.kind = program::TypeKind::Array;
    record.element = internFrontendType(array.getElementType());
    record.dimensions.assign(array.getDimensions().begin(),
                             array.getDimensions().end());
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    record.kind = program::TypeKind::Lambda;
    record.result = internFrontendType(lambda.getReturnType());
    for (const auto& parameter : lambda.getParamTypes()) {
      record.parameters.push_back(internFrontendType(parameter));
    }
    record.canThrow = lambda.canThrow();
    record.requiresUnsafe = lambda.requiresUnsafe();
    record.hasRefEnvironment = lambda.hasRefCaptures();
  } else if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    record.kind = program::TypeKind::Function;
    record.result = internFrontendType(function.getReturnType());
    for (const auto& parameter : function.getParamTypes()) {
      record.parameters.push_back(internFrontendType(parameter));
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
    support::logAndThrowError("Unsupported resolved type: " +
                              resolved->toString());
  }
  return internType(record);
}

bool TypeRegistry::contains(TypeId id) const {
  const auto index = id.checkedIndex(programId_, records_.size());
  return retained_.empty() || retained_[index];
}

const TypeRecord& TypeRegistry::getTypeRecord(TypeId id,
                                              RecordState requiredState) const {
  const auto state = getTypeState(id);
  if (requiredState != RecordState::Reserved &&
      requiredState != RecordState::Complete) {
    support::logAndThrowError("Invalid type read state requirement");
  }
  if (requiredState == RecordState::Complete &&
      state != RecordState::Complete) {
    support::logAndThrowError("Semantic type is incomplete or failed");
  }
  return records_[id.index() - 1];
}

RecordState TypeRegistry::getTypeState(TypeId id) const {
  if (!contains(id)) {
    support::logAndThrowError("Type is not part of this semantic unit");
  }
  return states_[id.index() - 1];
}

TypeId TypeRegistry::reserveType() {
  records_.emplace_back();
  states_.push_back(RecordState::Reserved);
  typeDependents_.emplace_back();
  if (!retained_.empty()) {
    retained_.push_back(true);
  }
  return TypeId(programId_, records_.size());
}

TypeId TypeRegistry::findType(const TypeRecord& record) const {
  if (record.kind == TypeKind::Nominal) {
    const auto found = nominalTypeIds_.find(record.declaration);
    if (found == nominalTypeIds_.end() || !contains(found->second)) {
      return {};
    }
    return found->second;
  }
  const auto found = structuralTypeIds_.find(hashTypeDescription(record));
  if (found == structuralTypeIds_.end()) {
    return {};
  }
  for (auto id : found->second) {
    if (contains(id) && records_[id.index() - 1] == record) {
      return id;
    }
  }
  return {};
}

TypeId TypeRegistry::internType(const TypeRecord& record) {
  if (const auto id = findType(record)) {
    if (record.kind == TypeKind::Nominal && !(getTypeRecord(id) == record)) {
      support::logAndThrowError("Conflicting nominal type descriptions");
    }
    return id;
  }
  const auto id = reserveType();
  completeType(id, record);
  return id;
}

void TypeRegistry::completeType(TypeId id, const TypeRecord& record) {
  if (getTypeState(id) != RecordState::Reserved) {
    support::logAndThrowError("Semantic record is not reserved");
  }
  if (findType(record)) {
    support::logAndThrowError("Type already completed; use internType");
  }
  auto description = record;
  description.persistentId.reset();
  auto inputs = description.parameters;
  inputs.push_back(description.receiver);
  inputs.push_back(description.element);
  inputs.push_back(description.result);
  for (auto input : inputs) {
    if (isLocalType(input, programId_, size())) {
      typeDependents_[input.index() - 1].push_back(id);
    }
  }
  records_[id.index() - 1] = std::move(description);
  states_[id.index() - 1] = RecordState::Complete;
  if (record.kind == TypeKind::Nominal) {
    nominalTypeIds_.insert_or_assign(record.declaration, id);
  } else {
    structuralTypeIds_[hashTypeDescription(record)].push_back(id);
  }
  refreshPersistentId(id);
}

void TypeRegistry::failType(TypeId id) {
  if (getTypeState(id) != RecordState::Reserved) {
    support::logAndThrowError("Semantic record is not reserved");
  }
  states_[id.index() - 1] = RecordState::Failed;
}

void TypeRegistry::refreshPersistentId(TypeId id) {
  getTypeState(id);
  if (records_[id.index() - 1].persistentId) {
    return;
  }
  std::vector<TypeId> pending{id};
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.pop_back();
    auto& stored = records_[current.index() - 1].persistentId;
    if (stored) {
      continue;
    }
    auto value = derivePersistentId(current);
    if (!value) {
      continue;
    }
    stored = std::move(value);
    const auto& dependents = typeDependents_[current.index() - 1];
    pending.insert(pending.end(), dependents.begin(), dependents.end());
  }
}

std::shared_ptr<TypeRegistry> TypeRegistry::copyRecords(
    DeclarationRegistry& declarations) const {
  auto copy = std::make_shared<TypeRegistry>(declarations, programId_);
  copy->records_ = records_;
  copy->states_ = states_;
  copy->retained_ = retained_;
  copy->typeDependents_ = typeDependents_;
  copy->structuralTypeIds_ = structuralTypeIds_;
  copy->nominalTypeIds_ = nominalTypeIds_;
  return copy;
}

std::optional<PersistentTypeId> TypeRegistry::derivePersistentId(
    TypeId id) const {
  if (getTypeState(id) != RecordState::Complete) {
    return {};
  }
  const auto& record = getTypeRecord(id);
  /** Read an input identity only after its local type is complete. */
  const auto getInputPersistentId =
      [&](TypeId child) -> std::optional<PersistentTypeId> {
    if (!isLocalType(child, programId_, size()) ||
        getTypeState(child) != RecordState::Complete) {
      return {};
    }
    return getTypeRecord(child).persistentId;
  };
  switch (record.kind) {
    case TypeKind::Void:
      return PersistentTypeId::primitive("void");
    case TypeKind::Bool:
      return PersistentTypeId::primitive("bool");
    case TypeKind::Char:
      return PersistentTypeId::primitive("char");
    case TypeKind::Slice:
      return PersistentTypeId::primitive("slice");
    case TypeKind::NullPointer:
      return PersistentTypeId::primitive("null");
    case TypeKind::Integer:
      if (record.bitWidth != 8 && record.bitWidth != 16 &&
          record.bitWidth != 32 && record.bitWidth != 64) {
        return {};
      }
      return PersistentTypeId::primitive(
          std::string(record.isSigned ? "i" : "u") +
          std::to_string(record.bitWidth));
    case TypeKind::Float:
      if (record.bitWidth != 32 && record.bitWidth != 64) {
        return {};
      }
      return PersistentTypeId::primitive("f" + std::to_string(record.bitWidth));
    case TypeKind::Nominal:
      if (declarations_.contains(record.declaration)) {
        const auto& key = declarations_.getPersistentId(record.declaration);
        if (key) {
          return PersistentTypeId::nominal(*key);
        }
      }
      return {};
    case TypeKind::Reference:
    case TypeKind::Pointer:
    case TypeKind::StaticPointer:
    case TypeKind::Array: {
      auto element = getInputPersistentId(record.element);
      if (!element) {
        return {};
      }
      if (record.kind == TypeKind::Reference) {
        return PersistentTypeId::reference(*element, record.isMutable);
      }
      if (record.kind == TypeKind::Array) {
        return PersistentTypeId::array(*element, record.dimensions);
      }
      return PersistentTypeId::pointer(*element,
                                       record.kind == TypeKind::StaticPointer);
    }
    case TypeKind::Function:
    case TypeKind::Lambda: {
      auto result = getInputPersistentId(record.result);
      if (!result) {
        return {};
      }
      std::vector<PersistentTypeId> parameters;
      for (size_t i = 0; i < record.getCallOperandCount(); ++i) {
        auto value = getInputPersistentId(record.getCallOperandType(i));
        if (!value) {
          return {};
        }
        parameters.push_back(*value);
      }
      return PersistentTypeId::function(
          *result, parameters, record.canThrow, record.kind == TypeKind::Lambda,
          record.hasRefEnvironment, record.requiresUnsafe, record.isCVariadic);
    }
    case TypeKind::Module:
    case TypeKind::TypeParameter:
      return {};
  }
  return {};
}

sun::types::TypePtr TypeRegistry::getFrontendType(
    program::TypeId id, const LifetimeContract& lifetimes) {
  using namespace sun::types;
  using program::TypeKind;
  const auto& type = getTypeRecord(id);
  /** Restore a source lifetime spelling from its semantic identity. */
  const auto lifetimeName = [&](const LifetimeUse& use) -> std::string {
    switch (use.kind) {
      case LifetimeKind::Elided:
        return {};
      case LifetimeKind::Anonymous:
        return "_";
      case LifetimeKind::Static:
        return "static";
      case LifetimeKind::Receiver:
        return "this";
      case LifetimeKind::Parameter:
        return declarations_.getDeclarationRecord(use.parameter).name;
    }
    sun::support::logAndThrowError("Unknown canonical lifetime");
  };
  switch (type.kind) {
    case TypeKind::Void:
      return Types::Void();
    case TypeKind::Bool:
      return Types::Bool();
    case TypeKind::Char:
      return Types::Char();
    case TypeKind::Slice:
      return Types::Slice();
    case TypeKind::NullPointer:
      return Types::NullPointer();
    case TypeKind::Integer:
      return Types::fromString(std::string(type.isSigned ? "i" : "u") +
                               std::to_string(type.bitWidth));
    case TypeKind::Float:
      return Types::fromString("f" + std::to_string(type.bitWidth));
    case TypeKind::Nominal:
      switch (declarations_.getSourceKind(type.declaration)) {
        case DeclarationKind::Class:
          return getClass(type.declaration);
        case DeclarationKind::Interface:
          return getInterface(type.declaration);
        case DeclarationKind::Enum:
          return getEnum(type.declaration);
        default:
          sun::support::logAndThrowError("Unexpected nominal declaration");
      }
    case TypeKind::Reference: {
      auto result = std::make_shared<ReferenceType>(
          getFrontendType(type.element), type.isMutable);
      result->setLifetimeName(lifetimeName(lifetimes.lifetime));
      std::vector<std::string> arguments;
      for (const auto& lifetime : lifetimes.arguments) {
        arguments.push_back(lifetimeName(lifetime));
      }
      result->setClassLifetimeArgs(std::move(arguments));
      return result;
    }
    case TypeKind::Pointer:
      return Types::RawPointer(getFrontendType(type.element));
    case TypeKind::StaticPointer:
      return Types::StaticPointer(getFrontendType(type.element));
    case TypeKind::Array:
      return Types::Array(getFrontendType(type.element),
                          {type.dimensions.begin(), type.dimensions.end()});
    case TypeKind::Function:
    case TypeKind::Lambda: {
      std::vector<TypePtr> parameters;
      for (size_t i = 0; i < type.parameters.size(); ++i) {
        parameters.push_back(
            getFrontendType(type.parameters[i], i < lifetimes.parameters.size()
                                                    ? lifetimes.parameters[i]
                                                    : LifetimeContract{}));
      }
      auto result = getFrontendType(
          type.result, lifetimes.results.empty() ? LifetimeContract{}
                                                 : lifetimes.results.front());
      if (type.kind == TypeKind::Function) {
        return Types::Function(result, parameters, type.canThrow,
                               type.requiresUnsafe);
      }
      auto lambda = std::make_shared<LambdaType>(
          result, parameters, type.canThrow, type.requiresUnsafe);
      lambda->setHasRefCaptures(type.hasRefEnvironment);
      lambda->setLifetimeName(lifetimeName(lifetimes.lifetime));
      return lambda;
    }
    case TypeKind::Module:
      return Types::Module(type.name);
    case TypeKind::TypeParameter:
      return Types::TypeParameter(type.name, {}, type.declaration,
                                  declarations_.getSessionIdentity());
  }
  sun::support::logAndThrowError("Unknown canonical type");
}
}  // namespace sun::semantic_analysis
