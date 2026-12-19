/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a variant declaration. */
class VariantDeclarationRecord final : public DeclarationRecord {
 public:
  /** Resolved language type or callable signature. */
  TypeId type;
  /** Resolved lifetimes at this type use; excluded from persistent type
   * identity. */
  LifetimeContract lifetimes;

  /** Read this declaration's resolved type. */
  TypeId getType() const override { return type; }

  /** Read this declaration's lifetime contract. */
  const LifetimeContract& getLifetimes() const override { return lifetimes; }

  /** Create a record whose language role is fixed to Variant. */
  VariantDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Variant; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<VariantDeclarationRecord>(*this);
  }

  /** Resolved signed enum tag. */
  std::optional<int64_t> variantTag;
  /** Ordered payload types of this enum case. */
  std::vector<TypeId> payloadTypes;
};

}  // namespace sun::semantic_analysis::program
