/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/records/typed_declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved metadata for a variant declaration. */
class VariantDeclarationRecord final : public TypedDeclarationRecord {
 public:
  /** Resolved signed enum tag. */
  std::optional<int64_t> variantTag;
  /** Ordered payload types of this enum case. */
  std::vector<program::TypeId> payloadTypes;

  /** Create a record whose language role is fixed to Variant. */
  VariantDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Variant; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<VariantDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis
