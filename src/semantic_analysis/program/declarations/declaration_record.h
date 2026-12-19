/** @file Semantic declaration metadata and records. */
#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "semantic_analysis/program/declarations/declaration_identity.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/lifetime_contract.h"
#include "semantic_analysis/program/declarations/template_record.h"
#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Common identity, provenance and definition metadata for a declaration.
 * Concrete records own the fields relevant to their language role.
 */
class DeclarationRecord : public DeclarationIdentity {
 protected:
  /** Construct the common part of a concrete declaration. */
  DeclarationRecord() = default;
  /** Copy common metadata as part of copying a concrete record. */
  DeclarationRecord(const DeclarationRecord&) = default;
  /** Assign common metadata only through a concrete record. */
  DeclarationRecord& operator=(const DeclarationRecord&) = default;

 public:
  /** Destroy a concrete record through its common interface. */
  virtual ~DeclarationRecord() = default;
  /** Read the language role fixed by the concrete record type. */
  virtual DeclarationKind getKind() const = 0;
  /** Copy the complete concrete record, excluding retained mutable aliases. */
  virtual std::unique_ptr<DeclarationRecord> clone() const = 0;

  /** Read the declared type, or an absent local ID for an untyped declaration.
   */
  virtual TypeId getType() const { return {}; }

  /** Read the lifetime contract, or an empty contract for untyped declarations.
   */
  virtual const LifetimeContract& getLifetimes() const {
    static const LifetimeContract empty;
    return empty;
  }

  /** Read lifetime parameters introduced by this declaration, if any. */
  virtual std::span<const DeclarationId> getLifetimeParameters() const {
    return {};
  }

  /** Declaration name used for lookup and display. */
  std::string name;
  /** Containing declaration, or an absent local ID at top level. */
  DeclarationId owner;
  /** Logical module containing this declaration, if any. */
  DeclarationId module;
  /** Identity of the owning Moon bundle, when assigned. */
  std::string bundleHash;
  /** Linker symbol spelling, when this declaration has an external symbol. */
  std::string externalSymbol;
  /** Whether this is data, executable code, a foreign declaration, an import or
   * a template. */
  DefinitionKind definition = DefinitionKind::Data;
  /** Source locations and instance contexts contributing to this declaration.
   */
  std::vector<SourceOrigin> origins;
  /** Retained syntax and environment when this declaration is a template. */
  std::optional<TemplateRecord> generic;
};

}  // namespace sun::semantic_analysis::program
