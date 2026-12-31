/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/records/typed_declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved metadata for a field declaration. */
class FieldDeclarationRecord final : public TypedDeclarationRecord {
 public:
  /** Create a record whose language role is fixed to Field. */
  FieldDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Field; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<FieldDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis
