/** @file Checks imported assertions before constructing their retained output.
 */
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Checks library assertions in their already prepared definition scopes. */
namespace sun::semantic_analysis {
void SemanticAnalyzer::prepareImportedAssertions(
    const ast::BlockExprAST& block) {
  for (const auto& expression : block.getBody()) {
    if (const auto* module =
            dynamic_cast<const ast::ModuleAST*>(expression.get())) {
      auto* scope = ctx_.lookupModuleScope(
          ctx_.declarationRegistry().getDeclarationId(*module));
      SemanticContext::ScopeSwitchGuard restore(ctx_, scope);
      prepareImportedAssertions(module->getBody());
    } else if (expression->getType() == ast::ASTNodeType::CALL ||
               expression->getType() == ast::ASTNodeType::GENERIC_CALL) {
      analyzeExpr(*expression);
    }
  }
}

void SemanticAnalyzer::prepareConstructionInputs(
    const ast::BlockExprAST& block) {
  for (const auto& expression : block.getBody()) {
    if (const auto* moon =
            dynamic_cast<const ast::MoonScopeAST*>(expression.get())) {
      auto* scope = ctx_.lookupModuleScope(
          ctx_.declarationRegistry().getDeclarationId(*moon));
      SemanticContext::ScopeSwitchGuard restore(ctx_, scope);
      if (moon->isOwnBundle()) {
        prepareConstructionInputs(moon->getBody());
      } else {
        prepareImportedAssertions(moon->getBody());
      }
    } else if (const auto* module =
                   dynamic_cast<const ast::ModuleAST*>(expression.get())) {
      auto* scope = ctx_.lookupModuleScope(
          ctx_.declarationRegistry().getDeclarationId(*module));
      SemanticContext::ScopeSwitchGuard restore(ctx_, scope);
      prepareConstructionInputs(module->getBody());
    } else if (const auto* interface =
                   dynamic_cast<const ast::InterfaceDefinitionAST*>(
                       expression.get());
               interface && !interface->isGeneric()) {
      interfaces_.ensureInterfaceShape(
          ctx_.declarationRegistry().getDeclarationId(*interface));
    }
  }
}
}  // namespace sun::semantic_analysis
