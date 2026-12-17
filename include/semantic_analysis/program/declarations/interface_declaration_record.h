/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/scoped_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a interface declaration. */
class InterfaceDeclarationRecord final : public ScopedDeclarationRecord {
 public:
  /** Field requirements are separate from the ordered dynamic method slots. */
  std::vector<DeclarationId> fields;
  /** Create a record whose language role is fixed to Interface. */
  InterfaceDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::Interface;
  }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<InterfaceDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
