#include "semantic_analysis/passes/global_initializer_evaluation_pass.h"

#include "ast/block_expr_ast.h"
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/constants/global_init.h"

/** Provides the ordered passes for semantic analysis. */
namespace sun::semantic_analysis::passes {

void GlobalInitializerEvaluationPass::run(
    const sun::ast::BlockExprAST& block,
    const constants::GlobalInitializationObserver& observer) const {
  constants::ConstantEvaluator(declarations_, expressionFacts_, prototypes_)
      .evaluateGlobals(block, observer);
}

}  // namespace sun::semantic_analysis::passes
