/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a module declaration. */
class ModuleDeclarationRecord final : public DeclarationRecord {
 public:
  /** Create a record whose language role is fixed to Module. */
  ModuleDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Module; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<ModuleDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
