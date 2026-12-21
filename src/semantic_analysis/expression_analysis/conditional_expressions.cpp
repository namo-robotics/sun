/** Checks conditional value expressions and their result types. */
#include "ast/ternary_expr_ast.h"
#include "semantic_analysis/expression_analysis/expression_analyzer.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "types/type.h"
#include "types/type_utils.h"

using sun::types::TypePtr;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::semantic_analysis::type_analysis::unifyTernaryTypes;

void ExpressionAnalyzer::analyzeTernaryExpr(sun::ast::TernaryExprAST& ternary,
                                            TypePtr expectedType) {
  sema_.analyzeExpr(*ternary.getCond());
  checkConditionType(ctx_.expressionFacts(), *ternary.getCond());
  sema_.analyzeExpr(*ternary.getThen(), expectedType);
  sema_.analyzeExpr(*ternary.getElse(), expectedType);

  TypePtr thenType =
      sun::types::unwrapRef(ctx_.expressionFacts().get(*(ternary.getThen())));
  TypePtr elseType =
      sun::types::unwrapRef(ctx_.expressionFacts().get(*(ternary.getElse())));

  // Integer literals adopt the other branch's type: c ? x : 0
  if (thenType && elseType && !thenType->equals(*elseType)) {
    if (sema_.expressions().coerceIntegerLiteral(ternary.getThen(), elseType,
                                                 false)) {
      thenType = elseType;
    } else if (sema_.expressions().coerceIntegerLiteral(ternary.getElse(),
                                                        thenType, false)) {
      elseType = thenType;
    }
  }

  auto resultType =
      unifyTernaryTypes(thenType, elseType, ternary.getLocation());
  ctx_.expressionFacts().setExpressionType(ternary, resultType);
  sema_.builder().constructBranch(ternary, *ternary.getCond(),
                                  *ternary.getThen(), ternary.getElse(),
                                  resultType);
}

}  // namespace sun::semantic_analysis
