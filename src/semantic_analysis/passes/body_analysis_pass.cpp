/** @file Checks one logical module without traversing its nested modules. */
#include "semantic_analysis/passes/body_analysis_pass.h"

#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "types/type_factory.h"

/** Provides the ordered passes for semantic analysis. */
namespace sun::semantic_analysis::passes {

void BodyAnalysisPass::run(const ProgramInterface& interface,
                           DeclarationId module) const {
  auto& state = analyzer_.state();
  for (const auto& fragment : interface.getSourceModuleFragments(module)) {
    LexicalScope& scope =
        module ? static_cast<LexicalScope&>(
                     interface.getModuleFragment(module, fragment.sourceFile))
               : static_cast<LexicalScope&>(
                     interface.getFileScope(fragment.sourceFile));
    AnalysisContext::ScopeSwitchGuard restoreScope(state, &scope);
    AnalysisContext::SourceFileGuard restoreFile(state, fragment.sourceFile);
    for (const auto& expression : fragment.body->getBody()) {
      switch (expression->getType()) {
        case ast::ASTNodeType::MODULE:
        case ast::ASTNodeType::MOON_SCOPE:
        case ast::ASTNodeType::SOURCE_FILE:
          continue;
        default:
          break;
      }
      if (fragment.boundary &&
          fragment.boundary->getType() == ast::ASTNodeType::MODULE) {
        analyzer_.declarations().analyzeModuleStatement(*expression);
      } else {
        analyzer_.analyzeExpr(*expression);
      }
    }
    if (fragment.boundary) {
      state.expressionFacts().setExpressionType(*fragment.boundary,
                                                sun::types::Types::Void());
    }
  }
}

}  // namespace sun::semantic_analysis::passes
