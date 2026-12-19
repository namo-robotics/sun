/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/capture_description.h"
#include "semantic_analysis/program/declarations/scoped_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared signature, body and environment data for functions and lambdas. */
class CallableDeclarationRecord : public ScopedDeclarationRecord {
 protected:
  /** Construct the callable part of a function or lambda. */
  CallableDeclarationRecord() = default;

 public:
  /** Root block of an executable body, or an absent local ID for bodyless code.
   */
  SemanticNodeId body;
  /** Ordered callable parameters, including resolved variadic parameters. */
  std::vector<DeclarationId> parameters;
  /** Ordered environment slots for callables with a lambda signature. */
  std::vector<CaptureDescription> captures;
};

}  // namespace sun::semantic_analysis::program
