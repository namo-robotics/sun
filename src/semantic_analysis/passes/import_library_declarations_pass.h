#pragma once

#include <vector>

#include "ast/ast_fwd.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class DeclarationRegistry;

/** Provides the ordered preparation and registration passes for analysis. */
namespace passes {

/** Register every imported declaration record before dependency validation. */
class ImportLibraryDeclarationsPass {
  DeclarationRegistry& declarations_;

 public:
  /** Borrow the analysis session's declarations. */
  explicit ImportLibraryDeclarationsPass(DeclarationRegistry& declarations)
      : declarations_(declarations) {}

  /** Register imported declarations, normalizing legacy catch kinds first.
   * Retained catch syntax identifies old Variable records that are Bindings.
   * Borrows imported scopes without changing AST ownership or loading files.
   */
  void run(const std::vector<sun::ast::MoonScopeAST*>& imports) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
