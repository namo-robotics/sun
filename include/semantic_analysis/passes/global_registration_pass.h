#pragma once

#include "ast/ast_fwd.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class DeclarationRegistry;
class ExpressionFacts;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Register named source globals before resolving their uses. */
class GlobalRegistrationPass {
 public:
  /** Borrow the analysis session's declaration table. */
  explicit GlobalRegistrationPass(DeclarationRegistry& declarations,
                                  const ExpressionFacts& facts)
      : declarations_(declarations), expressionFacts_(facts) {}

  /** Register named source globals before resolving their uses. */
  void run(const sun::ast::BlockExprAST& block) const;

 private:
  DeclarationRegistry& declarations_;
  const ExpressionFacts& expressionFacts_;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
