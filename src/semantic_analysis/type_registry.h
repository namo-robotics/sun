/** Owns nominal frontend type views for a session. */
#pragma once

#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/program/type_table.h"
#include "types/types.h"

/** Registers declarations and their nominal types during semantic analysis. */
namespace sun::semantic_analysis {
/**
 * TypeRegistry - Per-compilation-unit registry for class and interface types.
 *
 * This replaces the static caches in Types class to avoid cross-test pollution.
 * One exists per compilation, as part of its SemanticAnalysisState, next to the
 * DeclarationRegistry whose declarations its types are created for.
 */
class TypeRegistry {
  friend class program::SemanticUnitBuilder;
  // The declarations types are created for; owned by the analysis state.
  DeclarationRegistry& declarations_;
  std::unordered_map<DeclarationId, std::shared_ptr<sun::types::NominalType>>
      nominalTypes_;
  /** Shared canonical types retained independently of body emission. */
  std::shared_ptr<program::TypeTable> canonicalTypes_;

 public:
  /** Creates nominal types tied to declarations, which must outlive this
   * registry. */
  explicit TypeRegistry(DeclarationRegistry& declarations)
      : declarations_(declarations) {}

  /** Attach the session's canonical table without copying resolved types. */
  void bindCanonicalTypes(std::shared_ptr<program::TypeTable> types) {
    canonicalTypes_ = std::move(types);
  }

  /** Read an interned semantic type; absence is an internal preparation error.
   */
  const program::TypeRecord& getCanonicalType(program::TypeId id) const {
    if (!canonicalTypes_) {
      sun::support::logAndThrowError(
          "Canonical type storage is not initialized");
    }
    return canonicalTypes_->get(id);
  }

