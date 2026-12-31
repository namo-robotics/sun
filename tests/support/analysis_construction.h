/** @file Test adapters that run analysis and semantic construction separately.
 */
#pragma once
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Keeps test orchestration outside the semantic analyzer. */
namespace sun::test {
/** Analyze source, then construct its output; preserve partial editor results.
 * @param analyzer Checking services owned by the test.
 * @param source Source retained until construction finishes.
 * @param hash Artifact identity for the test program.
 * @param partial Optional output for completed mappings after a diagnostic.
 * @return Independent constructed semantic unit.
 */
inline std::unique_ptr<const semantic_analysis::program::SemanticUnit>
analyzeAndBuild(
    semantic_analysis::SemanticAnalyzer& analyzer, ast::BlockExprAST& source,
    const std::string& hash,
    std::unique_ptr<const semantic_analysis::program::SemanticSnapshot>*
        partial = nullptr) {
  std::unique_ptr<const semantic_analysis::ProgramAnalysisResult> interrupted;
  try {
    const auto checked =
        analyzer.analyzeProgram(source, hash, partial ? &interrupted : nullptr);
    return semantic_analysis::program::SemanticUnitBuilder::build(*checked,
                                                                  partial);
  } catch (...) {
    if (partial && interrupted) {
      *partial = semantic_analysis::program::SemanticUnitBuilder::buildSnapshot(
          *interrupted);
    }
    throw;
  }
}

/** Construct results from focused checks that intentionally bypass the driver.
 * @param analyzer Checker retaining the completed test decisions.
 * @param source Root whose checked source nodes are visited.
 * @return Independent semantic output from those decisions.
 */
inline std::unique_ptr<const semantic_analysis::program::SemanticUnit>
buildChecked(semantic_analysis::SemanticAnalyzer& analyzer,
             const ast::BlockExprAST& source) {
  auto checked = analyzer.analysisResult();
  checked.source = &source;
  checked.facts = analyzer.state().expressionFacts();
  checked.complete = true;
  return semantic_analysis::program::SemanticUnitBuilder::build(checked);
}
}  // namespace sun::test
