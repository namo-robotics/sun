/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/scoped_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a enum declaration. */
class EnumDeclarationRecord final : public ScopedDeclarationRecord {
 public:
  /** Integer representation of every variant tag. */
  TypeId underlyingType;

  /** Create a record whose language role is fixed to Enum. */
  EnumDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Enum; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<EnumDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
