/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for an enum declaration. */
class EnumDeclarationRecord final : public DeclarationRecord {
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

  /** Lifetime parameter declarations owned by this scope. */
  std::vector<DeclarationId> lifetimeParameters;

  /** Read the lifetime parameters introduced by this declaration. */
  std::span<const DeclarationId> getLifetimeParameters() const override {
    return lifetimeParameters;
  }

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
