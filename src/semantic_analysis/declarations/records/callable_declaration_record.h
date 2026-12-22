/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/capture_description.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "semantic_analysis/declarations/records/generic_declaration_record.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Shared signature, body and environment data for functions and lambdas. */
class CallableDeclarationRecord : public GenericDeclarationRecord {
 public:
  /** Definition-site name used for lookup and diagnostics without source syntax. */
  QualifiedName qualifiedName;
  /** Source access rule retained when the callable contract is prepared. */
  Visibility visibility = Visibility::Private;
  /** Whether this callable promises a later source definition. */
  bool isForwardDeclaration = false;
  /** Linker symbol spelling, when this declaration has an external symbol. */
  std::string externalSymbol;
  /** Root block of an executable body, or an absent local ID for bodyless code.
   */
  program::SemanticNodeId body;
  /** Explicit callable parameters, including resolved variadic parameters. */
  std::vector<DeclarationId> parameters;
  /** Number of fixed source parameters, excluding the receiver and pack. */
  size_t fixedParameterCount = 0;
  /** Implicit method receiver, separate from explicit parameters and captures.
   */
  DeclarationId receiver;
  /** Source pack binder; expanded elements belong to parameters instead. */
  DeclarationId variadicParameter;
  /** Ordered environment slots for callables with a lambda signature. */
  std::vector<CaptureDescription> captures;

  /** Read the external linker symbol selected for this declaration. */
  const std::string& getExternalSymbol() const override {
    return externalSymbol;
  }

 protected:
  /** Construct the callable part of a function or lambda. */
  CallableDeclarationRecord() = default;
};

}  // namespace sun::semantic_analysis
