/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/records/generic_declaration_record.h"
#include "semantic_analysis/interface_declaration_data.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved metadata for an interface declaration. */
class InterfaceDeclarationRecord final : public GenericDeclarationRecord {
 public:
  /** Mutable definition stored inline during analysis; omitted from
   * publication. */
  std::optional<InterfaceDeclarationData> frontend;
  /** Field requirements are separate from the ordered dynamic method slots. */
  std::vector<DeclarationId> fields;

  /** Create a record whose language role is fixed to Interface. */
  InterfaceDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::Interface;
  }

  /** Copy resolved metadata without retaining mutable frontend definitions. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    auto result = std::make_unique<InterfaceDeclarationRecord>(*this);
    result->frontend.reset();
    return result;
  }
};

}  // namespace sun::semantic_analysis
