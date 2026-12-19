#include "semantic_analysis/passes/body_analysis_pass.h"

#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/semantic_analyzer.h"

using sun::ast::ExprAST;

/** Provides the ordered passes for semantic analysis. */
namespace sun::semantic_analysis::passes {

void BodyAnalysisPass::run(sun::ast::BlockExprAST& block) const {
  for (auto* root : getSourceRoots(block)) {
    analyzer_.analyzeExpr(*root);
  }
}

std::vector<ExprAST*> BodyAnalysisPass::getSourceRoots(
    const sun::ast::BlockExprAST& block) {
  std::vector<ExprAST*> sourceRoots;
  for (const auto& expr : block.getBody()) {
    if (sun::ast::isImportedMoon(*expr)) {
      continue;
    }
    sourceRoots.push_back(expr.get());
  }
  return sourceRoots;
}

}  // namespace sun::semantic_analysis::passes
