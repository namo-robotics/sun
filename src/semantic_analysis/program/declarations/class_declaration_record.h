/** @file Semantic declaration metadata and records. */
#pragma once

#include <utility>
#include <vector>

#include "semantic_analysis/program/declarations/scoped_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata for a class declaration. */
class ClassDeclarationRecord final : public ScopedDeclarationRecord {
 public:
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

  /** Copy this concrete record and all of its owned metadata. */
  std::unique_ptr<DeclarationRecord> clone() const override {
    return std::make_unique<ClassDeclarationRecord>(*this);
  }
};

}  // namespace sun::semantic_analysis::program
