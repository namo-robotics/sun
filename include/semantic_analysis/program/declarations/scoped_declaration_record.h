/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/typed_declaration_record.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A callable or nominal declaration that can introduce lifetime parameters. */
class ScopedDeclarationRecord : public TypedDeclarationRecord {
 protected:
  /** Construct a declaration with its own lifetime parameter scope. */
  ScopedDeclarationRecord() = default;

 public:
  /** Lifetime parameter declarations owned by this scope. */
  std::vector<DeclarationId> lifetimeParameters;
};

}  // namespace sun::semantic_analysis::program
