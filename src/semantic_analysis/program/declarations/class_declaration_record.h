/** @file Semantic declaration metadata and records. */
#pragma once

#include <utility>
#include <vector>

#include "semantic_analysis/class_declaration_data.h"
#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a class declaration. */
class ClassDeclarationRecord final : public DeclarationRecord {
 public:
  /** Stores the mutable definition inline during analysis. ClassType borrows
   * this record; publication keeps only the resolved ID-based metadata below.
   */
  std::optional<ClassDeclarationData> frontend;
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

  /** Resolved fields in storage order, completed after class shape
   * registration. */
  std::vector<DeclarationId> fields;
  /** Whether this nominal value is a bounded exception payload. */
  bool isException = false;
  /** Immediate exception family parent, absent for a root exception. */
  TypeId exceptionParent;
  /** Target-independent field signature retained for the existing exception
   * ABI. */
  std::string exceptionFieldSignature;
  /** Selected destructor, absent when class cleanup only visits fields. */
  DeclarationId destructor;
  /** Implemented contracts completed after class and interface signatures
   * resolve. */
  std::vector<TypeId> interfaces;
  /** Map each interface requirement to the implementation selected by
   * conformance checking. */
  std::vector<std::pair<DeclarationId, DeclarationId>> interfaceMethods;
  /** Create a record whose language role is fixed to Class. */
  ClassDeclarationRecord() = default;

  /** Identify the language role represented by this concrete record. */
  DeclarationKind getKind() const override { return DeclarationKind::Class; }

  /** Copy resolved metadata without retaining mutable frontend definitions. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    auto result = std::make_unique<ClassDeclarationRecord>(*this);
    result->frontend.reset();
    return result;
  }
};

}  // namespace sun::semantic_analysis::program
