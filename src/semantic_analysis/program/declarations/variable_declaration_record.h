/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a variable declaration. */
class VariableDeclarationRecord final : public DeclarationRecord {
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

  /** Whether the binding rejects replacement after initialization. */
  bool isConst = false;
  /** Original checked global initializer, retained even when evaluation folds
   * it. */
  SemanticNodeId initializer;

  /** Create a record whose language role is fixed to Variable. */
  VariableDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Variable; }

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<VariableDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
