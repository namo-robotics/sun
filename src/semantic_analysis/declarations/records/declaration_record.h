/** @file Semantic declaration metadata and records. */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/lifetime_contract.h"
#include "semantic_analysis/declarations/template_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/specialization/specialization.h"
#include "semantic_analysis/specialization/specialization_identity.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Common identity, provenance and definition metadata for a declaration.
 * Concrete records own the fields relevant to their language role.
 */
class DeclarationRecord {
 public:
  /** Artifact identity assigned by the registry and retained in published
   * copies. */
  std::optional<PersistentDeclarationId> persistentId;
  /** Original declaration used to derive this generated declaration's identity.
   */
  DeclarationId generatedOrigin;
  /** Purpose distinguishing generated declarations from the same origin. */
  std::string generatedRole;
  /** Position distinguishing generated declarations with the same role. */
  uint64_t generatedSlot = 0;
  /** Declaration name used for lookup and display. */
  std::string name;
  /** Containing declaration, or an absent local ID at top level. */
  DeclarationId owner;
  /** Logical module containing this declaration, if any. */
  DeclarationId module;
  /** Identity of the owning Moon bundle, when assigned. */
  std::string bundleHash;
  /** Whether this is data, executable code, a foreign declaration, an import or
   * a template. */
  DefinitionKind definition = DefinitionKind::Data;
  /** Source locations and instance contexts contributing to this declaration.
   */
  std::vector<program::SourceOrigin> origins;
  /** Destroy a concrete record through its common interface. */
  virtual ~DeclarationRecord() = default;
  /** Read the language role fixed by the concrete record type. */
  virtual DeclarationKind getKind() const = 0;
  /** Copy the complete concrete record, excluding retained mutable aliases. */
  virtual std::unique_ptr<DeclarationRecord> clone() const = 0;

  /** Read the declared type, or an absent local ID for an untyped declaration.
   */
  virtual program::TypeId getType() const { return {}; }

  /** Read the lifetime contract, or an empty contract for untyped declarations.
   */
  virtual const LifetimeContract& getLifetimes() const {
    static const LifetimeContract empty;
    return empty;
  }

  /** Read the source role used by library identity handling. */
  virtual DeclarationKind getSourceKind() const { return getKind(); }

  /** Read declared type parameters, or an empty list for other declarations. */
  virtual const std::vector<DeclarationId>& getTypeParameters() const {
    static const std::vector<DeclarationId> empty;
    return empty;
  }

  /** Read declared lifetime parameters, or an empty list for other
   * declarations. */
  virtual const std::vector<DeclarationId>& getLifetimeParameters() const {
    static const std::vector<DeclarationId> empty;
    return empty;
  }

  /** Read structural specialization identity inputs when applicable. */
  virtual const std::optional<SpecializationIdentity>&
  getSpecializationIdentity() const {
    static const std::optional<SpecializationIdentity> empty;
    return empty;
  }

  /** Read resolved specialization arguments when applicable. */
  virtual const std::optional<Specialization>& getSpecialization() const {
    static const std::optional<Specialization> empty;
    return empty;
  }

  /** Read retained template data when this declaration can be generic. */
  virtual const std::optional<TemplateRecord>& getTemplate() const {
    static const std::optional<TemplateRecord> empty;
    return empty;
  }

  /** Read the external linker symbol, or an empty name for unlinked
   * declarations. */
  virtual const std::string& getExternalSymbol() const {
    static const std::string empty;
    return empty;
  }

 protected:
  /** Construct the common part of a concrete declaration. */
  DeclarationRecord() = default;
  /** Copy common metadata as part of copying a concrete record. */
  DeclarationRecord(const DeclarationRecord&) = default;
  /** Assign common metadata only through a concrete record. */
  DeclarationRecord& operator=(const DeclarationRecord&) = default;
};

}  // namespace sun::semantic_analysis
