/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/typed_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a reference declaration. */
class ReferenceDeclarationRecord final : public TypedDeclarationRecord {
 public:
  /** Create a record whose language role is fixed to Reference. */
  ReferenceDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::Reference;
  }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<ReferenceDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
