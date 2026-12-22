/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/records/typed_declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved metadata for a variable declaration. */
class VariableDeclarationRecord final : public TypedDeclarationRecord {
 public:
  /** Original source kind used by library identity handling when it differs
   * from getKind(). Reference declarations use Variable records but retain
   * Reference for library identity handling. Empty means getKind() also
   * describes the source declaration.
   */
  std::optional<DeclarationKind> sourceKindOverride;
  /** Linker symbol spelling, when this declaration has an external symbol. */
  std::string externalSymbol;
  /** Whether the binding rejects replacement after initialization. */
  bool isConst = false;
  /** Original checked global initializer, retained even when evaluation folds
   * it. */
  program::SemanticNodeId initializer;

  /** Read the external linker symbol selected for this declaration. */
  const std::string& getExternalSymbol() const override {
    return externalSymbol;
  }

  /** Preserve Reference for source identities while sharing variable storage.
   */
  DeclarationKind getSourceKind() const override {
    return sourceKindOverride.value_or(getKind());
  }

  /** Create a record whose language role is fixed to Variable. */
  VariableDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Variable; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<VariableDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis
