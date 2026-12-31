/** @file Value representation properties shared by semantic consumers. */
#pragma once

#include <algorithm>

#include "semantic_analysis/program/semantic_unit.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Return the completed members of a nominal type.
 * Class fields belong to the completed declaration because class identity can
 * be referenced before its storage shape resolves.
 * @param program Published declarations owning the type.
 * @param type Selected language type description.
 * @return Class fields, enum variants, or interface method slots in order.
 */
inline const std::vector<DeclarationId>& nominalMembers(
    const SemanticUnit& program, const TypeRecord& type) {
  if (type.kind == TypeKind::Nominal &&
      program.declarations().getDefinedRecord(type.declaration).getKind() ==
          DeclarationKind::Class) {
    return program.declarations()
        .getDefinedRecord<ClassDeclarationRecord>(type.declaration)
        .fields;
  }
  return type.members;
}

/** Report whether an enum has payload storage in addition to its tag.
 * For example, an enum with an i32 payload requires aggregate storage.
 * @param program Published declarations and types owning the identifier.
 * @param type Selected value type.
 * @return Whether at least one enum variant carries a payload.
 */
inline bool hasEnumPayload(const SemanticUnit& program, TypeId type) {
  const auto& record = program.types().getTypeRecord(type);
  return record.kind == TypeKind::Nominal &&
         program.declarations()
                 .getDefinedRecord(record.declaration)
                 .getKind() == DeclarationKind::Enum &&
         std::any_of(
             record.members.begin(), record.members.end(), [&](auto variant) {
               return !program.declarations()
                           .getDefinedRecord<VariantDeclarationRecord>(variant)
                           .payloadTypes.empty();
             });
}

/** Report whether a nominal value has class field storage.
 * @param program Published declarations and types owning the identifier.
 * @param type Selected value type.
 * @return Whether the value is a class instance.
 */
inline bool isClassValue(const SemanticUnit& program, TypeId type) {
  const auto& record = program.types().getTypeRecord(type);
  return record.kind == TypeKind::Nominal &&
         program.declarations()
                 .getDefinedRecord(record.declaration)
                 .getKind() == DeclarationKind::Class;
}

/** Report whether a nominal type denotes an interface contract. */
inline bool isInterfaceValue(const SemanticUnit& program, TypeId type) {
  const auto& record = program.types().getTypeRecord(type);
  return record.kind == TypeKind::Nominal &&
         program.declarations()
                 .getDefinedRecord(record.declaration)
                 .getKind() == DeclarationKind::Interface;
}

/** Report whether a reference stores a complete borrowed interface view. */
inline bool isInterfaceReference(const SemanticUnit& program, TypeId type) {
  const auto& record = program.types().getTypeRecord(type);
  return record.kind == TypeKind::Reference &&
         isInterfaceValue(program, record.element);
}

/** Report whether a class or interface declares the requested interface
 * ancestry. */
inline bool implementsInterface(const SemanticUnit& program, TypeId source,
                                TypeId target) {
  std::vector<TypeId> pending{source};
  std::vector<TypeId> visited;
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.pop_back();
    if (current == target) {
      return true;
    }
    if (std::find(visited.begin(), visited.end(), current) != visited.end()) {
      continue;
    }
    visited.push_back(current);
    const auto& type = program.types().getTypeRecord(current);
    const auto& parents =
        isClassValue(program, current)
            ? program.declarations()
                  .getDefinedRecord<ClassDeclarationRecord>(type.declaration)
                  .interfaces
            : type.interfaces;
    pending.insert(pending.end(), parents.begin(), parents.end());
  }
  return false;
}

/** Report whether a value uses an array, class or payload-enum representation.
 * For example, fixed arrays and payload enums pass storage to a move; unsized
 * arrays retain their separate view representation.
 * @param program Published declarations and types owning the identifier.
 * @param type Selected value type.
 * @return Whether aggregate operations apply, with array views handled
 * separately.
 */
