/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/typed_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a parameter declaration. */
class ParameterDeclarationRecord final : public TypedDeclarationRecord {
 public:
  /** Create a record whose language role is fixed to Parameter. */
  ParameterDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::Parameter;
  }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<ParameterDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
