/** @file Shared declaration record fields. */
#pragma once

#include "semantic_analysis/declarations/records/typed_declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Shared metadata for declaration kinds that can be generic.
 * For example, a function or class owns its parameter IDs, retained template,
 * and specialization inputs here; nongeneric instances leave them empty.
 */
class GenericDeclarationRecord : public TypedDeclarationRecord {
 public:
  /** Structural identity inputs for a specialization, independent of a semantic
   * type table. For example, Box<i32> can wait for Box's persistent ID before
   * its resolved semantic type arguments are published.
   */
  std::optional<SpecializationIdentity> specializationIdentity;
  /** Generic origin and resolved arguments of a concrete instance. */
  std::optional<Specialization> specialization;
  /** Ordered type binders, assigned during registration before type resolution.
   */
  std::vector<DeclarationId> typeParameters;
  /** Ordered lifetime binders, shared by registration and completed contracts.
   */
  std::vector<DeclarationId> lifetimeParameters;
  /** Retained syntax and environment when this declaration is a template. */
  std::optional<TemplateRecord> generic;

  /** Read declared type parameters, or an empty list for other declarations. */
  const std::vector<DeclarationId>& getTypeParameters() const override {
    return typeParameters;
  }

  /** Read declared lifetime parameters, or an empty list for other
   * declarations. */
  const std::vector<DeclarationId>& getLifetimeParameters() const override {
    return lifetimeParameters;
  }

  /** Read structural specialization identity inputs when applicable. */
  const std::optional<SpecializationIdentity>& getSpecializationIdentity()
      const override {
    return specializationIdentity;
  }

  /** Read resolved specialization arguments when applicable. */
  const std::optional<Specialization>& getSpecialization() const override {
    return specialization;
  }

  /** Read retained template data when this declaration can be generic. */
  const std::optional<TemplateRecord>& getTemplate() const override {
    return generic;
  }

 protected:
  /** Construct the generic-capable part of a concrete declaration. */
  GenericDeclarationRecord() = default;
};

}  // namespace sun::semantic_analysis
