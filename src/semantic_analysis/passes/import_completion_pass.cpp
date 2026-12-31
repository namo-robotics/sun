#include "semantic_analysis/passes/import_completion_pass.h"

#include <vector>

#include "ast/moon_scope_ast.h"
#include "semantic_analysis/analysis_state.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

void ImportCompletionPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) const {
  for (auto* moon : imports) {
    AnalysisState::SourceFileGuard sourceFile(analyzer_.state(),
                                              moon->getSourceFileId());
    analyzer_.declarations().analyzeMoonScope(*moon);
  }
}

}  // namespace sun::semantic_analysis::passes