  /** Create a frontend view of a canonical type without caching a signature.
   * For example, a borrowed parameter restores its declared lifetime names.
   * @param id Canonical type identity in this session.
   * @param lifetimes Metadata for this particular use of the structural type.
   * @return A structural frontend view, reusing nominal declaration views.
   */
  sun::types::TypePtr getFrontendType(program::TypeId id,
                                      const LifetimeContract& lifetimes = {});
  /**
   * Non-copyable to prevent accidental duplication
   */
  TypeRegistry(const TypeRegistry&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  TypeRegistry& operator=(const TypeRegistry&) = delete;
  /**
   * Movable
   */
  TypeRegistry(TypeRegistry&&) = default;
  /** Disallows move assignment because the declaration table cannot be rebound.
   */
  TypeRegistry& operator=(TypeRegistry&&) = delete;

  /** Get a source class before its source name has been assigned. */
  std::shared_ptr<sun::types::ClassType> getClass(DeclarationId id) {
    return nominalType<sun::types::ClassType, ClassDeclarationRecord>(
        id, DeclarationKind::Class);
  }

  /** Bind a source name to a class identity, rejecting conflicting renames.
   * For example, bind a registered class to its qualified name `module.Box`.
   * @param id Existing class declaration identity.
   * @param name Source name to assign, or the name already assigned.
   * @return Shared class type with the assigned name.
   */
  std::shared_ptr<sun::types::ClassType> bindClassName(
      DeclarationId id, const QualifiedName& name) {
    auto type = getClass(id);
    if (!type->getQualifiedName().baseName.empty() &&
        type->getQualifiedName() != name) {
      sun::support::logAndThrowError(
          "Cannot change a nominal type's assigned source name");
    }
    type->getDeclarationData().name = name.lookupName();
    type->setQualifiedName(name);
    type->setBaseName(name.baseName);
    return type;
  }

  /** Get a source interface before its source name has been assigned. */
  std::shared_ptr<sun::types::InterfaceType> getInterface(DeclarationId id) {
    return nominalType<sun::types::InterfaceType, InterfaceDeclarationRecord>(
        id, DeclarationKind::Interface);
  }

  /** Bind the current source name to a source interface's identity. */
  std::shared_ptr<sun::types::InterfaceType> getInterface(
      DeclarationId id, const QualifiedName& name) {
    auto type = getInterface(id);
    if (!type->getQualifiedName().baseName.empty() &&
        type->getQualifiedName() != name) {
      sun::support::logAndThrowError(
          "Cannot change a nominal type's assigned source name");
    }
    type->getDeclarationData().name = name.lookupName();
    type->setQualifiedName(name);
    type->setBaseName(name.baseName);
    return type;
  }

  /** Get a source enum before its source name has been assigned. */
  std::shared_ptr<sun::types::EnumType> getEnum(DeclarationId id) {
    return nominalType<sun::types::EnumType, EnumDeclarationRecord>(
        id, DeclarationKind::Enum);
  }

  /** Bind the current source name to a source enum's existing identity. */
  std::shared_ptr<sun::types::EnumType> getEnum(DeclarationId id,
                                                const QualifiedName& name) {
    auto type = getEnum(id);
    if (!type->getQualifiedName().baseName.empty() &&
        type->getQualifiedName() != name) {
      sun::support::logAndThrowError(
          "Cannot change a nominal type's assigned source name");
    }
    type->getDeclarationData().name = name.lookupName();
    type->setQualifiedName(name);
    type->setBaseName(name.baseName);
    return type;
  }

  /** Configure the class attached to an interned specialization. */
  std::shared_ptr<sun::types::ClassType> getSpecializedClass(
      DeclarationId id, const QualifiedName& name, const QualifiedName& source,
      const std::vector<sun::types::TypePtr>& arguments) {
    auto type = bindClassName(id, name);
    type->getDeclarationData().baseGenericName = source.lookupName();
    type->setBaseName(source.display());
    type->getDeclarationData().typeArguments = arguments;
    type->setGenericQualifiedName(source);
    return type;
  }

  /** Intern a generic interface template by its source declaration. */
  std::shared_ptr<sun::types::InterfaceType> getGenericInterface(
      DeclarationId declaration, const QualifiedName& name,
      std::vector<std::string> typeParams) {
    auto type = getInterface(declaration, name);
    type->getDeclarationData().typeParameters = std::move(typeParams);
    return type;
  }

  /** Configure the interface attached to an interned specialization. */
  std::shared_ptr<sun::types::InterfaceType> getSpecializedInterface(
      DeclarationId id, const QualifiedName& name, const QualifiedName& source,
      const std::vector<sun::types::TypePtr>& arguments) {
    auto type = getInterface(id, name);
    type->getDeclarationData().baseGenericName = source.lookupName();
    type->setBaseName(source.baseName);
    type->getDeclarationData().typeArguments = arguments;
    type->setGenericQualifiedName(source);
    return type;
  }

  /**
   * Clear all caches (useful for REPL reset)
   */
  void clear() { nominalTypes_.clear(); }

 private:
  /** Looks up the class, interface, or enum type for a declaration identity. */
  template <typename T, typename Record>
  std::shared_ptr<T> nominalType(DeclarationId id, DeclarationKind kind) {
    const auto& record = declarations_.getDeclarationRecord(id);
    if (declarations_.getSourceKind(id) != kind) {
      sun::support::logAndThrowError(
          "Declaration kind does not match nominal type");
    }
    auto found = nominalTypes_.find(id);
    if (found != nominalTypes_.end()) {
      return std::static_pointer_cast<T>(found->second);
    }
    auto& entry =
        declarations_.entries_[declarations_.getDeclarationPosition(id)];
    auto declaration = std::static_pointer_cast<Record>(entry.declaration);
    if (!declaration->frontend) {
      declaration->frontend.emplace();
      declaration->frontend->name = record.name;
    }
    auto type = std::make_shared<T>(declaration);
    type->declarationId_ = id;
    type->declarationSession_ = declarations_.getSessionIdentity();
    nominalTypes_.emplace(id, type);
    return type;
  }
};

}  // namespace sun::semantic_analysis
