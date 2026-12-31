/** @file Owns canonical type contracts and frontend type views. */
#pragma once

#include <deque>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/program/record_state.h"
#include "semantic_analysis/program/type.h"
#include "types/types.h"

/** Registers declarations and their nominal types during semantic analysis. */
namespace sun::semantic_analysis {
/** Owns canonical types, their readiness, and nominal frontend views.
 * For example, interning array<i32, 4> reuses its local ID while nominal views
 * borrow declarations from the associated registry. All mutation remains
 * serial.
 */
class TypeRegistry {
  friend class program::SemanticUnitBuilder;
  /** Associated declarations, owned by analysis state or the published unit. */
  DeclarationRegistry& declarations_;
  std::unordered_map<DeclarationId, std::shared_ptr<sun::types::NominalType>>
      nominalTypes_;
  program::ProgramId programId_;
  /** Appending reservations preserves references to existing contracts. */
  std::deque<program::TypeRecord> records_;
  std::vector<program::RecordState> states_;
  /** Empty during analysis; published copies can exclude unused contracts. */
  std::vector<bool> retained_;
  /** Structural types to revisit when an input receives its persistent ID. */
  std::vector<std::vector<program::TypeId>> typeDependents_;
  /** One completed nominal type local ID per retained declaration local ID. */
  std::unordered_map<DeclarationId, program::TypeId> nominalTypeIds_;
  /** Structural hash buckets containing distinct completed descriptions.
   * Full record equality resolves collisions; selection is checked on
   * lookup so published copies can exclude records.
   */
  std::unordered_map<size_t, std::vector<program::TypeId>> structuralTypeIds_;

 public:
  /** Begin a registry tied to declarations that must outlive it.
   * @param declarations Declaration identities used by nominal types.
   * @param identity Local type identity domain; fresh unless copying a unit.
   */
  explicit TypeRegistry(
      DeclarationRegistry& declarations,
      program::ProgramId identity = program::createProgramId())
      : declarations_(declarations), programId_(identity) {}

  /** Read the local identity domain shared with the owning semantic unit. */
  program::ProgramId getProgramId() const { return programId_; }

  /** Count allocated type slots, including unfinished reservations. */
  size_t size() const { return records_.size(); }

  /** Whether a local slot belongs to this registry's published selection. */
  bool contains(program::TypeId id) const;
  /** Read a type contract with an explicit readiness requirement.
   * For example, Complete rejects unfinished or failed reservations; Reserved
   * permits inspecting them. References survive later registry growth.
   * @param id Type local ID owned by this registry.
   * @param requiredState Complete by default, or Reserved for metadata access.
   * @return Read-only record; foreign, excluded, or unready types are errors.
   */
  const program::TypeRecord& getTypeRecord(
      program::TypeId id, program::RecordState requiredState =
                              program::RecordState::Complete) const;
  /** Read completion state, rejecting foreign or excluded local IDs. */
  program::RecordState getTypeState(program::TypeId id) const;
  /** Reserve a local ID before its recursive description is available. */
  program::TypeId reserveType();
  /** Find a completed type without allocating a reservation.
   * For example, an array description finds its existing canonical local ID
   * even before its element receives a persistent ID.
   * @param record Nominal declaration local ID or structural description to
   * look up; names and persistent IDs are ignored.
   * @return Matching local ID, or an absent ID if none exists
   * in this registry's retained selection.
   */
  program::TypeId findType(const program::TypeRecord& record) const;
  /** Reuse an equal completed contract or reserve and complete a new one.
   * Conflicting descriptions for the same nominal declaration are rejected.
   * @param record Resolved description; any supplied persistent ID is ignored.
   * @return Canonical type local ID.
   */
  program::TypeId internType(const program::TypeRecord& record);
  /** Intern the structural description of a type already resolved by analysis.
   * For example, a checked array<i32, 4> receives its canonical type local ID.
   * This operation neither constructs output nor resolves source annotations.
   * @param resolved Checked frontend type whose nominal identities are
   * registered.
   * @return Canonical type local ID in this analysis session.
   */
  program::TypeId internFrontendType(const sun::types::TypePtr& resolved);
  /** Complete one reservation and resolve newly available structural IDs.
   * Each nominal declaration or structural description can have only one
   * completed type local ID. Duplicate completion leaves the reservation intact;
   * callers seeking an existing type must use internType instead.
   * @param id Reserved type local ID; repeated or failed completion is
   * rejected.
   * @param record Description copied into stable storage without mutable
   * aliases.
   */
  void completeType(program::TypeId id, const program::TypeRecord& record);
  /** Mark a reservation failed permanently; completed types cannot fail. */
  void failType(program::TypeId id);
  /** Derive an available persistent ID from completed contracts and
   * declarations.
   * @param id Type local ID to inspect.
   * @return Derived persistent ID, or no value while inputs are unresolved.
   */
  std::optional<PersistentTypeId> derivePersistentId(program::TypeId id) const;
  /** Refresh a type's persistent ID and its structural dependents.
   * For example, assigning a nominal declaration's persistent ID unblocks
   * arrays.
   * @param id Type local ID whose declaration or inputs may now be ready.
   */
  void refreshPersistentId(program::TypeId id);
  /** Copy records and readiness without retaining frontend views.
   * @param declarations Destination declarations that outlive the copy.
   * @return Independent registry preserving type local IDs and selection.
   */
  std::shared_ptr<TypeRegistry> copyRecords(
      DeclarationRegistry& declarations) const;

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

