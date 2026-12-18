#pragma once
#include "ast/ast_fwd.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/prototype_facts.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class DeclarationRegistry;
class ExpressionFacts;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Evaluate global initializers after all source bodies have been checked. */
class GlobalInitializerEvaluationPass {
 public:
  /** Borrow the analysis session's declaration table. */
  explicit GlobalInitializerEvaluationPass(
      const DeclarationRegistry& declarations, ExpressionFacts& expressionFacts,
      const PrototypeFacts& prototypes)
      : declarations_(declarations),
        expressionFacts_(expressionFacts),
        prototypes_(prototypes) {}

  /** Evaluate global initializers after all source bodies have been checked. */
  void run(const sun::ast::BlockExprAST& block,
           const constants::GlobalInitializationObserver& observer = {}) const;

 private:
  const DeclarationRegistry& declarations_;
  ExpressionFacts& expressionFacts_;
  const PrototypeFacts& prototypes_;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
