/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/capture_description.h"
#include "semantic_analysis/program/declarations/declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared signature, body and environment data for functions and lambdas. */
class CallableDeclarationRecord : public DeclarationRecord {
 protected:
  /** Construct the callable part of a function or lambda. */
  CallableDeclarationRecord() = default;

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

  /** Root block of an executable body, or an absent local ID for bodyless code.
   */
  SemanticNodeId body;
  /** Ordered callable parameters, including resolved variadic parameters. */
  std::vector<DeclarationId> parameters;
  /** Ordered environment slots for callables with a lambda signature. */
  std::vector<CaptureDescription> captures;
};

}  // namespace sun::semantic_analysis::program
