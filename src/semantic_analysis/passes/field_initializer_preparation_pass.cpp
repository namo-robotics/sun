#include "semantic_analysis/passes/field_initializer_preparation_pass.h"

#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/class_analysis/field_initialization.h"

using sun::ast::ExprAST;

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

void FieldInitializerPreparationPass::run(ExprAST& root,
                                          bool skipImportedMoons) const {
  if (skipImportedMoons && sun::ast::isImportedMoon(root)) {
    return;
  }
  if (root.getType() == sun::ast::ASTNodeType::CLASS_DEFINITION) {
    prepareFieldInitializers(static_cast<sun::ast::ClassDefinitionAST&>(root));
  }
  sun::ast::forEachChild(root, [&](const ExprAST& child) {
    run(const_cast<ExprAST&>(child), skipImportedMoons);
  });
}

void FieldInitializerPreparationPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) const {
  for (auto* moon : imports) {
    run(*moon);
  }
}

}  // namespace sun::semantic_analysis::passes