inline bool isAggregateValue(const SemanticUnit& program, TypeId type) {
  const auto& record = program.types().getTypeRecord(type);
  return record.kind == TypeKind::Array || isClassValue(program, type) ||
         isInterfaceValue(program, type) || hasEnumPayload(program, type);
}

/** Report whether destroying a value runs a destructor in its owned storage.
 * For example, an array of classes inherits the cleanup of each element.
 * @param program Published declarations and types.
 * @param type Owned value type; references never own their referents.
 * @return Whether the value needs runtime cleanup.
 */
inline bool needsDrop(const SemanticUnit& program, TypeId type) {
  if (isInterfaceValue(program, type)) {
    return true;
  }
  const auto& record = program.types().getTypeRecord(type);
  if (record.kind == TypeKind::Array) {
    return !record.dimensions.empty() && needsDrop(program, record.element);
  }
  if (isClassValue(program, type)) {
    if (program.declarations()
            .getDefinedRecord<ClassDeclarationRecord>(record.declaration)
            .destructor) {
      return true;
    }
    for (auto member : nominalMembers(program, record)) {
      const auto& field = program.declarations().getDefinedRecord(member);
      if (field.getKind() == DeclarationKind::Field &&
          needsDrop(program, field.getType())) {
        return true;
      }
    }
  } else if (hasEnumPayload(program, type)) {
    for (auto member : nominalMembers(program, record)) {
      for (auto payload :
           program.declarations()
               .getDefinedRecord<VariantDeclarationRecord>(member)
               .payloadTypes) {
        if (needsDrop(program, payload)) {
          return true;
        }
      }
    }
  }
  return false;
}

/** Check whether a type differs only by making its references read-only.
 * For example, Option<ref i32> can be viewed as Option<const ref i32>.
 * @param program Published declarations and types.
 * @param source Original type before applying the const view.
 * @param target Read-only view selected by semantic analysis.
 * @return Whether both types preserve representation and nominal origin.
 */
inline bool isReadOnlyView(const SemanticUnit& program, TypeId source,
                           TypeId target) {
  if (source == target) {
    return true;
  }
  const auto& from = program.types().getTypeRecord(source);
  const auto& to = program.types().getTypeRecord(target);
  if (from.kind != to.kind) {
    return false;
  }
  if (from.kind == TypeKind::Reference) {
    return from.element == to.element && from.isMutable && !to.isMutable;
  }
  if (from.kind != TypeKind::Nominal) {
    return false;
  }
  const auto& original =
      program.declarations().getDefinedRecord(from.declaration);
  const auto& viewed = program.declarations().getDefinedRecord(to.declaration);
  if (original.getKind() != DeclarationKind::Enum ||
      viewed.getKind() != DeclarationKind::Enum ||
      !original.getSpecialization() || !viewed.getSpecialization() ||
      original.getSpecialization()->origin !=
          viewed.getSpecialization()->origin ||
      original.getSpecialization()->arguments.size() !=
          viewed.getSpecialization()->arguments.size() ||
      from.members.size() != to.members.size()) {
    return false;
  }
  for (size_t index = 0; index < original.getSpecialization()->arguments.size();
       ++index) {
    if (!isReadOnlyView(program, original.getSpecialization()->arguments[index],
                        viewed.getSpecialization()->arguments[index])) {
      return false;
    }
  }
  for (size_t index = 0; index < from.members.size(); ++index) {
    const auto& left =
        program.declarations().getDefinedRecord<VariantDeclarationRecord>(
            from.members[index]);
    const auto& right =
        program.declarations().getDefinedRecord<VariantDeclarationRecord>(
            to.members[index]);
    if (left.variantTag != right.variantTag ||
        left.payloadTypes.size() != right.payloadTypes.size()) {
      return false;
    }
    for (size_t payload = 0; payload < left.payloadTypes.size(); ++payload) {
      if (!isReadOnlyView(program, left.payloadTypes[payload],
                          right.payloadTypes[payload])) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace sun::semantic_analysis::program