  /** Find an existing class view without creating or preparing it.
   * For example, Registered permits a forward reference without claiming that
   * its layout is ready; Declared requires a resolved declaration contract.
   * @param id Declaration local ID to probe.
   * @param requiredState Registered or Declared; other requirements are errors.
   * @return Canonical view, or null for missing, foreign, wrong-kind, failed,
   * or insufficiently prepared declarations and uncached views.
   */
  std::shared_ptr<sun::types::ClassType> findClass(
      DeclarationId id, DeclarationState requiredState) const {
    return findNominalType<sun::types::ClassType>(id, DeclarationKind::Class,
                                                  requiredState);
  }

  /** Find an existing interface view under the same read contract as findClass.
   * @param id Declaration local ID to probe.
   * @param requiredState Registered for identity, or Declared for a contract.
   * @return Canonical view, or null when unavailable at the requested state.
   */
  std::shared_ptr<sun::types::InterfaceType> findInterface(
      DeclarationId id, DeclarationState requiredState) const {
    return findNominalType<sun::types::InterfaceType>(
        id, DeclarationKind::Interface, requiredState);
  }

  /** Find an existing enum view under the same read contract as findClass.
   * @param id Declaration local ID to probe.
   * @param requiredState Registered for identity, or Declared for a contract.
   * @return Canonical view, or null when unavailable at the requested state.
   */
  std::shared_ptr<sun::types::EnumType> findEnum(
      DeclarationId id, DeclarationState requiredState) const {
    return findNominalType<sun::types::EnumType>(id, DeclarationKind::Enum,
                                                 requiredState);
  }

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

  /** Release cached frontend views while retaining canonical contracts. */
  void clearFrontendViews() { nominalTypes_.clear(); }

 private:
  /** Probe cached nominal views under an explicit declaration readiness check.
   * @param id Declaration local ID; absent and foreign IDs return no view.
   * @param kind Required nominal declaration category.
   * @param requiredState Registered for identity, or Declared for a contract.
   * @return Existing view when the declaration meets the requirement.
   */
  template <typename T>
  std::shared_ptr<T> findNominalType(DeclarationId id, DeclarationKind kind,
                                     DeclarationState requiredState) const {
    if (requiredState != DeclarationState::Registered &&
        requiredState != DeclarationState::Declared) {
      sun::support::logAndThrowError("Invalid nominal type read requirement");
    }
    if (!declarations_.contains(id) ||
        declarations_.getSourceKind(id) != kind ||
        declarations_.getDeclarationState(id) == DeclarationState::Failed ||
        (requiredState == DeclarationState::Declared &&
         !declarations_.isDeclarationDeclared(id))) {
      return nullptr;
    }
    const auto found = nominalTypes_.find(id);
    return found == nominalTypes_.end()
               ? nullptr
               : std::static_pointer_cast<T>(found->second);
  }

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
