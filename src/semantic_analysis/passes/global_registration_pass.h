#pragma once

#include "ast/ast_fwd.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class DeclarationRegistry;
class DeclarationNames;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Register named source globals before resolving their uses. */
class GlobalRegistrationPass {
  DeclarationRegistry& declarations_;
  const DeclarationNames& declarationNames_;

 public:
  /** Borrow the session's declaration table and prepared names. */
  explicit GlobalRegistrationPass(DeclarationRegistry& declarations,
                                  const DeclarationNames& names)
      : declarations_(declarations), declarationNames_(names) {}

  /** Register named source globals before resolving their uses. */
  void run(const sun::ast::BlockExprAST& block) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
