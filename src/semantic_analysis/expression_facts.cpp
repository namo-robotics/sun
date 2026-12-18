/** Clears temporary frontend expression facts before body reanalysis. */

#include "semantic_analysis/expression_facts.h"

#include "ast/ast_children.h"
#include "ast/expr_ast.h"

/** Resolves declarations and checks Sun programs. */
namespace sun::semantic_analysis {
using namespace sun::ast;

/** Clears session facts for this node and every child. */
void ExpressionFacts::clearTree(const ExprAST& expr) {
  erase(expr);
  forEachChild(expr, [&](const ExprAST& child) { clearTree(child); });
}

}  // namespace sun::semantic_analysis
