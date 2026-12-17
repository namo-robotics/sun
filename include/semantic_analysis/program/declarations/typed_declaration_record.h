/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_contract.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared type-use metadata for declarations which have a language type. */
class TypedDeclarationRecord : public DeclarationRecord {
 protected:
  /** Construct the typed part of a concrete declaration. */
  TypedDeclarationRecord() = default;

 public:
  /** Resolved language type or callable signature. */
  TypeId type;
  /** Resolved lifetimes at this type use; excluded from persistent type
   * identity. */
  LifetimeContract lifetimes;

  /** Read this declaration's resolved type. */
  TypeId getType() const override { return type; }
};

}  // namespace sun::semantic_analysis::program
