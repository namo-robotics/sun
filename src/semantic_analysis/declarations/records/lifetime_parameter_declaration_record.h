/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/records/declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved metadata for a lifetime parameter declaration. */
class LifetimeParameterDeclarationRecord final : public DeclarationRecord {
 public:
  /** Create a record whose language role is fixed to LifetimeParameter. */
  LifetimeParameterDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::LifetimeParameter;
  }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<LifetimeParameterDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis
