/** @file Checks imported assertions before publishing semantic output.
 */
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Checks library assertions in their already prepared definition scopes. */
namespace sun::semantic_analysis {
void SemanticAnalyzer::checkImportedAssertions(const ast::BlockExprAST& block,
                                               bool imported) {
  for (const auto& expression : block.getBody()) {
    if (const auto* moon =
            dynamic_cast<const ast::MoonScopeAST*>(expression.get())) {
      auto* scope = ctx_.lookupModuleScope(
          ctx_.declarationRegistry().getDeclarationId(*moon));
      SemanticContext::ScopeSwitchGuard restore(ctx_, scope);
      checkImportedAssertions(moon->getBody(),
                              imported || !moon->isOwnBundle());
    } else if (const auto* module =
                   dynamic_cast<const ast::ModuleAST*>(expression.get())) {
      auto* scope = ctx_.lookupModuleScope(
          ctx_.declarationRegistry().getDeclarationId(*module));
      SemanticContext::ScopeSwitchGuard restore(ctx_, scope);
      checkImportedAssertions(module->getBody(), imported);
    } else if (imported &&
               (expression->getType() == ast::ASTNodeType::CALL ||
                expression->getType() == ast::ASTNodeType::GENERIC_CALL)) {
      analyzeExpr(*expression);
    }
  }
}
}  // namespace sun::semantic_analysis
