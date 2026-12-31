/** @file Editor lookups over complete or interrupted semantic analysis. */
#pragma once

#include "semantic_analysis/program/semantic_snapshot.h"
#include "support/source_location.h"

/** Provides compiler-backed editor features through the language server
 * protocol. */
namespace sun::lsp {

/** Names the owned semantic record API used by editor queries. */
namespace semantic = sun::semantic_analysis::program;

/** Maps generic parameter names to types in the selected semantic instance. */
using SemanticBindings = std::vector<std::pair<std::string, semantic::TypeId>>;

/** Borrows semantic records for one document query without retaining an
 * analyzer. For example, a hover can inspect a local resolved before an error.
 * Every lookup may be absent when analysis has not reached that source yet.
 */
class SemanticQueries {
  const semantic::SemanticUnit* program_;
  const semantic::SemanticSnapshot* partial_;

 public:
  /** Select complete output, interrupted output, or neither after a parse
   * error. */
  SemanticQueries(const semantic::SemanticUnit* program,
                  const semantic::SemanticSnapshot* partial)
      : program_(program), partial_(partial) {}

  /** Read a resolved type, or null when it has not been completed. */
  const semantic::TypeRecord* type(semantic::TypeId id) const;
  /** Read a resolved declaration, or null when it has not been completed. */
  const sun::semantic_analysis::DeclarationRecord* declaration(
      semantic::DeclarationId id) const;
  /** Read a source range retained by the selected analysis. */
  const sun::support::SourceLocation& source(semantic::SyntaxId id) const;
  /** Enumerate completed declarations in construction order. */
  std::vector<semantic::DeclarationId> declarations() const;
  /** Find the first analyzed instance of an expression with this exact span. */
  const semantic::SourceValue* valueAt(
      const sun::support::SourceLocation& position) const;
  /** Find a declaration with this span and optional name, preferring a concrete
   * type. */
  semantic::DeclarationId declarationAt(
      const sun::support::SourceLocation& position,
      const std::string& name = "") const;
  /** Read an expression result or a named declaration's type at this span. */
  semantic::TypeId typeAt(const sun::support::SourceLocation& position,
                          const std::string& name = "") const;
  /** Format a language type using the selected generic parameter bindings. */
  std::string renderType(semantic::TypeId id,
                         const SemanticBindings& bindings = {}) const;
};

}  // namespace sun::lsp
