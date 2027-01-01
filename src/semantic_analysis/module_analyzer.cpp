/** @file Runs module checking through the shared semantic operations. */
#include "semantic_analysis/module_analyzer.h"

#include <utility>

#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Checks module bodies with private checking operations and shared identity.
 */
namespace sun::semantic_analysis {
ModuleAnalyzer::ModuleAnalyzer(
    std::shared_ptr<const ProgramInterface> interface,
    std::shared_ptr<AnalysisSession> session, DeclarationId module)
    : session_(std::move(session)), module_(module) {
  if (!interface || !session_ || session_->programInterface() != interface) {
    support::logAndThrowError(
        "Module analyzer requires its session's prepared interface");
  }
  session_->getSourceModuleFragments(module_);
}

void ModuleAnalyzer::analyze(
    std::unique_ptr<const ProgramAnalysisResult>* partial) {
  if (session_->analyzedSourceModules().contains(module_)) {
    support::logAndThrowError("Source module has already been analyzed");
  }
  SemanticAnalyzer checker(session_);
  checker.resumeSessionWork();
  checker.analyzeModule(*session_, module_, partial);
  checker.retainSessionWork();
}
}  // namespace sun::semantic_analysis
