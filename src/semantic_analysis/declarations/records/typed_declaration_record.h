/** @file Shared declaration record fields. */
#pragma once

#include "semantic_analysis/declarations/records/declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** A declaration with a resolved type and lifetime contract.
 * For example, a local variable and a class field both describe typed storage.
 */
class TypedDeclarationRecord : public DeclarationRecord {
 public:
  /** Resolved language type or callable signature. */
  program::TypeId type;
  /** Resolved lifetimes at this type use; excluded from persistent type
   * identity. */
  LifetimeContract lifetimes;

  /** Read this declaration's resolved type. */
  program::TypeId getType() const override { return type; }

  /** Read this declaration's lifetime contract. */
  const LifetimeContract& getLifetimes() const override { return lifetimes; }

 protected:
  /** Construct the typed part of a concrete declaration. */
  TypedDeclarationRecord() = default;
};

}  // namespace sun::semantic_analysis
