#pragma once

#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/semantic_context.h"

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

/** Collect imported library scopes directly contained in a block.
 * @param block The block owning the imported scopes; nested blocks are not
 * visited.
 * @return Borrowed pointers in source order, valid while the AST nodes remain
 * alive.
 */
inline std::vector<sun::ast::MoonScopeAST*> collectMoonScopeASTs(
    sun::ast::BlockExprAST& block) {
  std::vector<sun::ast::MoonScopeAST*> imports;
  for (const auto& expr : block.getBody()) {
    if (sun::ast::isImportedMoon(*expr)) {
      imports.push_back(static_cast<sun::ast::MoonScopeAST*>(expr.get()));
    }
  }
  return imports;
}

/** Visit each borrowed import body in its bundle scope and source file.
 * Restore the caller's scope and source file even if the visitor throws.
 */
template <typename Visitor>
void forEachImportedBody(const std::vector<sun::ast::MoonScopeAST*>& imports,
                         SemanticContext& context, Visitor&& visitor) {
  for (auto* moon : imports) {
    SemanticContext::SourceFileGuard sourceFile(context,
                                                moon->getSourceFileId());
    SemanticContext::ScopeSwitchGuard scope(context, context.scope());
    if (!moon->getContentHash().empty()) {
      context.enterModuleScope(moon->getContentHash());
      context.currentScope().isEmbeddedDependency =
          moon->isEmbeddedDependency();
    }
    visitor(const_cast<sun::ast::BlockExprAST&>(moon->getBody()));
  }
}

}  // namespace sun::semantic_analysis::passes
