/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/interface_declaration_data.h"
#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for an interface declaration. */
class InterfaceDeclarationRecord final : public DeclarationRecord {
 public:
  /** Mutable definition stored inline during analysis; omitted from
   * publication. */
  std::optional<InterfaceDeclarationData> frontend;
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

  /** Field requirements are separate from the ordered dynamic method slots. */
  std::vector<DeclarationId> fields;
  /** Create a record whose language role is fixed to Interface. */
  InterfaceDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override {
    return DeclarationKind::Interface;
  }

  /** Copy resolved metadata without retaining mutable frontend definitions. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    auto result = std::make_unique<InterfaceDeclarationRecord>(*this);
    result->frontend.reset();
    return result;
  }
};

}  // namespace sun::semantic_analysis::program
