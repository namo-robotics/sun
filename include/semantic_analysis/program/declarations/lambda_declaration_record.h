/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/callable_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a lambda declaration. */
class LambdaDeclarationRecord final : public CallableDeclarationRecord {
 public:
  /** Create a record whose language role is fixed to Lambda. */
  LambdaDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Lambda; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<LambdaDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
